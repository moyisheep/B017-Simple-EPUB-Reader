#include "ReadingRecorder.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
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
    initDB(dbPath);

}
ReadingRecorder::~ReadingRecorder()
{
    // 兜底：先把当前内存记录落盘，再 drain 待写队列。退出/其他析构路径若未经过
    // destroy_host 的 flush()，避免最后一段阅读时长/进度丢失。
    flush();
    drainPending();
    if (m_dbBook) sqlite3_close(m_dbBook);
    if (m_dbTime) sqlite3_close(m_dbTime);
}

/* ---------- 旧 Settings.db 只读迁移 ---------- */
bool ReadingRecorder::readLegacySettingsDb(const std::string& dbPath8, LegacySettings& out)
{
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(dbPath8.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
    {
        if (db) sqlite3_close(db);
        return false;
    }

    sqlite3_stmt* stmt = nullptr;
    // 旧库列名含历史拼写 diaplay_toc；缺表/无行时 out 保留构造缺省值。
    if (sqlite3_prepare_v2(db,
            "SELECT enable_load_epub_fonts, enable_scroll_animation,"
            " enable_hover_preview, enable_click_preview,"
            " enable_font_realtime_preview, diaplay_toc,"
            " display_status_bar, display_scroll_bar, display_frame_rate"
            " FROM settings LIMIT 1;",
            -1, &stmt, nullptr) == SQLITE_OK)
    {
        if (sqlite3_step(stmt) == SQLITE_ROW)
        {
            out.enableEPUBFonts           = sqlite3_column_int(stmt, 0) != 0;
            out.enableScrollAnimation     = sqlite3_column_int(stmt, 1) != 0;
            out.enableHoverPreview        = sqlite3_column_int(stmt, 2) != 0;
            out.enableClickPreview        = sqlite3_column_int(stmt, 3) != 0;
            out.enableFontRealtimePreview = sqlite3_column_int(stmt, 4) != 0;
            out.displayTOC                = sqlite3_column_int(stmt, 5) != 0;
            out.displayStatusBar          = sqlite3_column_int(stmt, 6) != 0;
            out.displayScrollBar          = sqlite3_column_int(stmt, 7) != 0;
            out.displayFrameRate          = sqlite3_column_int(stmt, 8) != 0;
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return true;
}

/* ---------- 初始化数据库 ---------- */
void ReadingRecorder::initDB(std::filesystem::path dbPath) {
    namespace fs = std::filesystem;

    fs::create_directories(dbPath);
    fs::path db_book_path = dbPath / "Books.db";
    fs::path db_time_path = dbPath / "Time.db";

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
            custom_font_name       TEXT,
            anchor_ratio           REAL    DEFAULT -1.0,
            anchor_fingerprint     TEXT,
            anchor_snippet         TEXT,
            spine_count            INTEGER DEFAULT 0,
            identity_key           TEXT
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

    /* ---------- Time.db（v2 结构：碎片引用 books.id，孤儿行留快照列） ---------- */
    if (sqlite3_open(path_u8(db_time_path).c_str(), &m_dbTime) != SQLITE_OK)
    {
        LogPrint("Time.db sqlite open failed\n");
        return;
    }

    sqlite3_exec(m_dbTime, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);

    const char* sqlTime = R"(
        CREATE TABLE IF NOT EXISTS reading_time(
            id               INTEGER PRIMARY KEY AUTOINCREMENT,
            book_id          INTEGER,
            snap_path        TEXT,
            snap_title       TEXT,
            snap_authors     TEXT,
            spine_id         INTEGER,
            current_chapter  TEXT,
            start_time       INTEGER,
            end_time         INTEGER,
            duration         INTEGER
        );
    )";
    sqlite3_exec(m_dbTime, sqlTime, nullptr, nullptr, nullptr);

    // 旧版（v1）碎片表逐条重复 path/title/author；存在即一次性原地迁移到 v2。
    migrateTimeSchemaIfLegacy(dbPath);
    // R3：Books.db 补齐锚点列（旧库原地 ALTER，.bak 留档，事务包裹失败回滚）。
    migrateBooksSchemaIfLegacy(dbPath);
    ensureIndexes();
}

/* ---------- Time.db v1 → v2 一次性结构迁移 ---------- */
void ReadingRecorder::migrateTimeSchemaIfLegacy(const std::filesystem::path& dbDir)
{
    if (!m_dbTime) return;

    // 探测现有列：v1 含 path 列；v2 含 book_id 列；表不存在按新装处理。
    std::vector<std::string> cols;
    {
        sqlite3_stmt* pragma = nullptr;
        if (sqlite3_prepare_v2(m_dbTime, "PRAGMA table_info(reading_time);",
                                -1, &pragma, nullptr) != SQLITE_OK)
            return;
        while (sqlite3_step(pragma) == SQLITE_ROW) {
            const char* c = reinterpret_cast<const char*>(sqlite3_column_text(pragma, 1));
            if (c) cols.emplace_back(c);
        }
        sqlite3_finalize(pragma);
    }
    if (cols.empty()) return;   // 新装：CREATE 已在上一步完成 v2 表

    const bool isLegacy = std::find(cols.begin(), cols.end(), "path") != cols.end();
    const bool isV2     = std::find(cols.begin(), cols.end(), "book_id") != cols.end();
    if (!isLegacy || isV2) return;

    // 1) 迁移前整库备份（WAL 先 checkpoint 折叠，再经 SQLite backup API 落成
    //    Time.db.bak 文件；旧代码路径可直接读 .bak 整体回退，不删除原件）。
    sqlite3_exec(m_dbTime, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr);
    {
        const std::string bak8 = path_u8(dbDir / "Time.db.bak");
        sqlite3* bak = nullptr;
        if (sqlite3_open(bak8.c_str(), &bak) == SQLITE_OK) {
            sqlite3_backup* bk = sqlite3_backup_init(bak, "main", m_dbTime, "main");
            if (bk) {
                sqlite3_backup_step(bk, -1);
                sqlite3_backup_finish(bk);
            }
            sqlite3_close(bak);
        }
    }

    // 2) 书路径 → books.id 映射（活书行引用 book_id；匹配不上的为孤儿行，留快照）。
    std::map<std::string, int64_t> bookIdByPath;
    if (m_dbBook) {
        sqlite3_stmt* bs = nullptr;
        if (sqlite3_prepare_v2(m_dbBook, "SELECT id, path FROM books;",
                               -1, &bs, nullptr) == SQLITE_OK) {
            while (sqlite3_step(bs) == SQLITE_ROW) {
                const int64_t id = sqlite3_column_int64(bs, 0);
                const char* p = reinterpret_cast<const char*>(sqlite3_column_text(bs, 1));
                if (p) bookIdByPath[std::string(p, sqlite3_column_bytes(bs, 1))] = id;
            }
            sqlite3_finalize(bs);
        }
    }

    char* err = nullptr;
    if (sqlite3_exec(m_dbTime, "BEGIN;", nullptr, nullptr, &err) != SQLITE_OK) {
        if (err) { LogPrint(("time-migrate BEGIN failed: " + std::string(err) + "\n").c_str()); sqlite3_free(err); }
        return;
    }

    bool ok = true;
    const char* createNew = R"(
        CREATE TABLE reading_time_new(
            id               INTEGER PRIMARY KEY AUTOINCREMENT,
            book_id          INTEGER,
            snap_path        TEXT,
            snap_title       TEXT,
            snap_authors     TEXT,
            spine_id         INTEGER,
            current_chapter  TEXT,
            start_time       INTEGER,
            end_time         INTEGER,
            duration         INTEGER
        );
    )";
    if (sqlite3_exec(m_dbTime, createNew, nullptr, nullptr, &err) != SQLITE_OK) {
        ok = false;
        if (err) { LogPrint(("time-migrate create_new failed: " + std::string(err) + "\n").c_str()); sqlite3_free(err); err = nullptr; }
    }

    if (ok) {
        sqlite3_stmt* old = nullptr;
        if (sqlite3_prepare_v2(m_dbTime,
                "SELECT path, title, authors, spine_id, current_chapter,"
                " start_time, end_time, duration FROM reading_time;",
                -1, &old, nullptr) != SQLITE_OK) {
            ok = false;
        }
        else {
            sqlite3_stmt* ins = nullptr;
            if (sqlite3_prepare_v2(m_dbTime,
                    "INSERT INTO reading_time_new(book_id, snap_path, snap_title, snap_authors,"
                    " spine_id, current_chapter, start_time, end_time, duration)"
                    " VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?);",
                    -1, &ins, nullptr) != SQLITE_OK) {
                ok = false;
                sqlite3_finalize(old);
            }
            while (ok && sqlite3_step(old) == SQLITE_ROW) {
                const char* p = reinterpret_cast<const char*>(sqlite3_column_text(old, 0));
                const std::string path(p ? p : "");
                const char* t = reinterpret_cast<const char*>(sqlite3_column_text(old, 1));
                const std::string title(t ? t : "");
                const char* a = reinterpret_cast<const char*>(sqlite3_column_text(old, 2));
                const std::string author(a ? a : "");
                const int    spine = sqlite3_column_int(old, 3);
                const char* ch = reinterpret_cast<const char*>(sqlite3_column_text(old, 4));
                const std::string chapter(ch ? ch : "");
                const int64_t s = sqlite3_column_int64(old, 5);
                const int64_t e = sqlite3_column_int64(old, 6);
                const int64_t dur = sqlite3_column_int64(old, 7);

                int64_t bookId = -1;
                bool orphan = true;
                if (const auto it = bookIdByPath.find(path); it != bookIdByPath.end()) {
                    bookId = it->second;
                    orphan = false;
                }

                if (orphan) {
                    sqlite3_bind_null(ins, 1);
                    sqlite3_bind_text(ins, 2, path.c_str(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(ins, 3, title.c_str(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(ins, 4, author.c_str(), -1, SQLITE_TRANSIENT);
                } else {
                    sqlite3_bind_int64(ins, 1, bookId);
                    sqlite3_bind_null(ins, 2);
                    sqlite3_bind_null(ins, 3);
                    sqlite3_bind_null(ins, 4);
                }
                sqlite3_bind_int(ins, 5, spine);
                sqlite3_bind_text(ins, 6, chapter.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(ins, 7, s);
                sqlite3_bind_int64(ins, 8, e);
                sqlite3_bind_int64(ins, 9, dur);

                if (sqlite3_step(ins) != SQLITE_DONE) { ok = false; break; }
                sqlite3_reset(ins);
                sqlite3_clear_bindings(ins);
            }
            sqlite3_finalize(ins);
            sqlite3_finalize(old);
        }
    }

    if (ok) {
        if (sqlite3_exec(m_dbTime, "DROP TABLE reading_time;", nullptr, nullptr, &err) != SQLITE_OK ||
            sqlite3_exec(m_dbTime, "ALTER TABLE reading_time_new RENAME TO reading_time;",
                         nullptr, nullptr, &err) != SQLITE_OK) {
            ok = false;
            if (err) { LogPrint(("time-migrate rename failed: " + std::string(err) + "\n").c_str()); sqlite3_free(err); err = nullptr; }
        }
    }

    if (!ok) {
        sqlite3_exec(m_dbTime, "ROLLBACK;", nullptr, nullptr, nullptr);
        LogPrint("time-migrate rolled back: legacy reading_time kept intact\n");
        return;
    }
    sqlite3_exec(m_dbTime, "COMMIT;", nullptr, nullptr, nullptr);
}

/* ---------- Books.db R3 锚点列补齐（旧库原地迁移，幂等可重入） ---------- */
void ReadingRecorder::migrateBooksSchemaIfLegacy(const std::filesystem::path& dbDir)
{
    if (!m_dbBook) return;

    // 探测现有列；新装库 CREATE 已带锚点列，直接跳过。
    std::vector<std::string> cols;
    {
        sqlite3_stmt* pragma = nullptr;
        if (sqlite3_prepare_v2(m_dbBook, "PRAGMA table_info(books);",
                                -1, &pragma, nullptr) != SQLITE_OK)
            return;
        while (sqlite3_step(pragma) == SQLITE_ROW) {
            const char* c = reinterpret_cast<const char*>(sqlite3_column_text(pragma, 1));
            if (c) cols.emplace_back(c);
        }
        sqlite3_finalize(pragma);
    }
    if (cols.empty()) return;

    struct ColDef { const char* name; const char* ddl; };
    const ColDef want[] = {
        { "anchor_ratio",       "ALTER TABLE books ADD COLUMN anchor_ratio REAL DEFAULT -1.0;" },
        { "anchor_fingerprint", "ALTER TABLE books ADD COLUMN anchor_fingerprint TEXT;" },
        { "anchor_snippet",     "ALTER TABLE books ADD COLUMN anchor_snippet TEXT;" },
        { "spine_count",        "ALTER TABLE books ADD COLUMN spine_count INTEGER DEFAULT 0;" },
        // B-2：书身份键（尾列追加，旧版本按固定下标 SELECT * 不受影响）。
        { "identity_key",       "ALTER TABLE books ADD COLUMN identity_key TEXT;" },
    };
    bool missing = false;
    for (const auto& w : want)
        if (std::find(cols.begin(), cols.end(), w.name) == cols.end()) { missing = true; break; }
    if (!missing) return;

    // 迁移前整库留档（WAL 先 checkpoint 折叠，再经 backup API 落 Books.db.bak）。
    sqlite3_exec(m_dbBook, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr);
    {
        const std::string bak8 = path_u8(dbDir / "Books.db.bak");
        sqlite3* bak = nullptr;
        if (sqlite3_open(bak8.c_str(), &bak) == SQLITE_OK) {
            sqlite3_backup* bk = sqlite3_backup_init(bak, "main", m_dbBook, "main");
            if (bk) {
                sqlite3_backup_step(bk, -1);
                sqlite3_backup_finish(bk);
            }
            sqlite3_close(bak);
        }
    }

    char* err = nullptr;
    if (sqlite3_exec(m_dbBook, "BEGIN;", nullptr, nullptr, &err) != SQLITE_OK) {
        if (err) { LogPrint(("books-migrate BEGIN failed: " + std::string(err) + "\n").c_str()); sqlite3_free(err); }
        return;
    }

    bool ok = true;
    for (const auto& w : want) {
        if (std::find(cols.begin(), cols.end(), w.name) != cols.end()) continue;
        if (sqlite3_exec(m_dbBook, w.ddl, nullptr, nullptr, &err) != SQLITE_OK) {
            ok = false;
            if (err) { LogPrint(("books-migrate ALTER failed: " + std::string(err) + "\n").c_str()); sqlite3_free(err); err = nullptr; }
            break;
        }
        cols.emplace_back(w.name);
    }

    if (!ok) {
        sqlite3_exec(m_dbBook, "ROLLBACK;", nullptr, nullptr, nullptr);
        LogPrint("books-migrate rolled back: legacy books table kept intact\n");
        return;
    }
    sqlite3_exec(m_dbBook, "COMMIT;", nullptr, nullptr, nullptr);
}

/* ---------- 索引补齐（幂等） ---------- */
void ReadingRecorder::ensureIndexes()
{
    if (m_dbBook) {
        // path 索引：先查重；存在重复 path 记录时退化为普通索引（保留查询语义，
        // 不做数据清理）；无重复则建唯一索引。
        bool dup = false;
        sqlite3_stmt* chk = nullptr;
        if (sqlite3_prepare_v2(m_dbBook,
                "SELECT 1 FROM books WHERE path IS NOT NULL GROUP BY path HAVING COUNT(*) > 1 LIMIT 1;",
                -1, &chk, nullptr) == SQLITE_OK) {
            dup = sqlite3_step(chk) == SQLITE_ROW;
            sqlite3_finalize(chk);
        }
        const char* idxSql = dup
            ? "CREATE INDEX IF NOT EXISTS idx_books_path ON books(path);"
            : "CREATE UNIQUE INDEX IF NOT EXISTS idx_books_path ON books(path);";
        sqlite3_exec(m_dbBook, idxSql, nullptr, nullptr, nullptr);
        // B-2：身份键非唯一索引（历史 NULL 行允许并存，查询走索引即可）。
        sqlite3_exec(m_dbBook,
            "CREATE INDEX IF NOT EXISTS idx_books_identity ON books(identity_key);",
            nullptr, nullptr, nullptr);
    }
    if (m_dbTime) {
        // 统计区间查询走 start_time 索引。
        sqlite3_exec(m_dbTime,
            "CREATE INDEX IF NOT EXISTS idx_reading_time_start ON reading_time(start_time);",
            nullptr, nullptr, nullptr);
    }
}

/* ---------- WAL 定期 passive checkpoint（防 WAL 无限增长） ---------- */
void ReadingRecorder::checkpointWalIfDue()
{
    if (++m_flushesSinceCheckpoint < kCheckpointEveryFlushes) return;
    m_flushesSinceCheckpoint = 0;
    if (m_dbBook) sqlite3_exec(m_dbBook, "PRAGMA wal_checkpoint(PASSIVE);", nullptr, nullptr, nullptr);
    if (m_dbTime) sqlite3_exec(m_dbTime, "PRAGMA wal_checkpoint(PASSIVE);", nullptr, nullptr, nullptr);
}

/* ---------- 打开书 ---------- */
void ReadingRecorder::openBook(const std::string absolutePath,
                               const std::string identityKey) {
    // batch26/F-1：A→B→A 往返时，该书可能仍有未落盘的切换快照（flushAsync 投递）。
    // 直接在内存里取回其记录与碎片，避免为此在切换路径上做 SQLite 写盘/读盘。
    // 取回后从队列移除——下次后台 flush() 会把当前 m_book_record 重新写入 DB。
    BookRecord stashedBook;
    std::vector<timeFragment> stashedFrags;
    bool hasStash = false;
    {
        std::lock_guard<std::mutex> lk(m_flushMtx);
        for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
            // B-2：优先身份键匹配（同一本书不同路径写法）；无身份键时退回路径
            // 逐字节匹配，保持旧调用/测试行为不变。
            const bool keyHit = !identityKey.empty() &&
                                it->book.identityKey == identityKey;
            if (keyHit || it->book.path == absolutePath) {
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
    rec.identityKey = identityKey;

    // B-2：先按身份键查（同一本书不同路径写法复用同一行）；未命中再按原始
    // 路径查历史行（旧库/旧调用兼容）。
    sqlite3_stmt* stmt = nullptr;
    bool found = false;
    if (!identityKey.empty()) {
        if (sqlite3_prepare_v2(m_dbBook,
                "SELECT * FROM books WHERE identity_key=? LIMIT 1;",
                -1, &stmt, nullptr) == SQLITE_OK && stmt) {
            sqlite3_bind_text(stmt, 1, identityKey.c_str(), -1, SQLITE_STATIC);
            found = sqlite3_step(stmt) == SQLITE_ROW;
        }
        if (!found && stmt) { sqlite3_finalize(stmt); stmt = nullptr; }
    }
    if (!found) {
        if (sqlite3_prepare_v2(m_dbBook, "SELECT * FROM books WHERE path=?;",
                                -1, &stmt, nullptr) != SQLITE_OK || !stmt) {
            if (stmt) sqlite3_finalize(stmt);
            return;   // DB 损坏/锁冲突时不再对野指针 bind/step
        }
        sqlite3_bind_text(stmt, 1, absolutePath.c_str(), -1, SQLITE_STATIC);
        found = sqlite3_step(stmt) == SQLITE_ROW;
    }

    if (found) {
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
        // R3 锚点列（旧库迁移后补齐；缺列时 SELECT * 不返回对应位置，按默认值兜底）。
        if (sqlite3_column_count(stmt) >= 19)
            rec.anchorRatio = static_cast<float>(sqlite3_column_double(stmt, 18));
        if (sqlite3_column_count(stmt) >= 20)
            rec.anchorFingerprint = colText(stmt, 19);
        if (sqlite3_column_count(stmt) >= 21)
            rec.anchorSnippet = colText(stmt, 20);
        if (sqlite3_column_count(stmt) >= 22)
            rec.spineCount = sqlite3_column_int(stmt, 21);
        // B-2 身份键（尾列；迁移前旧库无此列时按空串兜底）。
        if (sqlite3_column_count(stmt) >= 23)
            rec.identityKey = colText(stmt, 22);
    }
    else {
        // 新书：用当前 g_book 状态插入（先 finalize 上面的 SELECT，避免 stmt 泄漏）
        if (stmt) { sqlite3_finalize(stmt); stmt = nullptr; }
        const int64_t t = nowUs();
        if (!identityKey.empty()) {
            const char* insert = R"(
                INSERT INTO books(path, identity_key, first_open_us, last_open_us)
                VALUES(?, ?, ?, ?);
            )";
            if (sqlite3_prepare_v2(m_dbBook, insert, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
                sqlite3_bind_text(stmt, 1, absolutePath.c_str(), -1, SQLITE_STATIC);
                sqlite3_bind_text(stmt, 2, identityKey.c_str(), -1, SQLITE_STATIC);
                sqlite3_bind_int64(stmt, 3, t);
                sqlite3_bind_int64(stmt, 4, t);
                sqlite3_step(stmt);
                rec.id = sqlite3_last_insert_rowid(m_dbBook);
                sqlite3_finalize(stmt);
                stmt = nullptr;
            } else if (stmt) {
                // 旧库迁移失败（无 identity_key 列）：退回旧 INSERT，开书不失败。
                sqlite3_finalize(stmt);
                stmt = nullptr;
            }
        }
        if (rec.id < 0) {
            const char* insert = R"(
                INSERT INTO books(path, first_open_us, last_open_us)
                VALUES(?, ?, ?);
            )";
            if (sqlite3_prepare_v2(m_dbBook, insert, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
                sqlite3_bind_text(stmt, 1, absolutePath.c_str(), -1, SQLITE_STATIC);
                sqlite3_bind_int64(stmt, 2, t);
                sqlite3_bind_int64(stmt, 3, t);
                sqlite3_step(stmt);
                rec.id = sqlite3_last_insert_rowid(m_dbBook);
            }
        }
    }
    if (stmt) { sqlite3_finalize(stmt); stmt = nullptr; }

    // B-2：历史行按 path 命中且尚无身份键 → 惰性回填（幂等；绝不重写 path）。
    if (found && !identityKey.empty() && rec.identityKey.empty()) {
        sqlite3_stmt* backfill = nullptr;
        if (sqlite3_prepare_v2(m_dbBook,
                "UPDATE books SET identity_key=? WHERE id=? AND "
                "(identity_key IS NULL OR identity_key='');",
                -1, &backfill, nullptr) == SQLITE_OK && backfill) {
            sqlite3_bind_text(backfill, 1, identityKey.c_str(), -1, SQLITE_STATIC);
            sqlite3_bind_int64(backfill, 2, rec.id);
            sqlite3_step(backfill);
            sqlite3_finalize(backfill);
        }
    }
    if (found && !identityKey.empty()) rec.identityKey = identityKey;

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
        rec.anchorRatio      = stashedBook.anchorRatio;
        rec.anchorFingerprint = std::move(stashedBook.anchorFingerprint);
        rec.anchorSnippet    = std::move(stashedBook.anchorSnippet);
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

int64_t ReadingRecorder::getTotalTime()
{
    if (!m_dbTime) return 0;
    // 按库文件签名缓存全表 SUM：Time.db 未变化时免去每次统计页刷新都扫
    // reading_time 全表。签名含大小/修改时间/头部 32 字节（SQLite 变更计数器）。
    std::string dbPath;
    if (const char* fn = sqlite3_db_filename(m_dbTime, "main")) dbPath = fn;
    std::string sig;
    if (!dbPath.empty())
    {
        const auto fp = std::filesystem::u8path(dbPath);
        std::error_code ec;
        const auto sz = std::filesystem::file_size(fp, ec);
        if (!ec)
        {
            const auto mt = std::filesystem::last_write_time(fp, ec);
            sig = std::to_string(static_cast<unsigned long long>(sz)) + ":" +
                  (ec ? std::string("0")
                      : std::to_string(static_cast<long long>(mt.time_since_epoch().count())));
            std::ifstream in(fp, std::ios::binary);
            char hdr[32] = {};
            if (in.read(hdr, sizeof(hdr)))
                sig.append(hdr, sizeof(hdr));
        }
    }
    static std::mutex cacheMtx;
    static std::string cachedPath, cachedSig;
    static int64_t cachedTotalUs = 0;
    if (!sig.empty())
    {
        std::lock_guard<std::mutex> lk(cacheMtx);
        if (cachedPath == dbPath && cachedSig == sig) return cachedTotalUs / 1'000'000;
    }

    const char* sql = "SELECT COALESCE(SUM(duration),0) FROM reading_time;";
    sqlite3_stmt* stmt = nullptr;
    int64_t totalUs = 0;

    if (sqlite3_prepare_v2(m_dbTime, sql, -1, &stmt, nullptr) == SQLITE_OK)
    {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            totalUs = sqlite3_column_int64(stmt, 0);
    }
    sqlite3_finalize(stmt);
    if (!sig.empty())
    {
        std::lock_guard<std::mutex> lk(cacheMtx);
        cachedPath = dbPath;
        cachedSig = sig;
        cachedTotalUs = totalUs;
    }
    return totalUs / 1'000'000;   // 返回秒
}
int64_t ReadingRecorder::getBookTotalTime() const
{

    return m_book_record.totalTime;
}

// R1：阅读 tick 累计（内存态）。elapsedUs 为本 tick 前台活跃微秒；整秒结转 totalTime，
// 余数跨 tick 保留；入队一条章节时间碎片，由 drain 批次合并落 Time.db v2。
void ReadingRecorder::accumulateTick(int spineId, const std::string& chapter, int64_t elapsedUs)
{
    if (m_book_record.id < 0) return;
    if (elapsedUs < 0) elapsedUs = 0;

    m_accumUs += elapsedUs;
    const int sec = static_cast<int>(m_accumUs / 1'000'000);
    if (sec > 0) {
        m_book_record.totalTime += sec;
        m_accumUs -= static_cast<int64_t>(sec) * 1'000'000;
    }

    timeFragment frag;
    frag.path    = m_book_record.path;
    frag.title   = m_book_record.title;
    frag.author  = m_book_record.author;
    frag.spine_id = spineId;
    frag.chapter  = chapter;
    frag.timestamp = nowUs();
    m_time_frag.push_back(std::move(frag));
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
    checkpointWalIfDue();
}

// batch26/F-1：切换路径专用——纯内存快照投递，零 SQLite I/O、不等待。
// 把当前书/时间碎片的快照压入待写队列；真正写盘由后台定时器或退出时
// 的 flush()/析构统一完成。用 move 转移碎片所有权，避免后续 flush 重写旧碎片。
void ReadingRecorder::flushAsync() {
    std::lock_guard<std::mutex> lk(m_flushMtx);
    PendingFlush p;
    p.book = m_book_record;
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
            writeTimeFragments(p.frags, p.book.id);
        }
    }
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
            enable_custom_font     = ?,
            custom_font_name      = ?,
            anchor_ratio          = ?,
            anchor_fingerprint    = ?,
            anchor_snippet        = ?,
            spine_count           = ?,
            identity_key          = ?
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
    sqlite3_bind_double(stmt, 14, rec.anchorRatio);
    sqlite3_bind_text(stmt, 15, rec.anchorFingerprint.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 16, rec.anchorSnippet.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 17, rec.spineCount);
    sqlite3_bind_text(stmt, 18, rec.identityKey.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 19, rec.id);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void ReadingRecorder::flushTimeRecord()
{
    if (m_time_frag.empty()) return;
    // 失败时把碎片归还实时缓存，避免丢失（原逻辑：move 后 clear，失败再 insert 回来）
    std::vector<timeFragment> batch = std::move(m_time_frag);
    m_time_frag.clear();
    writeTimeFragments(std::move(batch), m_book_record.id, &m_time_frag);
}

// 把时间碎片写入 Time.db v2。batch 按值传入（调用方 move 或 copy 均可）；
// bookId = 当前书 books.id（<0 表示孤儿/未登记，碎片行走快照列匹配）；
// restoreTo 非空时，事务失败将 batch 归还该缓存。
void ReadingRecorder::writeTimeFragments(std::vector<timeFragment> batch,
                                         int64_t bookId,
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
    const bool orphan = bookId < 0;

    for (const timeFragment& frag : batch)
    {
        /* 3. 查询最近一条（活书按 book_id 匹配；孤儿按快照路径匹配） */
        const char* sqlSel = orphan
            ? R"(
                SELECT id, end_time, duration
                FROM reading_time
                WHERE snap_path = ? AND current_chapter = ? AND spine_id = ?
                ORDER BY end_time DESC
                LIMIT 1;
            )"
            : R"(
                SELECT id, end_time, duration
                FROM reading_time
                WHERE book_id = ? AND current_chapter = ? AND spine_id = ?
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
        if (orphan)
            sqlite3_bind_text(sel, 1, frag.path.c_str(), -1, SQLITE_STATIC);
        else
            sqlite3_bind_int64(sel, 1, bookId);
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
                (book_id, snap_path, snap_title, snap_authors, spine_id, current_chapter,
                 start_time, end_time, duration)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?);
            )";
            sqlite3_stmt* ins = nullptr;
            if (sqlite3_prepare_v2(m_dbTime, sqlIns, -1, &ins, nullptr) == SQLITE_OK)
            {
                if (orphan) {
                    sqlite3_bind_null(ins, 1);
                    sqlite3_bind_text(ins, 2, frag.path.c_str(), -1, SQLITE_STATIC);
                    sqlite3_bind_text(ins, 3, frag.title.c_str(), -1, SQLITE_STATIC);
                    sqlite3_bind_text(ins, 4, frag.author.c_str(), -1, SQLITE_STATIC);
                } else {
                    sqlite3_bind_int64(ins, 1, bookId);
                    sqlite3_bind_null(ins, 2);
                    sqlite3_bind_null(ins, 3);
                    sqlite3_bind_null(ins, 4);
                }
                sqlite3_bind_int(ins, 5, frag.spine_id);
                sqlite3_bind_text(ins, 6, frag.chapter.c_str(), -1, SQLITE_STATIC);
                sqlite3_bind_int64(ins, 7, frag.timestamp);
                sqlite3_bind_int64(ins, 8, frag.timestamp);
                sqlite3_bind_int64(ins, 9, 0);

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
