// ReadingRecorder 记录库迁移回归（本批 N4）：
//   1) 老库升级路径：构造 v1 结构 Books.db / Time.db / Settings.db 样本（覆盖
//      正常书多章碎片、已删书孤儿碎片、同书重复打开、跨天时间线），构造
//      ReadingRecorder 触发一次性迁移；迁移前后统计逐条对照一致。
//   2) 孤儿保护：已不在 Books.db 的碎片保留书名/作者/路径快照，时长不丢。
//   3) .bak 回退：Time.db.bak 整库留档且旧结构可读；Settings.db 九开关读出。
//   4) 新装：无任何 db 时正常初始化；记录往返不丢。
// 测试目录经 sr_test::temp_root 落工作区内 .build/_testtmp/，不触碰真实记录库。

#include "../Book/ReadingRecorder.h"
#include "../Book/StatsModel.h"
#include "../Platform/Platform.h"

#include <sqlite3.h>

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <tuple>
#include <vector>
#include "TempDir.h"

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static std::string u8(const fs::path& p) {
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

static sqlite3* open_rw(const fs::path& p) {
    sqlite3* db = nullptr;
    if (sqlite3_open(u8(p).c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return nullptr;
    }
    return db;
}

static bool exec(sqlite3* db, const char* sql) {
    return db && sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

static int64_t col_int64(sqlite3_stmt* s, int i) { return sqlite3_column_int64(s, i); }
static std::string col_text(sqlite3_stmt* s, int i) {
    const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, i));
    return p ? std::string(p, sqlite3_column_bytes(s, i)) : std::string();
}

// 固定时间线：day1 / day2（跨天），单位微秒。
static constexpr int64_t US = 1'000'000;
static constexpr int64_t DAY1 = 1763913600LL * US;
static constexpr int64_t DAY2 = DAY1 + 86'400LL * US;

static const char* kPathA = "D:/books/a.epub";
static const char* kPathB = "D:/books/b.epub";
static const char* kPathC = "D:/books/c.epub";   // 已删除书（孤儿碎片）
static const char* kPathD = "D:/books/d.epub";   // 在册但零碎片（缓存兜底）

static void build_legacy_fixture(const fs::path& dir)
{
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // ---- Books.db（当前结构；A/B 在册，C 不在册）----
    sqlite3* book = open_rw(dir / "Books.db");
    exec(book, R"(
        CREATE TABLE books(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            path TEXT UNIQUE, title TEXT, author TEXT,
            open_count INTEGER DEFAULT 0, total_words INTEGER DEFAULT 0,
            last_spine_id INTEGER DEFAULT 0, last_offset INTEGER DEFAULT 0,
            font_size INTEGER DEFAULT 0, line_height_mul REAL DEFAULT 0.0,
            doc_width INTEGER DEFAULT 0, total_time_s INTEGER DEFAULT 0,
            first_open_us INTEGER DEFAULT 0, last_open_us INTEGER DEFAULT 0,
            enable_epub_css INTEGER DEFAULT 1, enable_global_css INTEGER DEFAULT 0,
            enable_custom_font INTEGER DEFAULT 0, custom_font_name TEXT);
    )");
    exec(book, "CREATE TABLE bookmarks(id INTEGER PRIMARY KEY AUTOINCREMENT,"
               " book_id INTEGER NOT NULL, spine_id INTEGER NOT NULL,"
               " offset INTEGER NOT NULL, label TEXT, created_us INTEGER NOT NULL);");
    sqlite3_stmt* ins = nullptr;
    sqlite3_prepare_v2(book, "INSERT INTO books(path,title,author) VALUES(?,?,?);", -1, &ins, nullptr);
    sqlite3_bind_text(ins, 1, kPathA, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, 2, "Book A", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, 3, "Alpha", -1, SQLITE_TRANSIENT);
    sqlite3_step(ins); sqlite3_reset(ins); sqlite3_clear_bindings(ins);
    sqlite3_bind_text(ins, 1, kPathB, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, 2, "Book B", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, 3, "Beta", -1, SQLITE_TRANSIENT);
    sqlite3_step(ins);
    sqlite3_finalize(ins);
    sqlite3_close(book);

    // ---- Time.db v1 旧结构（逐条重复 path/title/author）----
    sqlite3* time = open_rw(dir / "Time.db");
    exec(time, R"(
        CREATE TABLE reading_time(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            path TEXT, title TEXT, authors TEXT,
            spine_id INTEGER, current_chapter TEXT,
            start_time INTEGER, end_time INTEGER, duration INTEGER);
    )");
    struct Frag { const char* path; const char* title; const char* author;
                  int spine; const char* chapter; int64_t s; int64_t e; int64_t dur; };
    // duration 列与真实库一致存微秒（getTotalTime 对外折算秒）。
    const std::vector<Frag> frags = {
        // A：多章，跨 day1/day2
        { kPathA, "Book A", "Alpha", 0, "ch0", DAY1,       DAY1 + 600 * US,  600 * US },
        { kPathA, "Book A", "Alpha", 1, "ch1", DAY1 + 1200 * US, DAY1 + 1200 * US + 480 * US, 480 * US },
        { kPathA, "Book A", "Alpha", 2, "ch2", DAY2,       DAY2 + 720 * US,  720 * US },
        // B：同书重复打开（同章两条）
        { kPathB, "Book B", "Beta",  0, "ch0", DAY1 + 7200 * US, DAY1 + 7200 * US + 300 * US, 300 * US },
        { kPathB, "Book B", "Beta",  0, "ch0", DAY1 + 7800 * US, DAY1 + 7800 * US + 300 * US, 300 * US },
        // C：孤儿（书已删），跨天
        { kPathC, "Deleted Book", "Gamma", 0, "ch0", DAY1 + 10000 * US, DAY1 + 10000 * US + 500 * US, 500 * US },
        { kPathC, "Deleted Book", "Gamma", 1, "ch1", DAY2 + 5000 * US,  DAY2 + 5000 * US + 250 * US, 250 * US },
    };
    sqlite3_prepare_v2(time,
        "INSERT INTO reading_time(path,title,authors,spine_id,current_chapter,"
        "start_time,end_time,duration) VALUES(?,?,?,?,?,?,?,?);", -1, &ins, nullptr);
    for (const auto& f : frags) {
        sqlite3_bind_text(ins, 1, f.path, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, f.title, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, f.author, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(ins, 4, f.spine);
        sqlite3_bind_text(ins, 5, f.chapter, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 6, f.s);
        sqlite3_bind_int64(ins, 7, f.e);
        sqlite3_bind_int64(ins, 8, f.dur);
        sqlite3_step(ins); sqlite3_reset(ins); sqlite3_clear_bindings(ins);
    }
    sqlite3_finalize(ins);
    sqlite3_close(time);

    // ---- Settings.db v1 旧结构（九开关混合非缺省）----
    sqlite3* set = open_rw(dir / "Settings.db");
    exec(set, R"(
        CREATE TABLE settings(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            enable_load_epub_fonts INTEGER DEFAULT 1,
            enable_scroll_animation INTEGER DEFAULT 0,
            enable_hover_preview INTEGER DEFAULT 1,
            enable_click_preview INTEGER DEFAULT 1,
            enable_font_realtime_preview INTEGER DEFAULT 1,
            diaplay_toc INTEGER DEFAULT 1,
            display_status_bar INTEGER DEFAULT 1,
            display_scroll_bar INTEGER DEFAULT 1,
            display_frame_rate INTEGER DEFAULT 1);
    )");
    exec(set, "INSERT INTO settings(enable_load_epub_fonts,enable_scroll_animation,"
              "enable_hover_preview,enable_click_preview,enable_font_realtime_preview,"
              "diaplay_toc,display_status_bar,display_scroll_bar,display_frame_rate)"
              " VALUES(0,1,0,1,0,0,1,0,1);");
    sqlite3_close(set);
}

// 迁移前基线：直接读 v1 Time.db 聚合（路径 → 时长；章节 → 时长；时间线逐行；总时长）。
struct TimelineRow {
    std::string path;
    std::string chapter;
    int64_t start = 0;
    int64_t end = 0;
    int64_t dur = 0;
    bool operator<(const TimelineRow& o) const {
        return std::tie(path, chapter, start, end, dur) <
               std::tie(o.path, o.chapter, o.start, o.end, o.dur);
    }
    bool operator==(const TimelineRow& o) const {
        return std::tie(path, chapter, start, end, dur) ==
               std::tie(o.path, o.chapter, o.start, o.end, o.dur);
    }
};

struct Baseline {
    int64_t totalDur = 0;
    int rows = 0;
    std::map<std::string, int64_t> byPath;
    std::map<std::string, int64_t> byChapter;
    std::vector<TimelineRow> timeline;
};

static Baseline read_legacy_baseline(const fs::path& dir)
{
    Baseline b;
    sqlite3* time = open_rw(dir / "Time.db");
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(time,
            "SELECT path, current_chapter, start_time, end_time, duration FROM reading_time;",
            -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            TimelineRow r;
            r.path = col_text(st, 0);
            r.chapter = col_text(st, 1);
            r.start = col_int64(st, 2);
            r.end = col_int64(st, 3);
            r.dur = col_int64(st, 4);
            b.totalDur += r.dur;
            ++b.rows;
            b.byPath[r.path] += r.dur;
            b.byChapter[r.path + "|" + r.chapter] += r.dur;
            b.timeline.push_back(r);
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(time);
    return b;
}

static bool has_column(sqlite3* db, const char* table, const char* col)
{
    sqlite3_stmt* st = nullptr;
    bool found = false;
    if (sqlite3_prepare_v2(db, ("PRAGMA table_info(" + std::string(table) + ");").c_str(),
                           -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW)
            if (col_text(st, 1) == col) found = true;
        sqlite3_finalize(st);
    }
    return found;
}

static bool has_index(sqlite3* db, const char* name)
{
    sqlite3_stmt* st = nullptr;
    bool found = false;
    if (sqlite3_prepare_v2(db,
            "SELECT 1 FROM sqlite_master WHERE type='index' AND name=?;",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
        found = sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
    }
    return found;
}

static int64_t book_id_for(sqlite3* book, const std::string& path)
{
    sqlite3_stmt* st = nullptr;
    int64_t id = -1;
    if (sqlite3_prepare_v2(book, "SELECT id FROM books WHERE path=?;", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, path.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) id = col_int64(st, 0);
        sqlite3_finalize(st);
    }
    return id;
}

static void test_migrate_legacy()
{
    const fs::path dir = sr_test::temp_root("recorder_migration") / "sr_rec_migrate_legacy";
    build_legacy_fixture(dir);
    const Baseline base = read_legacy_baseline(dir);

    // 触发迁移（构造即 initDB：v1 Time.db → v2；索引补齐；.bak 留档）。
    {
        ReadingRecorder rec(dir);

        // 总时长 API 语义不变：getTotalTime 对外返回秒；基线存储单位为微秒。
        CHECK(rec.getTotalTime() == base.totalDur / 1'000'000);
        CHECK(base.totalDur == 3150LL * 1'000'000);
        CHECK(base.rows == 7);
    }

    // ---- 迁移后 v2 结构与数据核对 ----
    sqlite3* time = open_rw(dir / "Time.db");
    CHECK(time != nullptr);
    CHECK(has_column(time, "reading_time", "book_id"));
    CHECK(has_column(time, "reading_time", "snap_path"));
    CHECK(!has_column(time, "reading_time", "path"));
    CHECK(!has_column(time, "reading_time", "title"));
    CHECK(has_index(time, "idx_reading_time_start"));

    sqlite3* book = open_rw(dir / "Books.db");
    CHECK(book != nullptr);
    CHECK(has_index(book, "idx_books_path"));
    // R3：旧库锚点列原地补齐（.bak 留档；旧 last_offset 保留可读写）。
    CHECK(has_column(book, "books", "anchor_ratio"));
    CHECK(has_column(book, "books", "anchor_fingerprint"));
    CHECK(has_column(book, "books", "anchor_snippet"));
    CHECK(has_column(book, "books", "spine_count"));   // A4-1：spine 总数列随迁移补齐
    CHECK(fs::exists(dir / "Books.db.bak"));

    const int64_t idA = book_id_for(book, kPathA);
    const int64_t idB = book_id_for(book, kPathB);
    CHECK(idA > 0 && idB > 0);

    // 按 book_id / 快照路径聚合 v2 行，与基线 byPath / byChapter / 时间线对照。
    std::map<std::string, int64_t> afterPath;
    std::map<std::string, int64_t> afterChapter;
    std::vector<TimelineRow> afterTimeline;
    int rows = 0;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(time,
            "SELECT book_id, snap_path, snap_title, snap_authors, current_chapter,"
            " start_time, end_time, duration"
            " FROM reading_time;", -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const int64_t bid = col_int64(st, 0);
            const std::string snapPath = col_text(st, 1);
            const std::string snapTitle = col_text(st, 2);
            const std::string snapAuthor = col_text(st, 3);
            const std::string ch = col_text(st, 4);
            const int64_t start = col_int64(st, 5);
            const int64_t end = col_int64(st, 6);
            const int64_t dur = col_int64(st, 7);
            ++rows;

            std::string keyPath;
            if (bid > 0) {
                // 活书：快照列必须为 NULL（不重复 path/title/author）。
                CHECK(snapPath.empty());
                CHECK(snapTitle.empty());
                CHECK(snapAuthor.empty());
                keyPath = (bid == idA) ? kPathA : kPathB;
            } else {
                // 孤儿：快照保留，统计不丢。
                CHECK(snapPath == kPathC);
                CHECK(snapTitle == "Deleted Book");
                CHECK(snapAuthor == "Gamma");
                keyPath = snapPath;
            }
            afterPath[keyPath] += dur;
            afterChapter[keyPath + "|" + ch] += dur;
            afterTimeline.push_back(TimelineRow{keyPath, ch, start, end, dur});
        }
        sqlite3_finalize(st);
    }
    CHECK(rows == base.rows);
    CHECK(afterPath == base.byPath);
    CHECK(afterChapter == base.byChapter);
    std::vector<TimelineRow> baseTimeline = base.timeline;
    std::sort(baseTimeline.begin(), baseTimeline.end());
    std::sort(afterTimeline.begin(), afterTimeline.end());
    CHECK(afterTimeline == baseTimeline);

    // 孤儿时长独立核对（微秒）：C = 500 + 250 = 750s；A = 1800s；B = 600s。
    CHECK(afterPath[kPathC] == 750LL * 1'000'000);
    CHECK(afterPath[kPathA] == 1800LL * 1'000'000);
    CHECK(afterPath[kPathB] == 600LL * 1'000'000);

    sqlite3_close(book);
    sqlite3_close(time);

    // ---- Time.db.bak：整库留档，旧 v1 结构可读、基线一致 ----
    const fs::path bak = dir / "Time.db.bak";
    CHECK(fs::exists(bak));
    sqlite3* bakDb = open_rw(bak);
    CHECK(bakDb != nullptr);
    CHECK(has_column(bakDb, "reading_time", "path"));
    int64_t bakTotal = 0;
    sqlite3_stmt* bst = nullptr;
    if (sqlite3_prepare_v2(bakDb, "SELECT COALESCE(SUM(duration),0) FROM reading_time;",
                           -1, &bst, nullptr) == SQLITE_OK) {
        if (sqlite3_step(bst) == SQLITE_ROW) bakTotal = col_int64(bst, 0);
        sqlite3_finalize(bst);
    }
    CHECK(bakTotal == base.totalDur);
    sqlite3_close(bakDb);

    // ---- Settings.db v1 九开关只读读出（值与夹具一致）----
    LegacySettings legacy;
    CHECK(ReadingRecorder::readLegacySettingsDb(u8(dir / "Settings.db"), legacy));
    CHECK(legacy.enableEPUBFonts == false);
    CHECK(legacy.enableScrollAnimation == true);
    CHECK(legacy.enableHoverPreview == false);
    CHECK(legacy.enableClickPreview == true);
    CHECK(legacy.enableFontRealtimePreview == false);
    CHECK(legacy.displayTOC == false);
    CHECK(legacy.displayStatusBar == true);
    CHECK(legacy.displayScrollBar == false);
    CHECK(legacy.displayFrameRate == true);

    std::printf("[MIGRATE_LEGACY] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

static void test_fresh_install()
{
    const fs::path dir = sr_test::temp_root("recorder_migration") / "sr_rec_migrate_fresh";
    std::error_code ec;
    fs::remove_all(dir, ec);

    ReadingRecorder rec(dir);
    CHECK(rec.getTotalTime() == 0);
    CHECK(fs::exists(dir / "Books.db"));
    CHECK(fs::exists(dir / "Time.db"));

    std::printf("[FRESH_INSTALL] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

static void test_roundtrip_persistence()
{
    const fs::path dir = sr_test::temp_root("recorder_migration") / "sr_rec_migrate_roundtrip";
    std::error_code ec;
    fs::remove_all(dir, ec);

    {
        ReadingRecorder rec(dir);
        rec.openBook(kPathA);
        rec.m_book_record.title = "Book A";
        rec.m_book_record.totalWords = 12345;
        rec.m_book_record.lastSpineId = 2;
        rec.m_book_record.lastOffset = 345;
        rec.m_book_record.spineCount = 12;   // A4-1：全书 spine 总数往返
        rec.flush();
    }
    {
        ReadingRecorder rec(dir);
        rec.openBook(kPathA);
        CHECK(rec.m_book_record.totalWords == 12345);
        CHECK(rec.m_book_record.lastSpineId == 2);
        CHECK(rec.m_book_record.lastOffset == 345);
        CHECK(rec.m_book_record.spineCount == 12);
        CHECK(rec.m_book_record.title == "Book A");
    }

    std::printf("[ROUNDTRIP_PERSIST] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

static void test_anchor_roundtrip()
{
    const fs::path dir = sr_test::temp_root("recorder_migration") / "sr_rec_anchor";
    std::error_code ec;
    fs::remove_all(dir, ec);

    {
        ReadingRecorder rec(dir);
        rec.openBook(kPathA);
        auto& r = rec.m_book_record;
        r.title = "Book A";
        r.lastSpineId = 2;
        r.lastOffset = 345;                       // 旧像素偏移保留兼容
        r.anchorRatio = 0.42f;                    // R3：章内比例锚点
        r.anchorFingerprint = "0123456789abcdef"; // blake16 指纹
        r.anchorSnippet = "片段上下文窗口";
        // R1 tick：两次 2.5s → 整秒累计 5s（余数跨 tick 结转），碎片入队待 drain。
        rec.accumulateTick(2, "ch2", 2'500'000);
        rec.accumulateTick(2, "ch2", 2'500'000);
        CHECK(rec.m_book_record.totalTime == 5);
        rec.flush();
    }
    {
        ReadingRecorder rec(dir);
        rec.openBook(kPathA);
        CHECK(rec.m_book_record.lastOffset == 345);
        CHECK(std::fabs(rec.m_book_record.anchorRatio - 0.42f) < 1e-6f);
        CHECK(rec.m_book_record.anchorFingerprint == "0123456789abcdef");
        CHECK(rec.m_book_record.anchorSnippet == "片段上下文窗口");
        CHECK(rec.m_book_record.totalTime == 5);
    }

    // DB 列与锚点值落库核对（旧 last_offset 同行保留）。
    sqlite3* book = open_rw(dir / "Books.db");
    CHECK(book != nullptr);
    CHECK(has_column(book, "books", "anchor_ratio"));
    CHECK(has_column(book, "books", "anchor_fingerprint"));
    CHECK(has_column(book, "books", "anchor_snippet"));
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(book,
            "SELECT anchor_ratio, anchor_fingerprint, anchor_snippet, last_offset "
            "FROM books WHERE path=?;", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, kPathA, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            CHECK(std::fabs(sqlite3_column_double(st, 0) - 0.42) < 1e-6);
            CHECK(col_text(st, 1) == "0123456789abcdef");
            CHECK(col_text(st, 2) == "片段上下文窗口");
            CHECK(col_int64(st, 3) == 345);
        } else {
            CHECK(false);
        }
        sqlite3_finalize(st);
    } else {
        CHECK(false);
    }
    sqlite3_close(book);

    // Time.db：tick 碎片按章/时间戳落库（v2 结构）。
    sqlite3* time = open_rw(dir / "Time.db");
    int frag = 0;
    if (sqlite3_prepare_v2(time,
            "SELECT COUNT(*) FROM reading_time WHERE spine_id=2 AND current_chapter='ch2';",
            -1, &st, nullptr) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) frag = static_cast<int>(col_int64(st, 0));
        sqlite3_finalize(st);
    }
    CHECK(frag > 0);
    sqlite3_close(time);

    std::printf("[ANCHOR_ROUNDTRIP] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// ---- 统计模型多书语料（StatsModel 聚合口径回归） ----
static void build_stats_multibook_fixture(const fs::path& dir)
{
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // Books.db：A/B/D 在册（C 已删，不入册）；A 缓存 total_time_s 与碎片合计刻意
    // 不一致（1790 vs 1800），用于核对排行口径以 Time.db 碎片为事实源。
    sqlite3* book = open_rw(dir / "Books.db");
    exec(book, R"(
        CREATE TABLE books(
            id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT UNIQUE, title TEXT, author TEXT,
            open_count INTEGER DEFAULT 0, total_words INTEGER DEFAULT 0,
            last_spine_id INTEGER DEFAULT 0, last_offset INTEGER DEFAULT 0,
            font_size INTEGER DEFAULT 0, line_height_mul REAL DEFAULT 0.0,
            doc_width INTEGER DEFAULT 0, total_time_s INTEGER DEFAULT 0,
            first_open_us INTEGER DEFAULT 0, last_open_us INTEGER DEFAULT 0,
            enable_epub_css INTEGER DEFAULT 1, enable_global_css INTEGER DEFAULT 0,
            enable_custom_font INTEGER DEFAULT 0, custom_font_name TEXT,
            anchor_ratio REAL DEFAULT -1.0, anchor_fingerprint TEXT, anchor_snippet TEXT);
    )");
    sqlite3_stmt* ins = nullptr;
    sqlite3_prepare_v2(book,
        "INSERT INTO books(path,title,author,open_count,total_words,total_time_s,last_open_us)"
        " VALUES(?,?,?,?,?,?,?);", -1, &ins, nullptr);
    auto bindBook = [&](const char* p, const char* t, const char* a,
                        int oc, int tw, int tts, int64_t last) {
        sqlite3_bind_text(ins, 1, p, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, t, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, a, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(ins, 4, oc);
        sqlite3_bind_int(ins, 5, tw);
        sqlite3_bind_int64(ins, 6, tts);
        sqlite3_bind_int64(ins, 7, last);
        sqlite3_step(ins); sqlite3_reset(ins); sqlite3_clear_bindings(ins);
    };
    bindBook(kPathA, "Book A", "Alpha", 5, 12000, 1790, DAY2);
    bindBook(kPathB, "Book B", "Beta",  2,  3000,  600, DAY1 + 7800LL * US);
    bindBook(kPathD, "Book D", "Delta", 3,  8000,   42, DAY1);
    sqlite3_finalize(ins);
    sqlite3_close(book);

    // Time.db v2：A 多章跨天 / B 同章两段 / C 孤儿两段 / D 零碎片。
    sqlite3* time = open_rw(dir / "Time.db");
    exec(time, R"(
        CREATE TABLE reading_time(
            id INTEGER PRIMARY KEY AUTOINCREMENT, book_id INTEGER,
            snap_path TEXT, snap_title TEXT, snap_authors TEXT,
            spine_id INTEGER, current_chapter TEXT,
            start_time INTEGER, end_time INTEGER, duration INTEGER);
    )");
    struct Frag { int64_t bid; const char* sp; const char* st; const char* sa;
                  int spine; const char* ch; int64_t s; int64_t e; int64_t dur; };
    const std::vector<Frag> frags = {
        { 1, nullptr, nullptr, nullptr, 0, "ch0", DAY1,               DAY1 + 600LL * US,              600LL * US },
        { 1, nullptr, nullptr, nullptr, 1, "ch1", DAY1 + 1200LL * US, DAY1 + 1200LL * US + 480LL * US, 480LL * US },
        { 1, nullptr, nullptr, nullptr, 2, "ch2", DAY2,               DAY2 + 720LL * US,              720LL * US },
        { 2, nullptr, nullptr, nullptr, 0, "ch0", DAY1 + 7200LL * US, DAY1 + 7200LL * US + 300LL * US, 300LL * US },
        { 2, nullptr, nullptr, nullptr, 0, "ch0", DAY1 + 7800LL * US, DAY1 + 7800LL * US + 300LL * US, 300LL * US },
        { 0, kPathC, "Deleted Book", "Gamma", 0, "ch0", DAY1 + 10000LL * US, DAY1 + 10000LL * US + 500LL * US, 500LL * US },
        { 0, kPathC, "Deleted Book", "Gamma", 1, "ch1", DAY2 + 5000LL * US,  DAY2 + 5000LL * US + 250LL * US, 250LL * US },
    };
    sqlite3_prepare_v2(time,
        "INSERT INTO reading_time(book_id,snap_path,snap_title,snap_authors,spine_id,"
        " current_chapter,start_time,end_time,duration) VALUES(?,?,?,?,?,?,?,?,?);",
        -1, &ins, nullptr);
    for (const auto& f : frags) {
        if (f.bid > 0) {
            sqlite3_bind_int64(ins, 1, f.bid);
            sqlite3_bind_null(ins, 2); sqlite3_bind_null(ins, 3); sqlite3_bind_null(ins, 4);
        } else {
            sqlite3_bind_null(ins, 1);
            sqlite3_bind_text(ins, 2, f.sp, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ins, 3, f.st, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ins, 4, f.sa, -1, SQLITE_TRANSIENT);
        }
        sqlite3_bind_int(ins, 5, f.spine);
        sqlite3_bind_text(ins, 6, f.ch, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 7, f.s);
        sqlite3_bind_int64(ins, 8, f.e);
        sqlite3_bind_int64(ins, 9, f.dur);
        sqlite3_step(ins); sqlite3_reset(ins); sqlite3_clear_bindings(ins);
    }
    sqlite3_finalize(ins);
    sqlite3_close(time);
}

static const stats_model::BookStat* find_book(const stats_model::Model& m, const std::string& key)
{
    for (const auto& b : m.books) if (b.key == key) return &b;
    return nullptr;
}

static void test_stats_multibook()
{
    const fs::path dir = sr_test::temp_root("recorder_migration") / "sr_stats_multibook";
    build_stats_multibook_fixture(dir);
    const stats_model::Model m = stats_model::load(u8(dir));

    CHECK(m.timeOk);
    CHECK(m.booksOk);
    CHECK(m.bookCount == 3);
    CHECK(m.totalSec == 3150);

    const stats_model::BookStat* a = find_book(m, kPathA);
    CHECK(a != nullptr);
    CHECK(a && a->orphan == false);
    CHECK(a && a->totalSec == 1800);
    CHECK(a && a->cachedTotalSec == 1790);   // 缓存口径与碎片口径分离，排行取碎片
    CHECK(a && a->openCount == 5);
    CHECK(a && a->totalWords == 12000);
    CHECK(a && a->sessionCount == 2);
    CHECK(a && a->avgSessionSec == 900);

    const stats_model::BookStat* c = find_book(m, kPathC);
    CHECK(c != nullptr);
    CHECK(c && c->orphan == true);
    CHECK(c && c->totalSec == 750);
    CHECK(c && c->openCount == 0);
    CHECK(c && c->totalWords == 0);
    CHECK(c && c->title == "Deleted Book");
    CHECK(c && c->sessionCount == 2);

    const stats_model::BookStat* b = find_book(m, kPathB);
    CHECK(b != nullptr);
    CHECK(b && b->totalSec == 600);
    CHECK(b && b->openCount == 2);
    CHECK(b && b->sessionCount == 1);

    const stats_model::BookStat* d = find_book(m, kPathD);
    CHECK(d != nullptr);
    CHECK(d && d->fragUs == 0);
    CHECK(d && d->totalSec == 42);           // 零碎片在册书：缓存兜底入列
    CHECK(d && d->openCount == 3);
    CHECK(d && d->totalWords == 8000);

    // 排行：碎片时长 desc；孤儿 C 夹在 A/B 之间，删书不丢排行。
    CHECK(m.books.size() == 4);
    CHECK(m.books[0].key == kPathA);
    CHECK(m.books[1].key == kPathC);
    CHECK(m.books[2].key == kPathB);
    CHECK(m.books[3].key == kPathD);

    // 时段分布合计 = 总碎片时长；热力图覆盖两个有阅读日。
    int64_t hourUs = 0;
    for (auto v : m.hourUs) hourUs += v;
    CHECK(hourUs == 3150LL * US);
    CHECK(m.heatDays.size() == 2);
    CHECK(m.longestSessionUs > 0);

    std::printf("[STATS_MULTIBOOK] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

static void test_stats_empty()
{
    const fs::path dir = sr_test::temp_root("recorder_migration") / "sr_stats_empty";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const stats_model::Model m = stats_model::load(u8(dir));
    CHECK(!m.timeOk);
    CHECK(!m.booksOk);
    CHECK(m.totalSec == 0);
    CHECK(m.bookCount == 0);
    CHECK(m.books.empty());
    std::printf("[STATS_EMPTY] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// B-2：旧库（无 identity_key 列）升级后按身份键复用同一行并回填身份键；
// 同一本书换路径写法仍命中同一行（id/进度保留），path 列不被重写。
static void test_identity_compat()
{
    const fs::path dir = sr_test::temp_root("recorder_migration") / "sr_rec_identity_compat";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // 旧结构 Books.db：无 identity_key / anchor / spine_count 列，已有一行。
    sqlite3* book = open_rw(dir / "Books.db");
    exec(book, R"(
        CREATE TABLE books(
            id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT UNIQUE, title TEXT, author TEXT,
            open_count INTEGER DEFAULT 0, total_words INTEGER DEFAULT 0,
            last_spine_id INTEGER DEFAULT 0, last_offset INTEGER DEFAULT 0,
            font_size INTEGER DEFAULT 0, line_height_mul REAL DEFAULT 0.0,
            doc_width INTEGER DEFAULT 0, total_time_s INTEGER DEFAULT 0,
            first_open_us INTEGER DEFAULT 0, last_open_us INTEGER DEFAULT 0,
            enable_epub_css INTEGER DEFAULT 1, enable_global_css INTEGER DEFAULT 0,
            enable_custom_font INTEGER DEFAULT 0, custom_font_name TEXT);
    )");
    exec(book, "INSERT INTO books(path,title,author,open_count)"
               " VALUES('D:/books/a.epub','Book A','Alpha',5);");
    sqlite3_close(book);

    const std::string idKey = "d:/books/a.epub";
    int64_t id1 = -1;
    {
        ReadingRecorder rec(dir);   // initDB：迁移补列 + 建身份索引
        rec.openBook(kPathA, idKey);   // 旧行按 path 命中 → 回填身份键
        id1 = rec.m_book_record.id;
        CHECK(id1 > 0);
        CHECK(rec.m_book_record.identityKey == idKey);
        CHECK(rec.m_book_record.openCount == 5);   // 复用旧行，未新建
        rec.m_book_record.title = "Book A";
        rec.m_book_record.lastSpineId = 7;
        rec.m_book_record.lastOffset = 888;
        rec.flush();
    }

    // 换路径写法（反斜杠）但同一身份键：仍命中同一行且进度一致。
    {
        ReadingRecorder rec(dir);
        rec.openBook("D:\\books\\a.epub", idKey);
        CHECK(rec.m_book_record.id == id1);
        CHECK(rec.m_book_record.lastSpineId == 7);
        CHECK(rec.m_book_record.lastOffset == 888);
    }

    sqlite3* db = open_rw(dir / "Books.db");
    CHECK(db != nullptr);
    CHECK(has_column(db, "books", "identity_key"));
    CHECK(has_index(db, "idx_books_identity"));
    int rows = 0;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT COUNT(*), SUM(CASE WHEN path='D:/books/a.epub' AND identity_key=?"
            " THEN 1 ELSE 0 END) FROM books;", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, idKey.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            rows = static_cast<int>(col_int64(st, 0));
            CHECK(col_int64(st, 1) == 1);   // path 原样保留且身份键已回填
        }
        sqlite3_finalize(st);
    }
    CHECK(rows == 1);   // 两种路径写法只对应一行
    sqlite3_close(db);

    // 新书带身份键插入：落库后按身份键可再读回。
    {
        ReadingRecorder rec(dir);
        rec.openBook("D:/books/new.epub", "d:/books/new.epub");
        CHECK(rec.m_book_record.id > 0);
        CHECK(rec.m_book_record.identityKey == "d:/books/new.epub");
    }

    std::printf("[IDENTITY_COMPAT] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

int main()
{
    test_migrate_legacy();
    test_fresh_install();
    test_roundtrip_persistence();
    test_anchor_roundtrip();
    test_identity_compat();
    test_stats_multibook();
    test_stats_empty();
    std::printf("TEST_RECORDER_MIGRATION: %s (failures=%d)\n", g_fail == 0 ? "ALL PASS" : "FAIL", g_fail);
    if (!sr_test::cleanup_temp("recorder_migration", "test_recorder_migration")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return g_fail == 0 ? 0 : 1;
}
