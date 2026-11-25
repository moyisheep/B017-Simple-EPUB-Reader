#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <mutex>

#include <sqlite3.h>

struct BookRecord {
    int64_t id = -1;                       // 数据库主键；-1 表示未找到
    std::string path;
    std::string title;
    std::string author;
    int         openCount = 0;
    int         totalWords = 0;
    int         lastSpineId = 0;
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
    void openBook(const std::string absolutePath); // 返回记录（读或建）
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

    // ---- D1 书签 ----
    struct Bookmark {
        int64_t id = -1;
        int      spine_id = 0;
        int      offset = 0;
        int64_t  created_us = 0;
        std::string label;      // 章节名（跳转列表展示用）
    };
    bool addBookmark(int spine_id, int offset, const std::string& label);
    static bool rec_dbg();   // REC_DEBUG=1 → stderr 诊断
    bool removeBookmark(int64_t id);
    std::vector<Bookmark> listBookmarks();

    // v1 Settings.db 只读迁移：打开 <dbPath8> 旧库（只读、不建表、不写盘），
    // 九开关读入 out；库缺失/缺表/无行时 out 保留默认值。返回 false 仅代表
    // 连库都打不开（调用方按"不迁移"处理，旧库原样留档）。
    static bool readLegacySettingsDb(const std::string& dbPath8, LegacySettings& out);

    BookRecord m_book_record;
    std::vector<timeFragment> m_time_frag;
private:
    void initDB(std::filesystem::path dbPath);

    void LogPrint(std::string txt) { std::cout << "[ReadingRecord]"<< txt; }

    sqlite3* m_dbBook = nullptr;
    sqlite3* m_dbTime = nullptr;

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
    void ensureIndexes();
    void checkpointWalIfDue();

    int m_flushesSinceCheckpoint = 0;
    static constexpr int kCheckpointEveryFlushes = 10;
};
