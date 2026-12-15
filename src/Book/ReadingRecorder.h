#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <mutex>

#include "SqliteDb.h"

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
    std::string anchorFingerprint;          // 锚点纯文本 blake16（32 hex）
    std::string anchorSnippet;              // 锚点上下文纯文本窗口（回搜定位用）
};

// 旧 Settings.db（v1 记录库）九开关只读快照。迁移由宿主读出后交
// AppSettings::mergeLegacySettings 并入 settings.toml；本结构仅承载读出值。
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
    void flush();
    // batch26/F-1：非阻塞"投递式"落盘。把当前 m_book_record /
    // m_time_frag 的快照压入待写队列后立即返回，不做任何 SQLite I/O；由后台
    // OnFlush 定时器或退出时的 flush() 统一 drain。切换路径调用它，避免同步
    // SQLite 提交阻塞 UI（实测离群 103-213ms）。openBook() 在读取新书记录前
    // 会先 drain 该书的目标快照，保证 A→B→A 往返拿到最新偏移而不丢数据。
    void flushAsync();
    // 一次性写回
    void flushBookRecord();
    void flushTimeRecord();
    int64_t getTotalTime();
    int64_t getBookTotalTime() const;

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

    void LogPrint(std::string txt) { std::cout << "[ReadingRecord]"<< txt; }

    srutil::SqliteDb m_dbBook;
    srutil::SqliteDb m_dbTime;

    // batch26/F-1：异步落盘待写队列。切换路径只投递快照（flushAsync），
    // 真正写盘在 flush()/openBook() 内 drain；m_db* 句柄始终由调用线程独占。
    struct PendingFlush {
        BookRecord book;
        std::vector<timeFragment> frags;
    };
    std::mutex m_flushMtx;                 // 保护 m_pending 的入队/出队
    std::vector<PendingFlush> m_pending;   // 先入先出
    void drainPending();                   // 加锁后 drain 全部待写快照
    void drainPendingLocked();             // 调用方已持 m_flushMtx

    // 以快照为参数写盘（从原 flush*() 抽取，供 drain 复用）
    void writeBookRecord(const BookRecord& rec);
    void writeTimeFragments(std::vector<timeFragment> batch, int64_t bookId,
                            std::vector<timeFragment>* restoreTo = nullptr);

    // v2 结构迁移 / 索引补齐 / WAL 定期 checkpoint（initDB 内依次调用）
    void migrateTimeSchemaIfLegacy(const std::filesystem::path& dbDir);
    void migrateBooksSchemaIfLegacy(const std::filesystem::path& dbDir);
    void ensureIndexes();
    void checkpointWalIfDue();

    int m_flushesSinceCheckpoint = 0;
    static constexpr int kCheckpointEveryFlushes = 10;
    int64_t m_accumUs = 0;   // R1：跨 tick 不足一秒的微秒余数
};
