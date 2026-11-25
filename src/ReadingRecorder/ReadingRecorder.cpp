#include "ReadingRecorder.h"
#include <cstdio>
#include <cstdlib>
// batch15：移除无条件 Win32 系统头（批13 失败清单）。原 include 实际未被使用——
// 文件内仅 sqlite3/chrono/std::filesystem 三类 API（LogPrint 为头文件内联实现），
// 数据库路径走 UTF-8 窄串 sqlite3_open；REC_DEBUG 经 std::getenv 读取。
// （fprintf 曾由系统头传递声明，现补 <cstdio> 显式化。）

static int64_t nowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// fs::path → UTF-8 窄串（供 sqlite3_open；本层不接触平台宽字符类型）。
static std::string path_u8(const std::filesystem::path& p) {
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}


/* ---------- 构造/析构 ---------- */
ReadingRecorder::ReadingRecorder(std::filesystem::path dbPath)
{
    m_book_record = {};
    m_time_frag = {};
    m_setting_record = {};
    initDB(dbPath);

}
ReadingRecorder::~ReadingRecorder()
{
    // batch26/F-1：析构前 drain 待写队列，保证切换投递的快照不丢（退出亦无丢失）。
    drainPending();
    if (m_dbBook) sqlite3_close(m_dbBook);
    if (m_dbTime) sqlite3_close(m_dbTime);
    if (m_dbSetting) sqlite3_close(m_dbSetting);
}

/* ---------- 初始化数据库 ---------- */
void ReadingRecorder::initDB(std::filesystem::path dbPath) {
    namespace fs = std::filesystem;
  
    fs::create_directories(dbPath);
    fs::path db_book_path = dbPath / "Books.db";
    fs::path db_time_path = dbPath / "Time.db";
    fs::path db_setting_path = dbPath / "Settings.db";

    /* ---------- Books.db ---------- */
    // 路径以 UTF-8 窄串交给 sqlite3_open（SQLite Windows VFS 内部转宽路径），
    // 本层不接触平台宽字符类型。
    if (sqlite3_open(path_u8(db_book_path).c_str(), &m_dbBook) != SQLITE_OK)
    {
        LogPrint("Books.db sqlite open failed\n");
        return; 
    }
       

    sqlite3_exec(m_dbBook, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
    const char* sql = R"(
        CREATE TABLE IF NOT EXISTS books(
            id               INTEGER PRIMARY KEY AUTOINCREMENT,
            path             TEXT UNIQUE,
            title            TEXT,
            author           TEXT,
            open_count       INTEGER DEFAULT 0,
            total_words      INTEGER DEFAULT 0,
            last_spine_id    INTEGER DEFAULT 0,
            last_offset      INTEGER DEFAULT 0,
            font_size        INTEGER DEFAULT 0,
            line_height_mul  REAL    DEFAULT 0.0,
            doc_width        INTEGER DEFAULT 0,
            total_time_s     INTEGER DEFAULT 0,
            first_open_us    INTEGER DEFAULT 0,
            last_open_us     INTEGER DEFAULT 0,
            enable_epub_css        INTEGER DEFAULT 1,
            enable_global_css      INTEGER DEFAULT 0,
            enable_custom_font     INTEGER DEFAULT 0,
            custom_font_name       TEXT
        );
    )";
    sqlite3_exec(m_dbBook, sql, nullptr, nullptr, nullptr);

    // D1：书签表（书内章节 + 文档偏移定位）
    sqlite3_exec(m_dbBook,
        "CREATE TABLE IF NOT EXISTS bookmarks("
        "  id          INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  book_id     INTEGER NOT NULL,"
        "  spine_id    INTEGER NOT NULL,"
        "  offset      INTEGER NOT NULL,"
        "  label       TEXT,"
        "  created_us  INTEGER NOT NULL);",
        nullptr, nullptr, nullptr);

    /* ---------- Time.db ---------- */
    if (sqlite3_open(path_u8(db_time_path).c_str(), &m_dbTime) != SQLITE_OK)
    {
        LogPrint("Time.db sqlite open failed\n");
        return;
    }
        
    sqlite3_exec(m_dbTime, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);

    const char* sqlTime = R"(
        CREATE TABLE IF NOT EXISTS reading_time(
            id            INTEGER PRIMARY KEY AUTOINCREMENT,
            path     TEXT,
            title         TEXT,
            authors       TEXT,
            spine_id      INTEGER,
            current_chapter TEXT,
            start_time    REAL,
            end_time      REAL,
            duration      INTEGER
        );
    )";
    sqlite3_exec(m_dbTime, sqlTime, nullptr, nullptr, nullptr);

    /* ---------- Settingss.db ---------- */
    if (sqlite3_open(path_u8(db_setting_path).c_str(), &m_dbSetting) != SQLITE_OK)
    {
        LogPrint("Settings.db sqlite open failed\n");
    }
       

    sqlite3_exec(m_dbSetting, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
    const char* sqlSetting = R"(
        CREATE TABLE IF NOT EXISTS settings(
            id               INTEGER PRIMARY KEY AUTOINCREMENT,
            enable_load_epub_fonts        INTEGER DEFAULT 1,
            enable_scroll_animation       INTEGER DEFAULT 0,
            enable_hover_preview          INTEGER DEFAULT 1,
            enable_click_preview          INTEGER DEFAULT 1,
            enable_font_realtime_preview INTEGER DEFAULT 1,
            diaplay_toc                  INTEGER DEFAULT 1,
            display_status_bar          INTEGER DEFAULT 1,
            display_scroll_bar            INTEGER DEFAULT 1,
            display_frame_rate            INTEGER DEFAULT 1
        );
    )";
    sqlite3_exec(m_dbSetting, sqlSetting, nullptr, nullptr, nullptr);
    loadSettings();
}

bool ReadingRecorder::loadSettings() {
    if (!m_dbSetting) {
        LogPrint("Settings database not initialized\n");
        return false;
    }

    const char* sql = "SELECT * FROM settings LIMIT 1;";
    sqlite3_stmt* stmt = nullptr;

    if (sqlite3_prepare_v2(m_dbSetting, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        LogPrint("Failed to prepare SQL statement for settings\n");
        return false;
    }

    // Initialize with default values in case the query returns no rows
    m_setting_record = SettingRecord();

    if (sqlite3_step(stmt) == SQLITE_ROW) {
        // Column indices (adjust if your table structure changes)
        m_setting_record.enableLoadEPUBFonts = sqlite3_column_int(stmt, 1) != 0;
        m_setting_record.enableScrollAnimation = sqlite3_column_int(stmt, 2) != 0;
        m_setting_record.enableHoverPreview = sqlite3_column_int(stmt, 3) != 0;
        m_setting_record.enableClickPreview = sqlite3_column_int(stmt, 4) != 0;
        m_setting_record.enableFontRealtimePreview = sqlite3_column_int(stmt, 5) != 0;
        m_setting_record.displayTOC = sqlite3_column_int(stmt, 6) != 0;
        m_setting_record.displayStatusBar = sqlite3_column_int(stmt, 7) != 0;
        m_setting_record.displayScrollBar = sqlite3_column_int(stmt, 8) != 0;
        m_setting_record.displayFrameRate = sqlite3_column_int(stmt, 9) != 0;
    }

    sqlite3_finalize(stmt);
    return true;
}
/* ---------- 打开书 ---------- */
void ReadingRecorder::openBook(const std::string absolutePath) {
    // batch26/F-1：A→B→A 往返时，该书可能仍有未落盘的切换快照（flushAsync 投递）。
    // 直接在内存里取回其记录与碎片，避免为此在切换路径上做 SQLite 写盘/读盘。
    // 取回后从队列移除——下次后台 flush() 会把当前 m_book_record 重新写入 DB。
    BookRecord stashedBook;
    std::vector<timeFragment> stashedFrags;
    bool hasStash = false;
    {
        std::lock_guard<std::mutex> lk(m_flushMtx);
        for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
            if (it->book.path == absolutePath) {
                stashedBook = std::move(it->book);
                stashedFrags = std::move(it->frags);
                m_pending.erase(it);
                hasStash = true;
                break;
            }
        }
    }

    m_book_record = {};
    m_time_frag = {};
    BookRecord rec;
    rec.path = absolutePath;

    const char* select = "SELECT * FROM books WHERE path=?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_dbBook, select, -1, &stmt, nullptr) != SQLITE_OK || !stmt) {
        if (stmt) sqlite3_finalize(stmt);
        return;   // DB 损坏/锁冲突时不再对野指针 bind/step
    }
    sqlite3_bind_text(stmt, 1, absolutePath.c_str(), -1, SQLITE_STATIC);

    if (sqlite3_step(stmt) == SQLITE_ROW) {
        // 已存在
        rec.id = sqlite3_column_int64(stmt, 0);
        auto colText = [](sqlite3_stmt* s, int idx) -> std::string {
            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, idx));
            return p ? std::string(p, sqlite3_column_bytes(s, idx)) : "";
        };
        rec.title = colText(stmt, 2);
        rec.author = colText(stmt, 3);
        rec.openCount = sqlite3_column_int(stmt, 4);
        rec.totalWords = sqlite3_column_int(stmt, 5);
        rec.lastSpineId = sqlite3_column_int(stmt, 6);
        rec.lastOffset = sqlite3_column_int(stmt, 7);
        rec.fontSize = sqlite3_column_int(stmt, 8);
        rec.lineHeightMul = static_cast<float>(sqlite3_column_double(stmt, 9));
        rec.docWidth = sqlite3_column_int(stmt, 10);
        rec.totalTime = sqlite3_column_int(stmt, 11);
        rec.lastOpenTimestamp = sqlite3_column_int64(stmt, 13);
        rec.enableCSS = sqlite3_column_int(stmt, 14);
        rec.enableGlobalCSS = sqlite3_column_int(stmt, 15);
        rec.enableCustomFont = sqlite3_column_int(stmt, 16);
        rec.fontName = colText(stmt, 17);
    }
    else {
        // 新书：用当前 g_book 状态插入（先 finalize 上面的 SELECT，避免 stmt 泄漏）
        if (stmt) { sqlite3_finalize(stmt); stmt = nullptr; }
        const char* insert = R"(
            INSERT INTO books(path, first_open_us, last_open_us)
            VALUES(?, ?, ?);
        )";
        if (sqlite3_prepare_v2(m_dbBook, insert, -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, absolutePath.c_str(), -1, SQLITE_STATIC);
            sqlite3_bind_int64(stmt, 2, nowUs());
            sqlite3_bind_int64(stmt, 3, nowUs());
            sqlite3_step(stmt);

            rec.id = sqlite3_last_insert_rowid(m_dbBook);
        }

    }
    if (stmt) { sqlite3_finalize(stmt); stmt = nullptr; }

    // 更新打开次数 & 最后打开时间
    const char* update = "UPDATE books SET open_count=open_count+1, last_open_us=? WHERE id=?;";
    stmt = nullptr;
    if (sqlite3_prepare_v2(m_dbBook, update, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
        sqlite3_bind_int64(stmt, 1, nowUs());
        sqlite3_bind_int64(stmt, 2, rec.id);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    // batch26/F-1：若取回本书的切换快照，用其中"阅读进度"字段覆盖 DB 旧值
    // （快照是切走瞬间的内存最新态，DB 里可能滞后一个 flush 周期），并归还其
    // 时间碎片。id / openCount / lastOpenTimestamp 仍以刚读到的 DB 值为准。
    if (hasStash) {
        rec.title = std::move(stashedBook.title);
        rec.author = std::move(stashedBook.author);
        rec.totalWords    = stashedBook.totalWords;
        rec.lastSpineId   = stashedBook.lastSpineId;
        rec.lastOffset    = stashedBook.lastOffset;
        rec.fontSize      = stashedBook.fontSize;
        rec.lineHeightMul = stashedBook.lineHeightMul;
        rec.docWidth      = stashedBook.docWidth;
        rec.totalTime     = stashedBook.totalTime;
        rec.enableCSS        = stashedBook.enableCSS;
        rec.enableGlobalCSS  = stashedBook.enableGlobalCSS;
        rec.enableCustomFont = stashedBook.enableCustomFont;
        rec.fontName = std::move(stashedBook.fontName);
        rec.zoomFactor = stashedBook.zoomFactor;
        m_time_frag = std::move(stashedFrags);
    }

    m_book_record = std::move(rec);
}
/* ---------- D1 书签 ---------- */
bool ReadingRecorder::rec_dbg() {
    static const bool on = [] {
        // batch15：GetEnvironmentVariableA → std::getenv（批14 Book 层同款；
        // 仅调试开关，非空即开——两 API 对「已设置任意值」的判定一致）。
        const char* v = std::getenv("REC_DEBUG");
        return v != nullptr && v[0] != '\0';
    }();
    return on;
}

bool ReadingRecorder::addBookmark(int spine_id, int offset, const std::string& label)
{
    if (!m_dbBook || m_book_record.id < 0) {
        if (rec_dbg()) fprintf(stderr, "[REC] addBookmark rejected: db=%p book_id=%lld\n",
            (void*)m_dbBook, (long long)m_book_record.id);
        return false;
    }
    const char* sql = "INSERT INTO bookmarks(book_id, spine_id, \"offset\", label, created_us)"
                      " VALUES(?, ?, ?, ?, ?);";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_dbBook, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        if (rec_dbg()) fprintf(stderr, "[REC] prepare failed: %s\n", sqlite3_errmsg(m_dbBook));
        return false;
    }
    sqlite3_bind_int64(stmt, 1, m_book_record.id);
    sqlite3_bind_int(stmt, 2, spine_id);
    sqlite3_bind_int(stmt, 3, offset);
    sqlite3_bind_text(stmt, 4, label.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 5,
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

bool ReadingRecorder::removeBookmark(int64_t id)
{
    if (!m_dbBook || id < 0) return false;
    const char* sql = "DELETE FROM bookmarks WHERE id=?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_dbBook, sql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(stmt, 1, id);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

std::vector<ReadingRecorder::Bookmark> ReadingRecorder::listBookmarks()
{
    std::vector<Bookmark> out;
    if (!m_dbBook || m_book_record.id < 0) return out;
    const char* sql = "SELECT id, spine_id, \"offset\", created_us, label FROM bookmarks"
                      " WHERE book_id=? ORDER BY spine_id, offset;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_dbBook, sql, -1, &stmt, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_int64(stmt, 1, m_book_record.id);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        Bookmark bm;
        bm.id = sqlite3_column_int64(stmt, 0);
        bm.spine_id = sqlite3_column_int(stmt, 1);
        bm.offset = sqlite3_column_int(stmt, 2);
        bm.created_us = sqlite3_column_int64(stmt, 3);
        const char* lb = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4));
        if (lb) bm.label = lb;
        out.push_back(std::move(bm));
    }
    sqlite3_finalize(stmt);
    return out;
}

int64_t ReadingRecorder::getTotalTime()
{
    const char* sql = "SELECT COALESCE(SUM(duration),0) FROM reading_time;";
    sqlite3_stmt* stmt = nullptr;
    int64_t totalUs = 0;

    if (sqlite3_prepare_v2(m_dbTime, sql, -1, &stmt, nullptr) == SQLITE_OK)
    {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            totalUs = sqlite3_column_int64(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return totalUs / 1'000'000;   // 返回秒
}
int64_t ReadingRecorder::getBookTotalTime() const
{

    return m_book_record.totalTime;
}
/* ---------- 写入 ---------- */
// batch26/F-1：flush() 仍为同步全量落盘（退出路径 / 后台 OnFlush 定时器调用），
// 但会先把切换投递的待写快照 drain 掉，保证不丢数据。
void ReadingRecorder::flush() {
    drainPending();   // 先写切换投递的旧书快照
    if (m_book_record.id >= 0) {
        flushBookRecord();
        flushTimeRecord();
    }
    // Settings are stored in a separate database and must not depend on
    // whether a book is currently open.
    flushSettingRecord();
}

// batch26/F-1：切换路径专用——纯内存快照投递，零 SQLite I/O、不等待。
// 把当前书/设置/时间碎片的快照压入待写队列；真正写盘由后台定时器或退出时
// 的 flush()/析构统一完成。用 move 转移碎片所有权，避免后续 flush 重写旧碎片。
void ReadingRecorder::flushAsync() {
    std::lock_guard<std::mutex> lk(m_flushMtx);
    PendingFlush p;
    p.book = m_book_record;
    p.setting = m_setting_record;
    p.frags = std::move(m_time_frag);
    m_time_frag.clear();
    m_pending.push_back(std::move(p));
}

void ReadingRecorder::drainPending() {
    // 关键：持锁只做"摘下队列"（O(1)），真正的 SQLite 写在锁外完成，
    // 避免后台 OnFlush 写盘期间占锁阻塞 UI 切换路径的 flushAsync()/openBook()。
    std::vector<PendingFlush> batch;
    {
        std::lock_guard<std::mutex> lk(m_flushMtx);
        batch.swap(m_pending);
    }
    for (const PendingFlush& p : batch) {
        if (p.book.id >= 0) {
            writeBookRecord(p.book);
            writeTimeFragments(p.frags);
        }
        writeSettingRecord(p.setting);
    }
}

void ReadingRecorder::flushSettingRecord() {
    writeSettingRecord(m_setting_record);
}

void ReadingRecorder::writeSettingRecord(const SettingRecord& s) {
    if (!m_dbSetting) {
        LogPrint("Settings database not initialized\n");
        return;
    }

    // First, check if there's any existing record
    const char* checkSql = "SELECT COUNT(*) FROM settings;";
    sqlite3_stmt* checkStmt = nullptr;
    int count = 0;

    if (sqlite3_prepare_v2(m_dbSetting, checkSql, -1, &checkStmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(checkStmt) == SQLITE_ROW) {
            count = sqlite3_column_int(checkStmt, 0);
        }
        sqlite3_finalize(checkStmt);
    }

    // Prepare the appropriate SQL statement (INSERT or UPDATE)
    const char* sql;
    if (count == 0) {
        sql = R"(
            INSERT INTO settings (
                enable_load_epub_fonts,
                enable_scroll_animation,
                enable_hover_preview,
                enable_click_preview,
                enable_font_realtime_preview,
                diaplay_toc,
                display_status_bar,
                display_scroll_bar,
                display_frame_rate
            ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?);
        )";
    }
    else {
        sql = R"(
            UPDATE settings SET
                enable_load_epub_fonts = ?,
                enable_scroll_animation = ?,
                enable_hover_preview = ?,
                enable_click_preview = ?,
                enable_font_realtime_preview = ?,
                diaplay_toc = ?,
                display_status_bar = ?,
                display_scroll_bar = ?,
                display_frame_rate = ?
            WHERE id = 1;
        )";
    }

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_dbSetting, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        LogPrint("Failed to prepare SQL statement for settings update\n");
        return;
    }

    // Bind parameters
    sqlite3_bind_int(stmt, 1, s.enableLoadEPUBFonts ? 1 : 0);
    sqlite3_bind_int(stmt, 2, s.enableScrollAnimation ? 1 : 0);
    sqlite3_bind_int(stmt, 3, s.enableHoverPreview ? 1 : 0);
    sqlite3_bind_int(stmt, 4, s.enableClickPreview ? 1 : 0);
    sqlite3_bind_int(stmt, 5, s.enableFontRealtimePreview ? 1 : 0);
    sqlite3_bind_int(stmt, 6, s.displayTOC ? 1 : 0);
    sqlite3_bind_int(stmt, 7, s.displayStatusBar ? 1 : 0);
    sqlite3_bind_int(stmt, 8, s.displayScrollBar ? 1 : 0);
    sqlite3_bind_int(stmt, 9, s.displayFrameRate ? 1 : 0);

    // Execute the statement
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        LogPrint("Failed to execute settings update\n");
    }

    sqlite3_finalize(stmt);
}
void ReadingRecorder::flushBookRecord()
{
    writeBookRecord(m_book_record);
}
void ReadingRecorder::writeBookRecord(const BookRecord& rec)
{
    const char* sql = R"(
        UPDATE books SET
            title           = ?,
            author          = ?,
            total_words     = ?,
            last_spine_id   = ?,
            last_offset     = ?,
            font_size       = ?,
            line_height_mul = ?,
            doc_width       = ?, 
            total_time_s    = ?,
            enable_epub_css       = ?,
            enable_global_css      = ?,
            enable_custom_font   = ?,
            custom_font_name      = ?
        WHERE id = ?;
    )";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_dbBook, sql, -1, &stmt, nullptr) != SQLITE_OK || !stmt) {
        if (stmt) sqlite3_finalize(stmt);
        return;
    }

    sqlite3_bind_text(stmt, 1, rec.title.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, rec.author.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 3, rec.totalWords);
    sqlite3_bind_int(stmt, 4, rec.lastSpineId);
    sqlite3_bind_int(stmt, 5, rec.lastOffset);
    sqlite3_bind_int(stmt, 6, rec.fontSize);
    sqlite3_bind_double(stmt, 7, rec.lineHeightMul);
    sqlite3_bind_double(stmt, 8, rec.docWidth);
    sqlite3_bind_int(stmt, 9, rec.totalTime);
    sqlite3_bind_int(stmt, 10, rec.enableCSS);
    sqlite3_bind_int(stmt, 11, rec.enableGlobalCSS);
    sqlite3_bind_int(stmt, 12, rec.enableCustomFont);
    sqlite3_bind_text(stmt, 13, rec.fontName.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 14, rec.id);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void ReadingRecorder::flushTimeRecord()
{
    if (m_time_frag.empty()) return;
    // 失败时把碎片归还实时缓存，避免丢失（原逻辑：move 后 clear，失败再 insert 回来）
    std::vector<timeFragment> batch = std::move(m_time_frag);
    m_time_frag.clear();
    writeTimeFragments(std::move(batch), &m_time_frag);
}

// 把时间碎片写入 Time.db。batch 按值传入（调用方 move 或 copy 均可）；
// restoreTo 非空时，事务失败将 batch 归还该缓存（flushTimeRecord 传 &m_time_frag；
// drainPending 传 nullptr，快照失败仅记录日志，不污染实时缓存）。
void ReadingRecorder::writeTimeFragments(std::vector<timeFragment> batch,
                                         std::vector<timeFragment>* restoreTo)
{
    if (batch.empty()) return;

    auto restore_batch = [restoreTo, &batch]() {
        if (restoreTo) restoreTo->insert(restoreTo->begin(), batch.begin(), batch.end());
    };

    /* 1. 按时间升序 */
    std::sort(batch.begin(), batch.end(),
        [](const timeFragment& a, const timeFragment& b)
        { return a.timestamp < b.timestamp; });

    /* 2. 事务开始 */
    char* err = nullptr;
    if (sqlite3_exec(m_dbTime, "BEGIN;", nullptr, nullptr, &err) != SQLITE_OK)
    {
        LogPrint(("BEGIN failed: " + std::string(err ? err : "unknown SQLite error") + "\n").c_str());
        sqlite3_free(err);
        restore_batch();
        return;
    }

    bool transaction_ok = true;
    constexpr int64_t MERGE_THRESHOLD_US = 2'000'000;

    for (const timeFragment& frag : batch)
    {
        /* 3. 查询最近一条 */
        const char* sqlSel = R"(
            SELECT id, end_time, duration
            FROM reading_time
            WHERE path = ? AND current_chapter = ? AND spine_id = ?
            ORDER BY end_time DESC
            LIMIT 1;
        )";
        sqlite3_stmt* sel = nullptr;
        if (sqlite3_prepare_v2(m_dbTime, sqlSel, -1, &sel, nullptr) != SQLITE_OK)
        {
            LogPrint(("prepare SELECT failed\n"));
            transaction_ok = false;
            continue;
        }
        sqlite3_bind_text(sel, 1, frag.path.c_str(), -1, SQLITE_STATIC);
        sqlite3_bind_text(sel, 2, frag.chapter.c_str(), -1, SQLITE_STATIC);
        sqlite3_bind_int(sel, 3, frag.spine_id);

        bool merged = false;
        if (sqlite3_step(sel) == SQLITE_ROW)
        {
            int     oldId = sqlite3_column_int(sel, 0);
            int64_t oldEnd = sqlite3_column_int64(sel, 1);
            if (frag.timestamp >= oldEnd &&
                frag.timestamp - oldEnd <= MERGE_THRESHOLD_US)
            {
                const char* sqlUpd = R"(
                    UPDATE reading_time
                    SET end_time = ?,
                        duration = duration + (? - end_time)
                    WHERE id = ?;
                )";
                sqlite3_stmt* upd = nullptr;
                if (sqlite3_prepare_v2(m_dbTime, sqlUpd, -1, &upd, nullptr) == SQLITE_OK)
                {
                    sqlite3_bind_int64(upd, 1, frag.timestamp);
                    sqlite3_bind_int64(upd, 2, frag.timestamp);
                    sqlite3_bind_int(upd, 3, oldId);
                    if (sqlite3_step(upd) != SQLITE_DONE)
                    {
                        LogPrint(("UPDATE step failed\n"));
                        transaction_ok = false;
                    }
                       
                    sqlite3_finalize(upd);
                }
                else
                {
                    LogPrint(("prepare UPDATE failed\n"));
                    transaction_ok = false;
                }
                merged = true;
            }
        }
        sqlite3_finalize(sel);

        if (!merged)
        {
            const char* sqlIns = R"(
                INSERT INTO reading_time
                (path, title, authors, spine_id, current_chapter,
                 start_time, end_time, duration)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?);
            )";
            sqlite3_stmt* ins = nullptr;
            if (sqlite3_prepare_v2(m_dbTime, sqlIns, -1, &ins, nullptr) == SQLITE_OK)
            {
                sqlite3_bind_text(ins, 1, frag.path.c_str(), -1, SQLITE_STATIC);
                sqlite3_bind_text(ins, 2, frag.title.c_str(), -1, SQLITE_STATIC);
                sqlite3_bind_text(ins, 3, frag.author.c_str(), -1, SQLITE_STATIC);
                sqlite3_bind_int(ins, 4, frag.spine_id);
                sqlite3_bind_text(ins, 5, frag.chapter.c_str(), -1, SQLITE_STATIC);
                sqlite3_bind_int64(ins, 6, frag.timestamp);
                sqlite3_bind_int64(ins, 7, frag.timestamp);
                sqlite3_bind_int64(ins, 8, 0);

                if (sqlite3_step(ins) != SQLITE_DONE)
                {
                    LogPrint(("INSERT step failed\n"));
                    transaction_ok = false;
                }
                    
                sqlite3_finalize(ins);
            }
            else
            {
                LogPrint(("prepare INSERT failed\n"));
                transaction_ok = false;
            }
        }
    }

    /* 4. Commit only if every statement succeeded. */
    if (!transaction_ok || sqlite3_exec(m_dbTime, "COMMIT;", nullptr, nullptr, &err) != SQLITE_OK)
    {
        if (err) {
            LogPrint(("COMMIT failed: " + std::string(err) + "\n").c_str());
            sqlite3_free(err);
            err = nullptr;
        } else {
            LogPrint("Time-record transaction failed; rolling back\n");
        }
        sqlite3_exec(m_dbTime, "ROLLBACK;", nullptr, nullptr, nullptr);
        restore_batch();
    }
}

