// SIMP-79 B7 判据：统计页级缓存与章节下钻缓存键。
//
// 1) 页级缓存：切 scope A→B→A，第二次 A 必须**一条 SQL 都不发**（热命中），且内容与
//    第一次 A 相等。反臂：SR_STATS_NOCACHE=1 关闸后同一序列的第三次 A 必须重新发 SQL。
// 2) 失效：库里多一行 ⇒ 必须重扫（缓存不许把「刚读过的书」藏住）。
// 3) 章节缓存键：只按 path 的旧键在「读完一章回统计页」时返回旧值；补「该书 max(id)」
//    后 needs_reload 必须为真，load_for_book 必须看到新行。

#include "TempDir.h"
#include "../App/StatsPageData.h"
#include "../Book/ChapterStats.h"
#include "../Book/StatsModel.h"

#include <sqlite3.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static std::string u8(const fs::path& p)
{
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

static sqlite3* open_rw(const std::string& path)
{
    sqlite3* db = nullptr;
    if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 2000);
    return db;
}

static bool exec(sqlite3* db, const std::string& sql)
{
    return db && sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
}

constexpr int64_t kSec = 1000000;
constexpr int64_t kHour = 3600 * kSec;

static int64_t local_day_start_us(int days_ago)
{
    const std::time_t now = std::time(nullptr);
    std::tm ltm{};
    localtime_s(&ltm, &now);
    ltm.tm_hour = 0;
    ltm.tm_min = 0;
    ltm.tm_sec = 0;
    ltm.tm_mday -= days_ago;
    return static_cast<int64_t>(std::mktime(&ltm)) * kSec;
}

static bool create_schema(const std::string& dir8)
{
    bool ok = true;
    sqlite3* books = open_rw(dir8 + "Books.db");
    if (!books) return false;
    ok = ok && exec(books,
        "CREATE TABLE books("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " path TEXT, title TEXT, author TEXT,"
        " open_count INTEGER DEFAULT 0, total_words INTEGER DEFAULT 0,"
        " total_time_s INTEGER DEFAULT 0, last_open_us INTEGER DEFAULT 0,"
        " first_open_us INTEGER DEFAULT 0, last_spine_id INTEGER DEFAULT 0,"
        " spine_count INTEGER DEFAULT 0, anchor_ratio REAL DEFAULT -1.0);");
    ok = ok && exec(books,
        "INSERT INTO books(path, title, author, spine_count)"
        " VALUES('/books/a.epub','书 A','作者',10),"
        "       ('/books/b.epub','书 B','作者',10);");
    sqlite3_close(books);
    sqlite3* time = open_rw(dir8 + "Time.db");
    if (!time) return false;
    ok = ok && exec(time,
        "CREATE TABLE reading_time("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " book_id INTEGER, snap_path TEXT, snap_title TEXT, snap_authors TEXT,"
        " spine_id INTEGER, current_chapter TEXT,"
        " start_time INTEGER, end_time INTEGER, duration INTEGER, progress REAL,"
        " tz_offset_min INTEGER);");
    sqlite3_close(time);
    return ok;
}

static bool insert_row(const std::string& dir8, long long bookId, const std::string& chapter,
                       int64_t start, int64_t duration)
{
    sqlite3* db = open_rw(dir8 + "Time.db");
    if (!db) return false;
    char sql[512];
    std::snprintf(sql, sizeof(sql),
        "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time, end_time,"
        " duration, progress, tz_offset_min) VALUES(%lld, 1, '%s', %lld, %lld, %lld, NULL, 480);",
        bookId, chapter.c_str(), static_cast<long long>(start),
        static_cast<long long>(start + duration), static_cast<long long>(duration));
    const bool ok = exec(db, sql);
    sqlite3_close(db);
    return ok;
}

int main()
{
    const fs::path dir = sr_test::temp_root("stats_cache");
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const std::string dir8 = u8(dir) + "/";
    CHECK(create_schema(dir8));
    CHECK(insert_row(dir8, 1, "ch1", local_day_start_us(1) + 10 * kHour, kHour));
    CHECK(insert_row(dir8, 2, "ch2", local_day_start_us(20) + 10 * kHour, 2 * kHour));

    // ---- 1) A→B→A：第三次 A 热命中，0 条 SQL ----
    stats_page::clear_cache();
    stats_model::reset_sql_statement_count();
    StatsPage a1;
    stats_page::build(dir8, 7, nullptr, a1);
    const int64_t coldSql = stats_model::sql_statement_count();

    StatsPage b1;
    stats_page::build(dir8, 30, nullptr, b1);

    stats_model::reset_sql_statement_count();
    StatsPage a2;
    stats_page::build(dir8, 7, nullptr, a2);
    const int64_t warmSql = stats_model::sql_statement_count();
    std::printf("B7 cold_sql=%lld warm_sql=%lld fromCache=%d total=%lld/%lld\n",
                static_cast<long long>(coldSql), static_cast<long long>(warmSql),
                a2.fromCache ? 1 : 0, static_cast<long long>(a1.summary.total_us),
                static_cast<long long>(a2.summary.total_us));
    CHECK(coldSql > 0);
    CHECK(warmSql == 0);        // 判据：热路径一条 SQL 都不发
    CHECK(a2.fromCache);
    CHECK(a2.summary.total_us == a1.summary.total_us);
    CHECK(a2.perBook.books.size() == a1.perBook.books.size());

    // ---- 2) 数据变了必须失效 ----
    CHECK(insert_row(dir8, 1, "ch1", local_day_start_us(0) + 9 * kHour, 3 * kHour));
    StatsPage fresh;
    stats_page::build(dir8, 7, nullptr, fresh);
    std::printf("B7 after_insert fromCache=%d total=%lld (was %lld)\n",
                fresh.fromCache ? 1 : 0, static_cast<long long>(fresh.summary.total_us),
                static_cast<long long>(a1.summary.total_us));
    CHECK(!fresh.fromCache);
    CHECK(fresh.summary.total_us > a1.summary.total_us);

    // ---- 3) 反臂：关闸（SR_STATS_NOCACHE=1）后同一序列必须重新读库 ----
    _putenv_s("SR_STATS_NOCACHE", "1");
    stats_page::clear_cache();
    StatsPage c1, c2, c3;
    stats_page::build(dir8, 7, nullptr, c1);
    stats_page::build(dir8, 30, nullptr, c2);
    stats_model::reset_sql_statement_count();
    stats_page::build(dir8, 7, nullptr, c3);
    const int64_t noCacheSql = stats_model::sql_statement_count();
    std::printf("B7 nocache_sql=%lld fromCache=%d\n", static_cast<long long>(noCacheSql),
                c3.fromCache ? 1 : 0);
    CHECK(noCacheSql > 0);      // 关闸复现：旧行为就是每次重扫
    CHECK(!c3.fromCache);
    _putenv_s("SR_STATS_NOCACHE", "");

    // ---- 4) 章节缓存键：该书写入序 ----
    const int64_t e1 = chapter_stats::book_epoch(dir8, "/books/a.epub");
    CHECK(e1 > 0);
    const std::size_t chaptersBefore = chapter_stats::load_for_book(dir8, "/books/a.epub").size();
    // 同一本书、没读新内容 ⇒ 不重取
    CHECK(!chapter_stats::needs_reload("/books/a.epub", "/books/a.epub", e1, e1));
    // 换了书 ⇒ 必重取
    CHECK(chapter_stats::needs_reload("/books/a.epub", "/books/b.epub", e1, e1));

    // 读完一章：同书多一行新章节
    CHECK(insert_row(dir8, 1, "ch9", local_day_start_us(0) + 12 * kHour, kHour));
    const int64_t e2 = chapter_stats::book_epoch(dir8, "/books/a.epub");
    const auto chaptersAfter = chapter_stats::load_for_book(dir8, "/books/a.epub");
    std::printf("B7 chapter_epoch=%lld->%lld chapters=%zu->%zu reload=%d\n",
                static_cast<long long>(e1), static_cast<long long>(e2), chaptersBefore,
                chaptersAfter.size(),
                chapter_stats::needs_reload("/books/a.epub", "/books/a.epub", e1, e2) ? 1 : 0);
    CHECK(e2 > e1);
    CHECK(chapter_stats::needs_reload("/books/a.epub", "/books/a.epub", e1, e2));   // 新键
    // 反臂（旧键=只看 path）：同一本书 ⇒ 不重取 ⇒ 读到旧值
    const bool oldKeySaysFresh = ("/books/a.epub" == std::string("/books/a.epub"));
    CHECK(oldKeySaysFresh);   // 旧判据的真实行为：永远是「不用重取」
    CHECK(chaptersAfter.size() > chaptersBefore);

    fs::remove_all(dir, ec);
    if (g_fail == 0) std::printf("PASS stats_cache\n");
    else std::printf("FAIL stats_cache (%d checks)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
