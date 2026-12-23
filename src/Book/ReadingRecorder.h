#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>

#include "SqliteDb.h"

// S1：坏库归档结果（进程级，UI 只读）。hit=false 表示本次启动没见过坏库。
enum class DbRecoveryMode {
    None,          // 没发生
    Archived,      // 坏库已改名留档，新库已建
    Unavailable,   // 认定是坏库，但改名失败（占用/权限）→ 本次阅读不记录，绝不动旧库
};

struct DbRecoveryInfo {
    bool        hit = false;
    std::string dbName;        // "Time.db" / "Books.db"
    std::string archiveName;   // "Time.db.corrupt-20261221-133501"（Unavailable 时为空）
    DbRecoveryMode mode = DbRecoveryMode::None;
};

// 最近一次坏库归档（进程级；多个 recorder 实例共享一条）。
DbRecoveryInfo last_db_recovery();

// 单测/探针用：清掉进程级归档记录（模拟「下一次启动」）。
void reset_db_recovery_for_test();

// 单测用：直接注入一条归档记录（不碰磁盘），用来验「归档 → 统计页提示」这条链。
void set_db_recovery_for_test(const DbRecoveryInfo& info);

struct BookRecord {
    int64_t id = -1;                       // 数据库主键；-1 表示未找到
    std::string path;
    std::string identityKey;               // B-2：稳定书身份键（Books.db 尾列，旧库迁移补齐）
    std::string title;
    std::string author;
    int         openCount = 0;
    int         totalWords = 0;
    int         lastSpineId = 0;
    int         spineCount = 0;       // A4-1：全书 spine 总数（0 = 旧记录未知）
    int         lastOffset = 0;
    int         fontSize = 0;
    float       lineHeightMul = 0.0f;
    int         docWidth = 0;
    int         totalTime = 0;        // 累计阅读秒数
    int64_t     lastOpenTimestamp = 0;        // 微秒
    bool        enableCSS = true;
    bool        enableGlobalCSS = true;
    bool        enableCustomFont = false;
    std::string   fontName = "Verdana";
    float zoomFactor = 1.0f;

    // R3：进度锚定（章内比例 + 文本指纹）。lastOffset 旧像素偏移保留兼容；
    // 恢复三级降级：指纹命中 → 比例偏移 → 像素偏移。
    float       anchorRatio = -1.0f;       // 章内比例 0..1；<0 = 无比例（旧数据）
    // 保存时的文档总高：判断「排版没变」用它，而不是用可用高度——
    // 可用高度随窗口大小变，拿它比会把「只是窗口变大」误判成排版变化。
    float anchorDocH = -1.0f;
    std::string anchorFingerprint;          // 锚点纯文本 blake16（32 hex）
    std::string anchorSnippet;              // 锚点上下文纯文本窗口（回搜定位用）

    // SIMP-30 §2：位置的结构版本 + 章内字符偏移（见 Book/BookPosition.h）。
    // structureVersion = 0 表示旧记录（无版本信息）→ 恢复走既有三级降级，观感不变；
    // chapterCharOffset < 0 表示未记录偏移（同版本内按 anchorRatio 换算）。
    int         structureVersion = 0;
    int64_t     chapterCharOffset = -1;
};

// 旧 Settings.db（v1 记录库）九开关只读快照。迁移由宿主读出后交
// AppSettings::mergeLegacySettings 并入 setting.toml；本结构仅承载读出值。
struct LegacySettings {
    bool enableEPUBFonts = true;
    bool enableScrollAnimation = false;
    bool enableHoverPreview = true;
    bool enableClickPreview = true;
    bool enableFontRealtimePreview = true;
    bool displayTOC = true;
    bool displayStatusBar = true;
    bool displayScrollBar = true;
    bool displayFrameRate = true;
};

struct timeFragment
{
    std::string path;
    std::string title;
    std::string author;
    int       spine_id;
    std::string chapter;
    int64_t timestamp;
    // SIMP-18 S2：碎片结束时的章内进度 0..1；<0 = 未知（旧行 / 无锚点的分页书）。
    float   progress = -1.0f;
};

class ReadingRecorder {
public:
    ReadingRecorder(std::filesystem::path dbPath);
    ~ReadingRecorder();

    // path 为 UTF-8 字节串（Book 实现内经 CP_UTF8 从宽路径转换而来，见 TextUtil.h）：
    // 此处按字节绑定 SQLite 存储、消费方按 CP_UTF8 解码，全程不经 ANSI，中文不丢字
    // identityKey：稳定书身份键（B-2）。非空时优先按它查行，兼容同一本书的
    // 不同路径写法；旧调用/测试不传时行为与旧版完全一致（按 path）。
    void openBook(const std::string absolutePath,
                  const std::string identityKey = std::string()); // 返回记录（读或建）
    // SIMP-81：切标签的换绑——与 openBook 同一条记录装载（含待落盘的切换快照），
    // 但不计 open_count、不写 last_open_us（切标签不是一次「打开」，统计口径不能
    // 因此虚增）。窗口内 active 书与 m_book_record.id 必须同源，见 HostState 的
    // reading_session_*。m_book_record.id 仍 <0 表示记录库不可用。
    void rebindBook(const std::string absolutePath,
                    const std::string identityKey = std::string());
    // SIMP-18 S1：写盘与合并探测一律在工作线程完成，UI 线程只投递快照。
    // flush() = 投递并等待落盘完成（退出 / 测试 / 需要"写完再看"的场景）；
    // flushAsync() = 只投递立即返回（切书 / 30s 定时器）。
    void flush();
    // batch26/F-1：非阻塞"投递式"落盘。把当前 m_book_record /
    // m_time_frag 的快照压入待写队列后立即返回，不做任何 SQLite I/O。切换路径
    // 调用它，避免同步 SQLite 提交阻塞 UI（实测离群 103-213ms）。openBook() 在
    // 读取新书记录前会先从队列取回该书的目标快照，保证 A→B→A 往返拿到最新偏移。
    void flushAsync();
    // 一次性写回（投递并等待，语义同 flush 的单侧版本）
    void flushBookRecord();
    void flushTimeRecord();
    int64_t getTotalTime();
    int64_t getBookTotalTime() const;

    // SIMP-18 S2：打开行为记录（1 行/次开书，365 天保留）。book_id < 0 表示
    // 未登记成功的书（解析失败 / 不支持）；result：0=成功，否则 10+LoadErrorKind。
    // 只入队，由写线程落地；调用方可在任意线程。
    void recordOpenEvent(int64_t bookId, const std::string& path, int loadMs, int result);

    // R1：阅读 tick 累计（内存态，不落盘；由 drain 批次合并写库）。
    // elapsedUs = 本 tick 内前台活跃阅读微秒；按整秒累计 totalTime，不足一秒的
    // 余数挂在 m_accumUs 跨 tick 结转；同时入队一条章节时间碎片（Time.db v2）。
    void accumulateTick(int spineId, const std::string& chapter, int64_t elapsedUs);

    // 注：用户书签功能已退役（纯阅读器定位）；bookmarks 表 DDL 保留在老库中不动，
    // 本类不再读写该表。
    static bool rec_dbg();   // REC_DEBUG=1 → stderr 诊断

    // v1 Settings.db 只读迁移：打开 <dbPath8> 旧库（只读、不建表、不写盘），
    // 九开关读入 out；库缺失/缺表/无行时 out 保留默认值。返回 false 仅代表
    // 连库都打不开（调用方按"不迁移"处理，旧库原样留档）。
    static bool readLegacySettingsDb(const std::string& dbPath8, LegacySettings& out);

    BookRecord m_book_record;
    std::vector<timeFragment> m_time_frag;
private:
    void initDB(std::filesystem::path dbPath);
    // openBook/rebindBook 的公共实现。markOpen=false 时跳过 open_count/last_open_us
    // 的 UPDATE（切标签换绑），其余语义完全一致。
    void loadBookRecord(const std::string& absolutePath, const std::string& identityKey,
                        bool markOpen);

    // S1：坏库检测与归档。base = Time.db / Books.db 的主库路径；
    // table = 用来做「读一行」探针的表名。返回 true 表示本次发生过归档重建。
    bool recover_if_corrupt(const std::filesystem::path& base, const char* table);

    void LogPrint(std::string txt) { std::cout << "[ReadingRecord]"<< txt; }

    srutil::SqliteDb m_dbBook;
    srutil::SqliteDb m_dbTime;

    // batch26/F-1：异步落盘待写队列。切换路径只投递快照（flushAsync），
    // 真正写盘在写线程内完成；m_db* 句柄由写线程与 UI 读路径在 m_dbMtx 下共用。
    struct PendingFlush {
        BookRecord book;
        std::vector<timeFragment> frags;
        int attempt = 0;                   // 写失败重试计数（上限 kMaxWriteAttempts）
    };
    struct PendingOpen {
        int64_t     bookId = -1;
        std::string path;
        int64_t     openUs = 0;
        int         loadMs = -1;
        int         result = 0;
    };
    std::mutex m_flushMtx;                 // 保护 m_pending / m_inflight / m_writerStop
    std::vector<PendingFlush> m_pending;   // 先入先出
    std::vector<PendingOpen> m_pendingOpens;  // 开书行为，随批次落盘

    // ---- 写线程（SIMP-18 S1）----
    // 合并探测/提交/checkpoint 全部在工作线程做：60k 行时旧实现一轮 flush 在 UI
    // 线程上要扫 30 次全表（实测 ~2.8 s）。UI 线程只持 m_flushMtx 投递快照。
    void startWriter();
    void stopWriter();
    void writerLoop();
    void ensureMergeIndexLocked();         // 老库补复合索引（幂等，只在写线程首次运行）
    void migrateTimeColumnsIfLegacy();     // 老库补 progress 列（只追加，不回填）
    void pruneOpenEventsLocked(int64_t nowUs);  // 365 天保留（只在写线程）
    void writeOpenEventsLocked(std::vector<PendingOpen>& opens);
    void queueSnapshot();                  // 把当前内存态压入队列（内部加 m_flushMtx）
    bool waitIdle(int timeoutMs);

    std::mutex m_dbMtx;                    // 串行化 SQLite 句柄访问（读路径 + 写线程）
    std::thread m_writer;
    std::condition_variable m_flushCv;
    bool m_writerStop = false;
    std::size_t m_inflight = 0;            // 已投递未完成的批次数
    bool m_mergeIndexReady = false;
    int64_t m_lastOpenPruneUs = 0;         // 上次清理 open_event 的时刻

    // 以快照为参数写盘（从原 flush*() 抽取，供 drain 复用）
    void writeBookRecord(const BookRecord& rec);
    // 返回 false 表示该批碎片未落盘；batch 保持原样，写线程按重试上限再投。
    bool writeTimeFragments(std::vector<timeFragment>& batch, int64_t bookId);

    // v2 结构迁移 / 索引补齐 / WAL 定期 checkpoint（initDB 内依次调用）
    void migrateTimeSchemaIfLegacy(const std::filesystem::path& dbDir);
    void migrateBooksSchemaIfLegacy(const std::filesystem::path& dbDir);
    void ensureIndexes();
    void checkpointWalIfDue();

    int m_flushesSinceCheckpoint = 0;
    static constexpr int kCheckpointEveryFlushes = 10;
    int64_t m_accumUs = 0;   // R1：跨 tick 不足一秒的微秒余数
};
