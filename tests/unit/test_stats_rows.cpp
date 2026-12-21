// SIMP-18 S6 回归：会话行读取（范围 / progress 缺失 / 中途取消）。
//
// 1) 范围：7 天只回窗口内的行，且按重叠比例裁剪；0 = 全部。
// 2) progress：NULL 行必须 progress_known=false（未知），不是 0。
// 3) 取消：cancel 置位后扫描中途中止（cancelled=true），供快速切范围时"真的停下"。

#include "TempDir.h"
#include "../Book/ReadingRecorder.h"
#include "../Book/StatsModel.h"

#include <sqlite3.h>

#include <atomic>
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

int main() {
    const fs::path dir = sr_test::temp_root("stats_rows");
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const std::string dir8 = u8(dir) + "/";

    { ReadingRecorder recorder(dir); }

    sqlite3* books = open_rw(dir8 + "Books.db");
    CHECK(books != nullptr);
    if (!books) { fs::remove_all(dir, ec); return 1; }
    CHECK(exec(books, "INSERT INTO books(path, identity_key, first_open_us, last_open_us)"
                      " VALUES('/books/a.epub','k1',1,1);"));
    const long long bookId = scalar(books, "SELECT id FROM books LIMIT 1;");
    sqlite3_close(books);
    CHECK(bookId > 0);

    sqlite3* db = open_rw(dir8 + "Time.db");
    CHECK(db != nullptr);
    if (!db) { fs::remove_all(dir, ec); return 1; }

    // 今天（带 progress）、3 天前（progress NULL）、10 天前（带 progress）、40 天前。
    {
        char sql[512];
        std::snprintf(sql, sizeof(sql),
            "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time,"
            " end_time, duration, progress) VALUES(%lld, 1, 'ch', %lld, %lld, %lld, 0.42);",
            static_cast<long long>(bookId),
            static_cast<long long>(local_day_start_us(0) + 10 * kHour),
            static_cast<long long>(local_day_start_us(0) + 11 * kHour),
            static_cast<long long>(kHour));
        CHECK(exec(db, sql));
        std::snprintf(sql, sizeof(sql),
            "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time,"
            " end_time, duration, progress) VALUES(%lld, 1, 'ch', %lld, %lld, %lld, NULL);",
            static_cast<long long>(bookId),
            static_cast<long long>(local_day_start_us(3) + 10 * kHour),
            static_cast<long long>(local_day_start_us(3) + 12 * kHour),
            static_cast<long long>(2 * kHour));
        CHECK(exec(db, sql));
        std::snprintf(sql, sizeof(sql),
            "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time,"
            " end_time, duration, progress) VALUES(%lld, 1, 'ch', %lld, %lld, %lld, 0.9);",
            static_cast<long long>(bookId),
            static_cast<long long>(local_day_start_us(10) + 10 * kHour),
            static_cast<long long>(local_day_start_us(10) + 13 * kHour),
            static_cast<long long>(3 * kHour));
        CHECK(exec(db, sql));
        std::snprintf(sql, sizeof(sql),
            "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time,"
            " end_time, duration, progress) VALUES(%lld, 1, 'ch', %lld, %lld, %lld, 0.5);",
            static_cast<long long>(bookId),
            static_cast<long long>(local_day_start_us(40) + 10 * kHour),
            static_cast<long long>(local_day_start_us(40) + 14 * kHour),
            static_cast<long long>(4 * kHour));
        CHECK(exec(db, sql));
    }

    // ---- 1) 范围 ----
    const auto week = stats_model::load_rows(dir8, 7);
    CHECK(week.timeOk);
    CHECK(week.rows.size() == 2);
    CHECK(week.windowStartUs > 0);
    int64_t weekUs = 0;
    bool sawProgress = false, sawNull = false;
    for (const auto& r : week.rows) {
        weekUs += r.duration_us;
        CHECK(r.book_key == "/books/a.epub");
        if (r.progress_known && r.progress > 0.4 && r.progress < 0.5) sawProgress = true;
        if (!r.progress_known) sawNull = true;
    }
    CHECK(weekUs == 3 * kHour);
    CHECK(sawProgress);
    CHECK(sawNull);                 // NULL progress → 未知，不是 0

    const auto all = stats_model::load_rows(dir8, 0);
    CHECK(all.rows.size() == 4);
    CHECK(all.windowStartUs == 0);

    const auto month = stats_model::load_rows(dir8, 30);
    CHECK(month.rows.size() == 3);

    // ---- 2) 取消：先置位，扫描应中途停下 ----
    {
        std::atomic<bool> cancel{true};
        const auto aborted = stats_model::load_rows(dir8, 0, &cancel);
        CHECK(aborted.cancelled);
    }
    {
        std::atomic<bool> cancel{false};
        const auto normal = stats_model::load_rows(dir8, 0, &cancel);
        CHECK(!normal.cancelled);
        CHECK(normal.rows.size() == 4);
    }

    sqlite3_close(db);
    fs::remove_all(dir, ec);

    if (g_fail) {
        std::printf("stats_rows: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("stats_rows: ALL PASS\n");
    return 0;
}
