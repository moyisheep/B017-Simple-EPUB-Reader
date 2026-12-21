// SIMP-18 S5 回归：统计范围参数化（7 / 30 / 全部）。
//
// 1) 窗口正确：最近 7 天只含窗口内的行（按重叠比例裁剪），30 天含更多，全部含全部。
// 2) 缓存键带范围：先 load(7) 再 load(30) 必须返回不同结果（不能命中同一份缓存）。
// 3) 外部提交后新范围同样刷新：WAL 只写 -wal 也要让窗口缓存失效。
// 4) 窗口视图只列窗口内有阅读的书。

#include "TempDir.h"
#include "../Book/ReadingRecorder.h"
#include "../Book/StatsModel.h"

#include <sqlite3.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static std::string u8(const fs::path& p) {
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

static sqlite3* open_rw(const std::string& path) {
    sqlite3* db = nullptr;
    if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 2000);
    return db;
}

static bool exec(sqlite3* db, const std::string& sql) {
    return db && sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
}

static long long scalar(sqlite3* db, const char* sql) {
    sqlite3_stmt* st = nullptr;
    long long value = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        value = sqlite3_column_int64(st, 0);
    if (st) sqlite3_finalize(st);
    return value;
}

constexpr int64_t kSec = 1000000;
constexpr int64_t kHour = 3600 * kSec;

// 本地日零点（days_ago 天前）的微秒时间戳。
static int64_t local_day_start_us(int days_ago)
{
    const std::time_t now = std::time(nullptr);
    std::tm ltm {};
    localtime_s(&ltm, &now);
    ltm.tm_hour = 0; ltm.tm_min = 0; ltm.tm_sec = 0;
    ltm.tm_mday -= days_ago;
    const std::time_t t = std::mktime(&ltm);
    return static_cast<int64_t>(t) * kSec;
}

static void insert_row(sqlite3* db, int64_t bookId, int64_t startUs, int64_t durUs)
{
    char sql[512];
    std::snprintf(sql, sizeof(sql),
        "INSERT INTO reading_time(book_id, spine_id, current_chapter,"
        " start_time, end_time, duration) VALUES(%lld, 1, 'ch', %lld, %lld, %lld);",
        static_cast<long long>(bookId), static_cast<long long>(startUs),
        static_cast<long long>(startUs + durUs), static_cast<long long>(durUs));
    CHECK(exec(db, sql));
}

int main() {
    const fs::path dir = sr_test::temp_root("stats_range");
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const std::string dir8 = u8(dir) + "/";

    { ReadingRecorder recorder(dir); }   // 建库建表

    sqlite3* books = open_rw(dir8 + "Books.db");
    CHECK(books != nullptr);
    if (!books) { fs::remove_all(dir, ec); return 1; }
    CHECK(exec(books, "INSERT INTO books(path, identity_key, first_open_us, last_open_us)"
                      " VALUES('/books/recent.epub','k1',1,1);"));
    CHECK(exec(books, "INSERT INTO books(path, identity_key, first_open_us, last_open_us)"
                      " VALUES('/books/old.epub','k2',1,1);"));
    const long long idRecent = scalar(books,
        "SELECT id FROM books WHERE path='/books/recent.epub';");
    const long long idOld = scalar(books,
        "SELECT id FROM books WHERE path='/books/old.epub';");
    CHECK(idRecent > 0 && idOld > 0);
    sqlite3_close(books);

    sqlite3* db = open_rw(dir8 + "Time.db");
    CHECK(db != nullptr);
    if (!db) { fs::remove_all(dir, ec); return 1; }

    // 今天 1 小时（recent）、3 天前 2 小时（recent）、10 天前 3 小时（recent）、
    // 40 天前 4 小时（old）。每段都放在本地日零点后 10:00。
    insert_row(db, idRecent, local_day_start_us(0) + 10 * kHour, 1 * kHour);
    insert_row(db, idRecent, local_day_start_us(3) + 10 * kHour, 2 * kHour);
    insert_row(db, idRecent, local_day_start_us(10) + 10 * kHour, 3 * kHour);
    insert_row(db, idOld, local_day_start_us(40) + 10 * kHour, 4 * kHour);

    // ---- 1) 三档范围 ----
    const stats_model::Model all = stats_model::load(dir8, 0);
    CHECK(all.timeOk);
    CHECK(all.totalSec == 10 * 3600);
    CHECK(all.bookCount == 2);

    const stats_model::Model last30 = stats_model::load(dir8, 30);
    CHECK(last30.totalSec == 6 * 3600);          // 今天 + 3 天 + 10 天
    CHECK(last30.books.size() == 1);             // 只有 recent 在窗口内有阅读
    if (!last30.books.empty()) CHECK(last30.books[0].path == "/books/recent.epub");

    const stats_model::Model last7 = stats_model::load(dir8, 7);
    CHECK(last7.totalSec == 3 * 3600);           // 今天 + 3 天
    CHECK(last7.books.size() == 1);
    CHECK(last7.todaySec == 3600);
    CHECK(last7.weekSec == 3 * 3600);            // 窗口内近 7 日

    // ---- 2) 缓存键含范围：切换后数值必须跟着变（不能命中同一份缓存） ----
    CHECK(stats_model::load(dir8, 7).totalSec != stats_model::load(dir8, 30).totalSec);
    CHECK(stats_model::load(dir8, 0).totalSec != stats_model::load(dir8, 30).totalSec);

    // ---- 3) 外部提交后窗口同样刷新 ----
    insert_row(db, idRecent, local_day_start_us(1) + 10 * kHour, 30 * 60 * kSec);
    const stats_model::Model refreshed7 = stats_model::load(dir8, 7);
    CHECK(refreshed7.totalSec == 3 * 3600 + 1800);
    const stats_model::Model refreshed30 = stats_model::load(dir8, 30);
    CHECK(refreshed30.totalSec == 6 * 3600 + 1800);

    sqlite3_close(db);
    fs::remove_all(dir, ec);

    if (g_fail) {
        std::printf("stats_range: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("stats_range: ALL PASS\n");
    return 0;
}
