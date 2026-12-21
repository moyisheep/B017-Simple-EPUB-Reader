#include "ReadingRecorder.h"
#include "DbSignature.h"
#include "../Core/Breadcrumbs.h"   // obs::crumb：迁移留痕（core 层可直接用）
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <system_error>
#include <fstream>
#include <map>
#include <string>
// batch15：移除无条件 Win32 系统头（批13 失败清单）。原 include 实际未被使用——
// 文件内仅 sqlite3/chrono/std::filesystem 三类 API（LogPrint 为头文件内联实现），
// 数据库路径走 UTF-8 窄串 sqlite3_open；REC_DEBUG 经 std::getenv 读取。
// （fprintf 曾由系统头传递声明，现补 <cstdio> 显式化。）

// 写线程：同一批快照写失败的保留重试次数（超过即丢弃，避免死循环堵队列）。
static constexpr int kMaxWriteAttempts = 3;

static int64_t nowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// fs::path → UTF-8 窄串（供 sqlite3_open；本层不接触平台宽字符类型）。
static std::string path_u8(const std::filesystem::path& p) {
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

// S1：坏库判定的错误码集合。只认「库本身坏了」，不看 BUSY/LOCKED 这类瞬时错误——
// 把瞬时错误当坏库会误伤正常用户的数据。
static bool corrupt_code(int code)
{
    const int primary = code & 0xff;
    return primary == SQLITE_CORRUPT || primary == SQLITE_NOTADB;
}

// quick_check 只在小库上跑：几十万行的记录库上它不是免费的，大库改走
// 「首行/尾行探针」，并在用时失败后于下次启动再归档。
static constexpr uintmax_t kQuickCheckMaxBytes = 16ull * 1024 * 1024;

// 测试钩子（未实现于生产路径）：SR_DB_ARCHIVE_FAIL=1 时强制归档改名失败，
// 用来验证「改名失败 → 不建新库、不删旧库、只提示一次」这条退路。
static bool plat_db_archive_fail()
{
    const char* v = std::getenv("SR_DB_ARCHIVE_FAIL");
    return v && *v && std::string(v) != "0";
}

static std::string local_stamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm lt {};
#if defined(_WIN32)
    if (localtime_s(&lt, &now) != 0) return std::string("unknown-time");
#else
    if (localtime_r(&now, &lt) == nullptr) return std::string("unknown-time");
#endif
    char buf[32] {};
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                  lt.tm_hour, lt.tm_min, lt.tm_sec);
    return std::string(buf);
}

static std::string local_iso_now()
{
    const std::time_t now = std::time(nullptr);
    std::tm lt {};
#if defined(_WIN32)
    if (localtime_s(&lt, &now) != 0) return std::string("unknown-time");
#else
    if (localtime_r(&now, &lt) == nullptr) return std::string("unknown-time");
#endif
    char buf[32] {};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                  lt.tm_hour, lt.tm_min, lt.tm_sec);
    return std::string(buf);
}

// S1 留痕：归档动作写进应用自己的日志文件（与库同目录的 recovery.log），一行
// 记全「谁/何时/为什么/多大」。写失败一律吞掉——用户此刻只是要读书，日志不
// 是他的问题。
static void append_recovery_log(const std::filesystem::path& dbFile, const std::string& line)
{
    const std::filesystem::path logPath = dbFile.parent_path() / "recovery.log";
    std::ofstream f(logPath, std::ios::app | std::ios::binary);
    if (!f) return;
    f << line << '\n';
    f.flush();
}

static std::mutex g_recovery_mtx;
static DbRecoveryInfo g_recovery;

static void set_last_recovery(const std::string& dbName, const std::string& archiveName,
                              DbRecoveryMode mode)
{
    std::lock_guard<std::mutex> lk(g_recovery_mtx);
    g_recovery.hit = true;
    g_recovery.dbName = dbName;
    g_recovery.archiveName = archiveName;
    g_recovery.mode = mode;
}

/* ---------- 构造/析构 ---------- */
ReadingRecorder::ReadingRecorder(std::filesystem::path dbPath)
{
    m_book_record = {};
    m_time_frag = {};
    initDB(dbPath);
    startWriter();
}
ReadingRecorder::~ReadingRecorder()
{
    // 兜底：先把当前内存记录投递并等待落盘，再停写线程。退出/其他析构路径若未
    // 经过 destroy_host 的 flush()，避免最后一段阅读时长/进度丢失。
    flush();
    stopWriter();
    m_dbBook.close();
    m_dbTime.close();
}

/* ---------- 旧 Settings.db 只读迁移 ---------- */
bool ReadingRecorder::readLegacySettingsDb(const std::string& dbPath8, LegacySettings& out)
{
    srutil::SqliteDb db;
    if (!db.open_readonly(dbPath8)) return false;

    srutil::SqliteStmt stmt;
    // 旧库列名含历史拼写 diaplay_toc；缺表/无行时 out 保留构造缺省值。
    if (stmt.prepare(db.get(),
            "SELECT enable_load_epub_fonts, enable_scroll_animation,"
            " enable_hover_preview, enable_click_preview,"
            " enable_font_realtime_preview, diaplay_toc,"
            " display_status_bar, display_scroll_bar, display_frame_rate"
            " FROM settings LIMIT 1;"))
    {
        if (stmt.step() == SQLITE_ROW)
        {
            out.enableEPUBFonts           = stmt.col_int(0) != 0;
            out.enableScrollAnimation     = stmt.col_int(1) != 0;
            out.enableHoverPreview        = stmt.col_int(2) != 0;
            out.enableClickPreview        = stmt.col_int(3) != 0;
            out.enableFontRealtimePreview = stmt.col_int(4) != 0;
            out.displayTOC                = stmt.col_int(5) != 0;
            out.displayStatusBar          = stmt.col_int(6) != 0;
            out.displayScrollBar          = stmt.col_int(7) != 0;
            out.displayFrameRate          = stmt.col_int(8) != 0;
        }
    }
    return true;
}

/* ---------- 坏库处置（S1）：改名留档 + 重建 ---------- */
// 判定：sqlite3_open 失败，或 PRAGMA quick_check 不返回 "ok"（截断/零页/魔数坏/
// journal 残留都会落在这两类之一）。处置：整库连同 -wal/-shm/-journal 一起改名成
// <名>.bad-<微秒时间戳>，再重建空库。**绝不静默删除**——坏文件是唯一的取证材料。
static std::string bad_suffix() {
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
    return ".bad-" + std::to_string(us);
}

static void rename_if_exists(const std::filesystem::path& from,
                             const std::filesystem::path& to) {
    std::error_code ec;
    if (std::filesystem::exists(from, ec)) std::filesystem::rename(from, to, ec);
}

// 返回留档后的主库路径（UTF-8）；无文件可留档时返回空串。
static std::string quarantine_db(const std::filesystem::path& p, const char* why) {
    const std::string suffix = bad_suffix();
    std::filesystem::path dst = p;
    dst += suffix;
    const bool had_main = std::filesystem::exists(p);
    rename_if_exists(p, dst);
    for (const char* side : {"-wal", "-shm", "-journal"}) {
        std::filesystem::path from = p, to = dst;
        from += side;
        to += side;
        rename_if_exists(from, to);
    }
    const std::string kept = path_u8(dst.filename());
    if (had_main) {
        obs::crumb("db", "quarantined " + path_u8(p.filename()) + " -> " + kept +
                             " (" + why + ")");
        std::fprintf(stderr, "[db] quarantined %s -> %s (%s)\n",
                     path_u8(p).c_str(), path_u8(dst).c_str(), why);
    }
    return had_main ? path_u8(dst) : std::string();
}

// 只读句柄上的自检：**必须先于读写句柄**。读写句柄一打开，SQLite 就会把认不出的
// -wal/-shm 当成废弃物清掉，坏库处置要搬走的旁文件那时已经不存在了（实测：先 RW 再
// 搬，`Books.db.bad-*` 只有主库一个文件，`-wal` 已被 SQLite 删除）。只读句柄不写盘。
static bool db_file_healthy(const std::string& path8) {
    srutil::SqliteDb ro;
    if (!ro.open_readonly(path8)) return false;
    srutil::SqliteStmt st;
    if (!st.prepare(ro.get(), "PRAGMA quick_check;")) return false;
    if (st.step() != SQLITE_ROW) return false;
    return st.col_text(0) == "ok";
}

// quick_check 覆盖结构一致性：截断/页清零/文件头坏都会让它非 "ok" 或 prepare 失败。
static bool db_healthy(srutil::SqliteDb& db) {
    if (!db) return false;
    srutil::SqliteStmt st;
    if (!st.prepare(db.get(), "PRAGMA quick_check;")) return false;
    if (st.step() != SQLITE_ROW) return false;
    return st.col_text(0) == "ok";
}

/* ---------- 初始化数据库 ---------- */
void ReadingRecorder::initDB(std::filesystem::path dbPath) {
    namespace fs = std::filesystem;

    fs::create_directories(dbPath);
    fs::path db_book_path = dbPath / "Books.db";
    fs::path db_time_path = dbPath / "Time.db";

    // S1：先把「坏到不能用」的库整库改名留档，再按新库继续——不留半份坏库。
    recover_if_corrupt(db_book_path, "books");
    recover_if_corrupt(db_time_path, "reading_time");

    /* ---------- Books.db ---------- */
    // 路径以 UTF-8 窄串交给 sqlite3_open（SQLite Windows VFS 内部转宽路径），
    // 本层不接触平台宽字符类型。
    // S1：打不开或自检不过 → 留档改名 + 重建，而不是让整个记录子系统静默失效。
    // 先只读自检（不动旁文件），再决定是搬走重来还是照常打开。
    bool book_ok = db_file_healthy(path_u8(db_book_path));
    if (!book_ok && std::filesystem::exists(db_book_path))
    {
        quarantine_db(db_book_path, "integrity");
    }
    book_ok = m_dbBook.open(path_u8(db_book_path));
    if (!book_ok)
    {
        LogPrint("Books.db sqlite open failed\n");
        return;
    }

    m_dbBook.exec("PRAGMA journal_mode=WAL;");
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
            identity_key           TEXT,
            structure_version      INTEGER DEFAULT 0,
            chapter_char_offset    INTEGER DEFAULT -1,
            anchor_doc_h           REAL DEFAULT -1.0
        );
    )";
    m_dbBook.exec(sql);

    // SIMP-18 S2：开书行为（1 行/次开书，365 天保留）。result：0=成功，
    // 否则 10+LoadErrorKind；load_ms 为解析耗时（<0 = 未知）。
    m_dbBook.exec(
        "CREATE TABLE IF NOT EXISTS open_event("
        "  id       INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  book_id  INTEGER,"
        "  path     TEXT,"
        "  open_us  INTEGER NOT NULL,"
        "  load_ms  INTEGER,"
        "  result   INTEGER NOT NULL DEFAULT 0);");

    // D1：书签表（书内章节 + 文档偏移定位）
    m_dbBook.exec(
        "CREATE TABLE IF NOT EXISTS bookmarks("
        "  id          INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  book_id     INTEGER NOT NULL,"
        "  spine_id    INTEGER NOT NULL,"
        "  offset      INTEGER NOT NULL,"
        "  label       TEXT,"
        "  created_us  INTEGER NOT NULL);");

    /* ---------- Time.db（v2 结构：碎片引用 books.id，孤儿行留快照列） ---------- */
    bool time_ok = db_file_healthy(path_u8(db_time_path));
    if (!time_ok && std::filesystem::exists(db_time_path))
    {
        quarantine_db(db_time_path, "integrity");
    }
    time_ok = m_dbTime.open(path_u8(db_time_path));
    if (!time_ok)
    {
        LogPrint("Time.db sqlite open failed\n");
        return;
    }

    m_dbTime.exec("PRAGMA journal_mode=WAL;");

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
            duration         INTEGER,
            progress         REAL
        );
    )";
    m_dbTime.exec(sqlTime);

    // 旧版（v1）碎片表逐条重复 path/title/author；存在即一次性原地迁移到 v2。
    migrateTimeSchemaIfLegacy(dbPath);
    // S2：只追加 progress 列（旧行保持 NULL = 未知，不回填）。
    migrateTimeColumnsIfLegacy();
    // R3：Books.db 补齐锚点列（旧库原地 ALTER，.bak 留档，事务包裹失败回滚）。
    migrateBooksSchemaIfLegacy(dbPath);
    ensureIndexes();
}

/* ---------- S1：坏库检测与归档 ---------- */
bool ReadingRecorder::recover_if_corrupt(const std::filesystem::path& base, const char* table)
{
    std::error_code ec;
    if (!std::filesystem::exists(base, ec)) return false;      // 新装，没什么可救

    const std::string base8 = path_u8(base);
    bool corrupt = false;
    // 触发点与错误码只用于留痕：三个月后看到 .corrupt-* 文件的人要知道是哪一步、
    // 因为什么认定的。
    const char* stage = "";
    int errCode = 0;

    // 第一层（便宜）：只读打开 + 首行/尾行探针。空表返回 DONE，不算坏。
    //
    // 判据只有 SQLITE_CORRUPT / SQLITE_NOTADB 两种。BUSY / LOCKED / CANTOPEN /
    // IOERR / 磁盘满一律**不许**触发归档：我们没有单实例锁，两个进程同时开着同一
    // 本书是可能发生的，把「别人占着库」当坏库会当场把好库改名、清空用户历史。
    {
        srutil::SqliteDb probe;
        sqlite3* raw = nullptr;
        const int openRc = sqlite3_open_v2(base8.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
        if (openRc != SQLITE_OK) {
            corrupt = corrupt_code(openRc) ||
                      corrupt_code(raw ? sqlite3_extended_errcode(raw) : openRc);
            if (corrupt) {
                stage = "open_v2";
                errCode = raw ? sqlite3_extended_errcode(raw) : openRc;
            }
        }
        if (raw) sqlite3_close(raw);
        const bool usable = (openRc == SQLITE_OK) && probe.open_readonly(base8);
        if (usable) {
            const std::string head = "SELECT rowid FROM " + std::string(table) + " LIMIT 1;";
            srutil::SqliteStmt st;
            if (st.prepare(probe.get(), head.c_str())) (void)st.step();
            corrupt = corrupt_code(probe.last_error_code());
            if (corrupt) {
                stage = "read_head";
                errCode = probe.last_error_code();
            }
            if (!corrupt) {
                const std::string tail = "SELECT rowid FROM " + std::string(table) +
                                         " ORDER BY rowid DESC LIMIT 1;";
                srutil::SqliteStmt st2;
                if (st2.prepare(probe.get(), tail.c_str())) (void)st2.step();
                corrupt = corrupt_code(probe.last_error_code());
                if (corrupt) {
                    stage = "read_tail";
                    errCode = probe.last_error_code();
                }
            }
            if (!corrupt) {
                // 第二层（只在「打开成功但读行失败」时补）：小库上跑 quick_check(1)。
                const uintmax_t bytes = std::filesystem::file_size(base, ec);
                if (!ec && bytes > 0 && bytes <= kQuickCheckMaxBytes) {
                    srutil::SqliteStmt qc;
                    if (qc.prepare(probe.get(), "PRAGMA quick_check(1);") &&
                        qc.step() == SQLITE_ROW) {
                        const std::string verdict = qc.col_text(0);
                        corrupt = !(verdict == "ok" || verdict.empty());
                        if (corrupt) {
                            stage = "quick_check";
                            errCode = SQLITE_CORRUPT;
                        }
                    }
                }
            }
            // 不要显式 probe.close()：语句还在作用域里时 sqlite3_close 返回 BUSY，
            // 句柄会继续持有文件锁，后面的改名会被 Windows 拒绝。交给析构按序关闭。
        }
    }
    if (!corrupt) return false;

    // 归档：主库 + -wal + -journal 作为一个整体改名（只搬主库会让 wal 里最新的
    // 那批记录变成孤儿，反而丢数据）。
    const std::string stamp = local_stamp();
    const std::string archive = base8 + ".corrupt-" + stamp;
    // 归档字节数在改名之前取（改名之后原路径就没了）。
    uintmax_t archivedBytes = 0;
    if (const uintmax_t bytes = std::filesystem::file_size(base, ec); !ec) archivedBytes = bytes;
    // 测试钩子：强制改名失败，用来验证「改名失败绝不退化成删库重建」这条路径。
    const bool forceFail = plat_db_archive_fail();
    if (!forceFail) std::filesystem::rename(base, archive, ec);
    else ec = std::make_error_code(std::errc::device_or_resource_busy);
    if (ec) {
        // 改名失败（Windows 上被占用很常见）：**不建新库、不删旧库**，只提示一次。
        LogPrint("S1: archive rename failed (" + ec.message() +
                 "), keeping original untouched; recording disabled this run\n");
        append_recovery_log(base,
            local_iso_now() + " | " + base.filename().string() + " | stage=" + stage +
            " | err=" + std::to_string(errCode) + " | bytes=" + std::to_string(archivedBytes) +
            " | rename failed: " + ec.message() + "; original left untouched, "
            "recording disabled this run");
        set_last_recovery(base.filename().string(), std::string(),
                          DbRecoveryMode::Unavailable);
        return false;
    }
    for (const char* suffix : { "-wal", "-journal" }) {
        const std::string side = base8 + suffix;
        if (std::filesystem::exists(side)) {
            std::error_code sec;
            std::filesystem::rename(side, archive + suffix, sec);
            if (sec) LogPrint("S1: sidecar rename failed: " + std::string(suffix) + "\n");
        }
    }
    LogPrint("S1: corrupt db archived: " + archive + "\n");
    append_recovery_log(base,
        local_iso_now() + " | " + base.filename().string() + ".corrupt-" + stamp +
        " | stage=" + stage + " | err=" + std::to_string(errCode) +
        " | bytes=" + std::to_string(archivedBytes));
    set_last_recovery(base.filename().string(),
                      base.filename().string() + ".corrupt-" + stamp,
                      DbRecoveryMode::Archived);
    return true;
}

/* ---------- Time.db v1 → v2 一次性结构迁移 ---------- */
void ReadingRecorder::migrateTimeSchemaIfLegacy(const std::filesystem::path& dbDir)
{
    if (!m_dbTime) return;

    // 探测现有列：v1 含 path 列；v2 含 book_id 列；表不存在按新装处理。
    std::vector<std::string> cols;
    {
        srutil::SqliteStmt pragma;
        if (!pragma.prepare(m_dbTime.get(), "PRAGMA table_info(reading_time);"))
            return;
        while (pragma.step() == SQLITE_ROW) {
            const std::string c = pragma.col_text(1);
            if (!c.empty()) cols.push_back(c);
        }
    }
    if (cols.empty()) return;   // 新装：CREATE 已在上一步完成 v2 表

    const bool isLegacy = std::find(cols.begin(), cols.end(), "path") != cols.end();
    const bool isV2     = std::find(cols.begin(), cols.end(), "book_id") != cols.end();
    if (!isLegacy || isV2) return;

    // 1) 迁移前整库备份（WAL 先 checkpoint 折叠，再经 SQLite backup API 落成
    //    Time.db.bak 文件；旧代码路径可直接读 .bak 整体回退，不删除原件）。
    m_dbTime.exec("PRAGMA wal_checkpoint(TRUNCATE);");
    m_dbTime.backup_to(path_u8(dbDir / "Time.db.bak"));

    // 2) 书路径 → books.id 映射（活书行引用 book_id；匹配不上的为孤儿行，留快照）。
    std::map<std::string, int64_t> bookIdByPath;
    if (m_dbBook) {
        srutil::SqliteStmt bs;
        if (bs.prepare(m_dbBook.get(), "SELECT id, path FROM books;")) {
            while (bs.step() == SQLITE_ROW) {
                const int64_t id = bs.col_int64(0);
                const std::string p = bs.col_text(1);
                if (!p.empty()) bookIdByPath[p] = id;
            }
        }
    }

    if (!m_dbTime.exec("BEGIN;")) {
        LogPrint(("time-migrate BEGIN failed: " + m_dbTime.last_error() + "\n").c_str());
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
            duration         INTEGER,
            progress         REAL
        );
    )";
    if (!m_dbTime.exec(createNew)) {
        ok = false;
        LogPrint(("time-migrate create_new failed: " + m_dbTime.last_error() + "\n").c_str());
    }

    if (ok) {
        srutil::SqliteStmt old;
        if (!old.prepare(m_dbTime.get(),
                "SELECT path, title, authors, spine_id, current_chapter,"
                " start_time, end_time, duration FROM reading_time;")) {
            ok = false;
        }
        else {
            srutil::SqliteStmt ins;
            if (!ins.prepare(m_dbTime.get(),
                    "INSERT INTO reading_time_new(book_id, snap_path, snap_title, snap_authors,"
                    " spine_id, current_chapter, start_time, end_time, duration, progress)"
                    " VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, NULL);")) {
                ok = false;
            }
            while (ok && old.step() == SQLITE_ROW) {
                const std::string path  = old.col_text(0);
                const std::string title = old.col_text(1);
                const std::string author = old.col_text(2);
                const int    spine = old.col_int(3);
                const std::string chapter = old.col_text(4);
                const int64_t s = old.col_int64(5);
                const int64_t e = old.col_int64(6);
                const int64_t dur = old.col_int64(7);

                int64_t bookId = -1;
                bool orphan = true;
                if (const auto it = bookIdByPath.find(path); it != bookIdByPath.end()) {
                    bookId = it->second;
                    orphan = false;
                }

                if (orphan) {
                    ins.bind_null(1);
                    ins.bind_text(2, path);
                    ins.bind_text(3, title);
                    ins.bind_text(4, author);
                } else {
                    ins.bind_int64(1, bookId);
                    ins.bind_null(2);
                    ins.bind_null(3);
                    ins.bind_null(4);
                }
                ins.bind_int(5, spine);
                ins.bind_text(6, chapter);
                ins.bind_int64(7, s);
                ins.bind_int64(8, e);
                ins.bind_int64(9, dur);

                if (ins.step() != SQLITE_DONE) { ok = false; break; }
                ins.reset_reuse();
            }
        }
    }

    if (ok) {
        if (!m_dbTime.exec("DROP TABLE reading_time;") ||
            !m_dbTime.exec("ALTER TABLE reading_time_new RENAME TO reading_time;")) {
            ok = false;
            LogPrint(("time-migrate rename failed: " + m_dbTime.last_error() + "\n").c_str());
        }
    }

    if (!ok) {
        m_dbTime.exec("ROLLBACK;");
        LogPrint("time-migrate rolled back: legacy reading_time kept intact\n");
        return;
    }
    m_dbTime.exec("COMMIT;");
}

/* ---------- Time.db 追加列（S2 progress；只追加，不回填） ---------- */
void ReadingRecorder::migrateTimeColumnsIfLegacy()
{
    if (!m_dbTime) return;

    std::vector<std::string> cols;
    {
        srutil::SqliteStmt pragma;
        if (!pragma.prepare(m_dbTime.get(), "PRAGMA table_info(reading_time);"))
            return;
        while (pragma.step() == SQLITE_ROW) {
            const std::string c = pragma.col_text(1);
            if (!c.empty()) cols.push_back(c);
        }
    }
    if (cols.empty()) return;   // 新装：CREATE 已带该列
    if (std::find(cols.begin(), cols.end(), "progress") != cols.end()) return;

    // 纯追加列不重写任何数据页（只改 schema），事务包裹失败即回滚；
    // 不做整库 .bak（见 SIMP-18 报告 §6：追加列无需留档，回退只需忽略该列）。
    if (!m_dbTime.exec("BEGIN;")) return;
    if (!m_dbTime.exec("ALTER TABLE reading_time ADD COLUMN progress REAL;")) {
        LogPrint(("time-columns ALTER failed: " + m_dbTime.last_error() + "\n").c_str());
        m_dbTime.exec("ROLLBACK;");
        return;
    }
    m_dbTime.exec("COMMIT;");
}

/* ---------- Books.db R3 锚点列补齐（旧库原地迁移，幂等可重入） ---------- */
void ReadingRecorder::migrateBooksSchemaIfLegacy(const std::filesystem::path& dbDir)
{
    if (!m_dbBook) return;

    // 探测现有列；新装库 CREATE 已带锚点列，直接跳过。
    std::vector<std::string> cols;
    {
        srutil::SqliteStmt pragma;
        if (!pragma.prepare(m_dbBook.get(), "PRAGMA table_info(books);"))
            return;
        while (pragma.step() == SQLITE_ROW) {
            const std::string c = pragma.col_text(1);
            if (!c.empty()) cols.push_back(c);
        }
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
        // SIMP-30：位置的结构版本与章内字符偏移（只追加、不回填；缺列 = 未知）。
        { "structure_version",   "ALTER TABLE books ADD COLUMN structure_version INTEGER DEFAULT 0;" },
        { "chapter_char_offset", "ALTER TABLE books ADD COLUMN chapter_char_offset INTEGER DEFAULT -1;" },
        { "anchor_doc_h",        "ALTER TABLE books ADD COLUMN anchor_doc_h REAL DEFAULT -1.0;" },
    };
    bool missing = false;
    for (const auto& w : want)
        if (std::find(cols.begin(), cols.end(), w.name) == cols.end()) { missing = true; break; }
    if (!missing) return;

    // 迁移前整库留档（WAL 先 checkpoint 折叠，再经 backup API 落 Books.db.bak）。
    // 只在检测到缺列时走一次（幂等：列齐了上面就 return），并且对超大库跳过复制、
    // 只靠 WAL checkpoint + 事务内 ALTER 保证原子——备份是保险，不该让「打开变慢」。
    // 备份大小/耗时留一行 crumb，探针可读，避免又一条静默路径。
    {
        constexpr std::size_t kBackupSyncLimitBytes = 64u * 1024u * 1024u;
        std::error_code sizeEc;
        const auto dbBytes = std::filesystem::file_size(path_u8(dbDir / "Books.db"), sizeEc);
        const auto t0 = std::chrono::steady_clock::now();
        if (sizeEc || dbBytes <= kBackupSyncLimitBytes) {
            m_dbBook.exec("PRAGMA wal_checkpoint(TRUNCATE);");
            const bool backed = m_dbBook.backup_to(path_u8(dbDir / "Books.db.bak"));
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0).count();
            char buf[192] = {0};
            std::snprintf(buf, sizeof(buf),
                          "books-migrate backup bytes=%lld ms=%lld ok=%d",
                          static_cast<long long>(sizeEc ? 0 : dbBytes),
                          static_cast<long long>(ms), backed ? 1 : 0);
            obs::crumb("record", buf);
        } else {
            char buf[192] = {0};
            std::snprintf(buf, sizeof(buf),
                          "books-migrate backup skipped (db too large) bytes=%lld",
                          static_cast<long long>(dbBytes));
            obs::crumb("record", buf);
        }
    }

    if (!m_dbBook.exec("BEGIN;")) {
        LogPrint(("books-migrate BEGIN failed: " + m_dbBook.last_error() + "\n").c_str());
        return;
    }

    bool ok = true;
    for (const auto& w : want) {
        if (std::find(cols.begin(), cols.end(), w.name) != cols.end()) continue;
        if (!m_dbBook.exec(w.ddl)) {
            ok = false;
            LogPrint(("books-migrate ALTER failed: " + m_dbBook.last_error() + "\n").c_str());
            break;
        }
        cols.emplace_back(w.name);
    }

    if (!ok) {
        m_dbBook.exec("ROLLBACK;");
        LogPrint("books-migrate rolled back: legacy books table kept intact\n");
        return;
    }
    m_dbBook.exec("COMMIT;");
}

/* ---------- 索引补齐（幂等） ---------- */
void ReadingRecorder::ensureIndexes()
{
    if (m_dbBook) {
        // path 索引：先查重；存在重复 path 记录时退化为普通索引（保留查询语义，
        // 不做数据清理）；无重复则建唯一索引。
        bool dup = false;
        srutil::SqliteStmt chk;
        if (chk.prepare(m_dbBook.get(),
                "SELECT 1 FROM books WHERE path IS NOT NULL GROUP BY path HAVING COUNT(*) > 1 LIMIT 1;")) {
            dup = chk.step() == SQLITE_ROW;
        }
        const char* idxSql = dup
            ? "CREATE INDEX IF NOT EXISTS idx_books_path ON books(path);"
            : "CREATE UNIQUE INDEX IF NOT EXISTS idx_books_path ON books(path);";
        m_dbBook.exec(idxSql);
        // B-2：身份键非唯一索引（历史 NULL 行允许并存，查询走索引即可）。
        m_dbBook.exec(
            "CREATE INDEX IF NOT EXISTS idx_books_identity ON books(identity_key);");
    }
    if (m_dbTime) {
        // 统计区间查询走 start_time 索引。
        m_dbTime.exec(
            "CREATE INDEX IF NOT EXISTS idx_reading_time_start ON reading_time(start_time);");
    }
}

/* ---------- WAL 定期 passive checkpoint（防 WAL 无限增长） ---------- */
void ReadingRecorder::checkpointWalIfDue()
{
    if (++m_flushesSinceCheckpoint < kCheckpointEveryFlushes) return;
    m_flushesSinceCheckpoint = 0;
    if (m_dbBook) m_dbBook.exec("PRAGMA wal_checkpoint(PASSIVE);");
    if (m_dbTime) m_dbTime.exec("PRAGMA wal_checkpoint(PASSIVE);");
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
                if (m_inflight > 0) --m_inflight;
                hasStash = true;
                break;
            }
        }
    }

    // SIMP-18 S1：句柄由写线程与 UI 读路径共用，读路径与写盘串行化。
    std::lock_guard<std::mutex> db_lock(m_dbMtx);
    m_book_record = {};
    m_time_frag = {};
    BookRecord rec;
    rec.path = absolutePath;
    rec.identityKey = identityKey;

    // B-2：先按身份键查（同一本书不同路径写法复用同一行）；未命中再按原始
    // 路径查历史行（旧库/旧调用兼容）。
    srutil::SqliteStmt stmt;
    bool found = false;
    if (!identityKey.empty()) {
        if (stmt.prepare(m_dbBook.get(),
                "SELECT * FROM books WHERE identity_key=? LIMIT 1;")) {
            stmt.bind_text(1, identityKey);
            found = stmt.step() == SQLITE_ROW;
        }
        if (!found) stmt.reset();
    }
    if (!found) {
        if (!stmt.prepare(m_dbBook.get(), "SELECT * FROM books WHERE path=?;"))
            return;   // DB 损坏/锁冲突时不再对野指针 bind/step
        stmt.bind_text(1, absolutePath);
        found = stmt.step() == SQLITE_ROW;
    }

    if (found) {
        // 已存在
        rec.id = stmt.col_int64(0);
        rec.title = stmt.col_text(2);
        rec.author = stmt.col_text(3);
        rec.openCount = stmt.col_int(4);
        rec.totalWords = stmt.col_int(5);
        rec.lastSpineId = stmt.col_int(6);
        rec.lastOffset = stmt.col_int(7);
        rec.fontSize = stmt.col_int(8);
        rec.lineHeightMul = static_cast<float>(stmt.col_double(9));
        rec.docWidth = stmt.col_int(10);
        rec.totalTime = stmt.col_int(11);
        rec.lastOpenTimestamp = stmt.col_int64(13);
        rec.enableCSS = stmt.col_int(14);
        rec.enableGlobalCSS = stmt.col_int(15);
        rec.enableCustomFont = stmt.col_int(16);
        rec.fontName = stmt.col_text(17);
        // R3 锚点列（旧库迁移后补齐；缺列时 SELECT * 不返回对应位置，按默认值兜底）。
        const int colCount = stmt.col_count();
        if (colCount >= 19)
            rec.anchorRatio = static_cast<float>(stmt.col_double(18));
        if (colCount >= 20)
            rec.anchorFingerprint = stmt.col_text(19);
        if (colCount >= 21)
            rec.anchorSnippet = stmt.col_text(20);
        if (colCount >= 22)
            rec.spineCount = stmt.col_int(21);
        // B-2 身份键（尾列；迁移前旧库无此列时按空串兜底）。
        if (colCount >= 23)
            rec.identityKey = stmt.col_text(22);
        // SIMP-30 位置结构版本 / 章内字符偏移（尾列；缺列 = 旧记录，按未知兜底）。
        if (colCount >= 24)
            rec.structureVersion = stmt.col_int(23);
        if (colCount >= 25)
            rec.chapterCharOffset = stmt.col_int64(24);
        // 尾列：记录时的文档总高（-1 = 旧记录，判据退回按可用高度比较）。
        if (colCount >= 26)
            rec.anchorDocH = static_cast<float>(stmt.col_double(25));
    }
    else {
        // 新书：用当前 g_book 状态插入（先复位上面的 SELECT，避免语句占用）
        stmt.reset();
        const int64_t t = nowUs();
        if (!identityKey.empty()) {
            const char* insert = R"(
                INSERT INTO books(path, identity_key, first_open_us, last_open_us)
                VALUES(?, ?, ?, ?);
            )";
            if (stmt.prepare(m_dbBook.get(), insert)) {
                stmt.bind_text(1, absolutePath);
                stmt.bind_text(2, identityKey);
                stmt.bind_int64(3, t);
                stmt.bind_int64(4, t);
                stmt.step();
                rec.id = m_dbBook.last_insert_rowid();
            }
            // 旧库迁移失败（无 identity_key 列）：退回旧 INSERT，开书不失败。
            stmt.reset();
        }
        if (rec.id < 0) {
            const char* insert = R"(
                INSERT INTO books(path, first_open_us, last_open_us)
                VALUES(?, ?, ?);
            )";
            if (stmt.prepare(m_dbBook.get(), insert)) {
                stmt.bind_text(1, absolutePath);
                stmt.bind_int64(2, t);
                stmt.bind_int64(3, t);
                stmt.step();
                rec.id = m_dbBook.last_insert_rowid();
            }
        }
    }
    stmt.reset();

    // B-2：历史行按 path 命中且尚无身份键 → 惰性回填（幂等；绝不重写 path）。
    if (found && !identityKey.empty() && rec.identityKey.empty()) {
        srutil::SqliteStmt backfill;
        if (backfill.prepare(m_dbBook.get(),
                "UPDATE books SET identity_key=? WHERE id=? AND "
                "(identity_key IS NULL OR identity_key='');")) {
            backfill.bind_text(1, identityKey);
            backfill.bind_int64(2, rec.id);
            backfill.step();
        }
    }
    if (found && !identityKey.empty()) rec.identityKey = identityKey;

    // 更新打开次数 & 最后打开时间
    {
        const char* update = "UPDATE books SET open_count=open_count+1, last_open_us=? WHERE id=?;";
        srutil::SqliteStmt upd;
        if (upd.prepare(m_dbBook.get(), update)) {
            upd.bind_int64(1, nowUs());
            upd.bind_int64(2, rec.id);
            upd.step();
        }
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
    const std::string dbPath = m_dbTime.filename();
    // WAL 感知签名（见 DbSignature.h）：只提交进 -wal、主库未 checkpoint 时
    // 主库 size/mtime 不变，旧口径会让总时长最多滞后一个 checkpoint 周期。
    const std::string sig = dbsig::file_signature(dbPath);
    const bool has_sig = sig != "none";
    static std::mutex cacheMtx;
    static std::string cachedPath, cachedSig;
    static int64_t cachedTotalUs = 0;
    if (has_sig)
    {
        std::lock_guard<std::mutex> lk(cacheMtx);
        if (cachedPath == dbPath && cachedSig == sig) return cachedTotalUs / 1'000'000;
    }

    const char* sql = "SELECT COALESCE(SUM(duration),0) FROM reading_time;";
    srutil::SqliteStmt stmt;
    int64_t totalUs = 0;

    {
        std::lock_guard<std::mutex> db_lock(m_dbMtx);
        if (stmt.prepare(m_dbTime.get(), sql))
        {
            if (stmt.step() == SQLITE_ROW)
                totalUs = stmt.col_int64(0);
        }
    }
    if (has_sig)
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
    // S2：章内进度取自宿主刚更新的锚点比例（无锚点的分页书为 -1 = 未知）。
    frag.progress = m_book_record.anchorRatio >= 0.0f
                        ? std::clamp(m_book_record.anchorRatio, 0.0f, 1.0f)
                        : -1.0f;
    m_time_frag.push_back(std::move(frag));
}
/* ---------- 写入 / 写线程 ---------- */
// SIMP-18 S1：合并探测、事务提交、checkpoint 全部在写线程完成；UI 线程只
// queueSnapshot() 投递内存快照。旧实现在 60k 行时一轮 flush 要扫 30 次全表
// （实测 ~2.8 s）且落在 UI 线程。
void ReadingRecorder::startWriter()
{
    if (!m_dbBook && !m_dbTime) return;   // 库都打不开，没有可写的东西
    m_writer = std::thread(&ReadingRecorder::writerLoop, this);
}

void ReadingRecorder::stopWriter()
{
    {
        std::lock_guard<std::mutex> lk(m_flushMtx);
        m_writerStop = true;
    }
    m_flushCv.notify_all();
    if (m_writer.joinable()) m_writer.join();
}

// 老库补复合索引（幂等）：放在写线程首次运行，避免大库首启在 UI 线程建索引。
void ReadingRecorder::ensureMergeIndexLocked()
{
    if (m_mergeIndexReady || !m_dbTime) return;
    m_mergeIndexReady = true;
    srutil::SqliteStmt probe;
    if (probe.prepare(m_dbTime.get(),
            "SELECT 1 FROM sqlite_master WHERE type='index'"
            " AND name='idx_reading_time_merge' LIMIT 1;") &&
        probe.step() == SQLITE_ROW)
        return;
    probe.reset();
    if (!m_dbTime.exec(
            "CREATE INDEX IF NOT EXISTS idx_reading_time_merge"
            " ON reading_time(book_id, spine_id, current_chapter, end_time);"))
        LogPrint(("merge-index create failed: " + m_dbTime.last_error() + "\n").c_str());
}

void ReadingRecorder::writerLoop()
{
    {
        std::lock_guard<std::mutex> db_lock(m_dbMtx);
        ensureMergeIndexLocked();
        m_lastOpenPruneUs = nowUs();
        pruneOpenEventsLocked(m_lastOpenPruneUs);
    }

    std::unique_lock<std::mutex> lk(m_flushMtx);
    for (;;) {
        m_flushCv.wait(lk, [this] {
            return m_writerStop || !m_pending.empty() || !m_pendingOpens.empty();
        });
        if (m_pending.empty() && m_pendingOpens.empty() && m_writerStop) return;
        std::vector<PendingFlush> batch;
        std::vector<PendingOpen> opens;
        batch.swap(m_pending);
        opens.swap(m_pendingOpens);
        lk.unlock();

        std::vector<char> written(batch.size(), 1);
        {
            std::lock_guard<std::mutex> db_lock(m_dbMtx);
            for (std::size_t i = 0; i < batch.size(); ++i) {
                PendingFlush& p = batch[i];
                if (p.book.id < 0) continue;
                writeBookRecord(p.book);
                if (!p.frags.empty() && !writeTimeFragments(p.frags, p.book.id))
                    written[i] = 0;
            }
            writeOpenEventsLocked(opens);
            const int64_t now = nowUs();
            if (now - m_lastOpenPruneUs > 24LL * 3600 * 1'000'000) {
                m_lastOpenPruneUs = now;
                pruneOpenEventsLocked(now);
            }
            checkpointWalIfDue();
        }

        lk.lock();
        if (!opens.empty()) m_inflight -= opens.size();
        for (std::size_t i = 0; i < batch.size(); ++i) {
            if (written[i]) { --m_inflight; continue; }
            PendingFlush& p = batch[i];
            if (++p.attempt < kMaxWriteAttempts) {
                m_pending.push_back(std::move(p));   // 计数随条目留在队列里
            } else {
                --m_inflight;
                LogPrint("time-record dropped after repeated write failures\n");
            }
        }
        m_flushCv.notify_all();
    }
}

void ReadingRecorder::recordOpenEvent(int64_t bookId, const std::string& path,
                                      int loadMs, int result)
{
    std::lock_guard<std::mutex> lk(m_flushMtx);
    if (!m_writer.joinable()) return;
    if (m_pendingOpens.size() >= 512) m_pendingOpens.erase(m_pendingOpens.begin());
    PendingOpen event;
    event.bookId = bookId;
    event.path   = path;
    event.openUs = nowUs();
    event.loadMs = loadMs;
    event.result = result;
    m_pendingOpens.push_back(std::move(event));
    ++m_inflight;
    m_flushCv.notify_all();
}

void ReadingRecorder::writeOpenEventsLocked(std::vector<PendingOpen>& opens)
{
    if (opens.empty() || !m_dbBook) return;
    if (!m_dbBook.exec("BEGIN;")) return;
    srutil::SqliteStmt ins;
    if (!ins.prepare(m_dbBook.get(),
            "INSERT INTO open_event(book_id, path, open_us, load_ms, result)"
            " VALUES(?, ?, ?, ?, ?);")) {
        m_dbBook.exec("ROLLBACK;");
        return;
    }
    bool ok = true;
    for (const PendingOpen& event : opens) {
        if (event.bookId > 0) ins.bind_int64(1, event.bookId);
        else                  ins.bind_null(1);
        ins.bind_text(2, event.path);
        ins.bind_int64(3, event.openUs);
        if (event.loadMs >= 0) ins.bind_int(4, event.loadMs);
        else                   ins.bind_null(4);
        ins.bind_int(5, event.result);
        if (ins.step() != SQLITE_DONE) { ok = false; break; }
        ins.reset_reuse();
    }
    if (!ok || !m_dbBook.exec("COMMIT;")) {
        m_dbBook.exec("ROLLBACK;");
        LogPrint("open_event write failed; batch dropped\n");
    }
}

// 365 天保留：只在写线程跑，失败不影响正常写入（下次再试）。
void ReadingRecorder::pruneOpenEventsLocked(int64_t nowUs)
{
    if (!m_dbBook) return;
    const int64_t cutoff = nowUs - 365LL * 24 * 3600 * 1'000'000;
    srutil::SqliteStmt st;
    if (st.prepare(m_dbBook.get(), "DELETE FROM open_event WHERE open_us < ?;")) {
        st.bind_int64(1, cutoff);
        st.step();
    }
}

void ReadingRecorder::queueSnapshot()
{
    std::lock_guard<std::mutex> lk(m_flushMtx);
    if (m_book_record.id < 0) return;
    PendingFlush p;
    p.book = m_book_record;
    p.frags = std::move(m_time_frag);
    m_time_frag.clear();
    m_pending.push_back(std::move(p));
    ++m_inflight;
    m_flushCv.notify_all();
}

bool ReadingRecorder::waitIdle(int timeoutMs)
{
    std::unique_lock<std::mutex> lk(m_flushMtx);
    return m_flushCv.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                              [this] { return m_inflight == 0; });
}

void ReadingRecorder::flush()
{
    if (!m_writer.joinable()) return;
    queueSnapshot();
    if (!waitIdle(10000)) LogPrint("flush waiting timed out\n");
}

// 切换路径专用——纯内存快照投递，零 SQLite I/O、不等待。
void ReadingRecorder::flushAsync() { queueSnapshot(); }

void ReadingRecorder::flushBookRecord()
{
    queueSnapshot();
    waitIdle(10000);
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
            identity_key          = ?,
            structure_version     = ?,
            chapter_char_offset   = ?,
            anchor_doc_h          = ?
        WHERE id = ?;
    )";
    srutil::SqliteStmt stmt;
    if (!stmt.prepare(m_dbBook.get(), sql)) return;

    stmt.bind_text(1, rec.title);
    stmt.bind_text(2, rec.author);
    stmt.bind_int(3, rec.totalWords);
    stmt.bind_int(4, rec.lastSpineId);
    stmt.bind_int(5, rec.lastOffset);
    stmt.bind_int(6, rec.fontSize);
    stmt.bind_double(7, rec.lineHeightMul);
    stmt.bind_double(8, rec.docWidth);
    stmt.bind_int(9, rec.totalTime);
    stmt.bind_int(10, rec.enableCSS);
    stmt.bind_int(11, rec.enableGlobalCSS);
    stmt.bind_int(12, rec.enableCustomFont);
    stmt.bind_text(13, rec.fontName);
    stmt.bind_double(14, rec.anchorRatio);
    stmt.bind_text(15, rec.anchorFingerprint);
    stmt.bind_text(16, rec.anchorSnippet);
    stmt.bind_int(17, rec.spineCount);
    stmt.bind_text(18, rec.identityKey);
    stmt.bind_int(19, rec.structureVersion);
    stmt.bind_int64(20, rec.chapterCharOffset);
    stmt.bind_double(21, rec.anchorDocH);
    stmt.bind_int64(22, rec.id);
    stmt.step();
}

void ReadingRecorder::flushTimeRecord()
{
    if (m_time_frag.empty()) return;
    if (!m_writer.joinable()) return;
    flushAsync();
    waitIdle(10000);
}

// 把时间碎片写入 Time.db v2。batch 按值传入；bookId = 当前书 books.id
// （<0 表示孤儿/未登记，碎片行走快照列匹配）。返回 false 表示本批未落盘，
// 由写线程按 kMaxWriteAttempts 重试（不再回写到 UI 线程的碎片缓存）。
bool ReadingRecorder::writeTimeFragments(std::vector<timeFragment>& batch,
                                         int64_t bookId)
{
    if (batch.empty()) return true;

    /* 1. 按时间升序 */
    std::sort(batch.begin(), batch.end(),
        [](const timeFragment& a, const timeFragment& b)
        { return a.timestamp < b.timestamp; });

    /* 2. 事务开始 */
    if (!m_dbTime.exec("BEGIN;"))
    {
        LogPrint(("BEGIN failed: " + m_dbTime.last_error() + "\n").c_str());
        return false;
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
        srutil::SqliteStmt sel;
        if (!sel.prepare(m_dbTime.get(), sqlSel))
        {
            LogPrint(("prepare SELECT failed\n"));
            transaction_ok = false;
            continue;
        }
        if (orphan)
            sel.bind_text(1, frag.path);
        else
            sel.bind_int64(1, bookId);
        sel.bind_text(2, frag.chapter);
        sel.bind_int(3, frag.spine_id);

        bool merged = false;
        if (sel.step() == SQLITE_ROW)
        {
            int     oldId = sel.col_int(0);
            int64_t oldEnd = sel.col_int64(1);
            if (frag.timestamp >= oldEnd &&
                frag.timestamp - oldEnd <= MERGE_THRESHOLD_US)
            {
                const char* sqlUpd = R"(
                    UPDATE reading_time
                    SET end_time = ?,
                        duration = duration + (? - end_time),
                        progress = COALESCE(?, progress)
                    WHERE id = ?;
                )";
                srutil::SqliteStmt upd;
                if (upd.prepare(m_dbTime.get(), sqlUpd))
                {
                    upd.bind_int64(1, frag.timestamp);
                    upd.bind_int64(2, frag.timestamp);
                    if (frag.progress >= 0.0f) upd.bind_double(3, frag.progress);
                    else                        upd.bind_null(3);
                    upd.bind_int(4, oldId);
                    if (upd.step() != SQLITE_DONE)
                    {
                        LogPrint(("UPDATE step failed\n"));
                        transaction_ok = false;
                    }
                }
                else
                {
                    LogPrint(("prepare UPDATE failed\n"));
                    transaction_ok = false;
                }
                merged = true;
            }
        }
        sel.reset();

        if (!merged)
        {
            const char* sqlIns = R"(
                INSERT INTO reading_time
                (book_id, snap_path, snap_title, snap_authors, spine_id, current_chapter,
                 start_time, end_time, duration, progress)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?);
            )";
            srutil::SqliteStmt ins;
            if (ins.prepare(m_dbTime.get(), sqlIns))
            {
                if (orphan) {
                    ins.bind_null(1);
                    ins.bind_text(2, frag.path);
                    ins.bind_text(3, frag.title);
                    ins.bind_text(4, frag.author);
                } else {
                    ins.bind_int64(1, bookId);
                    ins.bind_null(2);
                    ins.bind_null(3);
                    ins.bind_null(4);
                }
                ins.bind_int(5, frag.spine_id);
                ins.bind_text(6, frag.chapter);
                ins.bind_int64(7, frag.timestamp);
                ins.bind_int64(8, frag.timestamp);
                ins.bind_int64(9, 0);
                if (frag.progress >= 0.0f) ins.bind_double(10, frag.progress);
                else                        ins.bind_null(10);

                if (ins.step() != SQLITE_DONE)
                {
                    LogPrint(("INSERT step failed\n"));
                    transaction_ok = false;
                }
            }
            else
            {
                LogPrint(("prepare INSERT failed\n"));
                transaction_ok = false;
            }
        }
    }

    /* 4. Commit only if every statement succeeded. */
    if (!transaction_ok || !m_dbTime.exec("COMMIT;"))
    {
        if (transaction_ok)
            LogPrint(("COMMIT failed: " + m_dbTime.last_error() + "\n").c_str());
        else
            LogPrint("Time-record transaction failed; rolling back\n");
        m_dbTime.exec("ROLLBACK;");
        return false;
    }
    return true;
}

DbRecoveryInfo last_db_recovery()
{
    std::lock_guard<std::mutex> lk(g_recovery_mtx);
    return g_recovery;
}

void reset_db_recovery_for_test()
{
    std::lock_guard<std::mutex> lk(g_recovery_mtx);
    g_recovery = DbRecoveryInfo();
}

void set_db_recovery_for_test(const DbRecoveryInfo& info)
{
    std::lock_guard<std::mutex> lk(g_recovery_mtx);
    g_recovery = info;
}
