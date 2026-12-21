// SIMP-18 S2 回归：schema 增量（progress 列 / open_event 表 / first_open_us 读点）。
//
// 1) progress：只追加列；新碎片带章内进度，未知时写 NULL（不是 0）。
// 2) open_event：recordOpenEvent 入队后由写线程落盘；result/load_ms 原样保留；
//    365 天前的行在写线程启动时被清理，近期行一条不少。
// 3) first_open_us：stats_model 读回每本首次打开时间与全库最早时间（原先写了没人读）。

#include "../Book/ReadingRecorder.h"
#include "../Book/StatsModel.h"

#include <sqlite3.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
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

static sqlite3* open_rw(const std::string& path) {
    sqlite3* db = nullptr;
    if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 2000);
    return db;
}

static bool exec(sqlite3* db, const char* sql) {
    return db && sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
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

static double scalar_real(sqlite3* db, const char* sql) {
    sqlite3_stmt* st = nullptr;
    double value = -1.0;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        value = sqlite3_column_double(st, 0);
    if (st) sqlite3_finalize(st);
    return value;
}

static bool column_exists(sqlite3* db, const char* table, const char* column) {
    sqlite3_stmt* st = nullptr;
    bool found = false;
    const std::string sql = std::string("PRAGMA table_info(") + table + ");";
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char* name = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
            if (name && column == std::string(name)) { found = true; break; }
        }
    }
    if (st) sqlite3_finalize(st);
    return found;
}

int main() {
    const fs::path dir = sr_test::temp_root("stats_schema_additions");
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const std::string dir8 = u8(dir) + "/";

    const int64_t nowUs =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();

    {
        ReadingRecorder rec(dir);
        rec.openBook("C:/books/progress.epub", "key-progress");

        // 有锚点：progress 落到碎片上。
        rec.m_book_record.anchorRatio = 0.42f;
        rec.accumulateTick(1, "第一章", 1000000);
        // 无锚点（分页书/未知）：同一批的另一章写 NULL。
        rec.m_book_record.anchorRatio = -1.0f;
        rec.accumulateTick(2, "第二章", 1000000);

        // 开书事件：成功 1 条 + 失败 1 条。
        rec.recordOpenEvent(rec.m_book_record.id, "C:/books/progress.epub", 120, 0);
        rec.recordOpenEvent(-1, "C:/books/broken.epub", 300, 13);
        rec.flush();
    }

    sqlite3* timeDb = open_rw(dir8 + "Time.db");
    CHECK(timeDb != nullptr);
    if (timeDb) {
        CHECK(column_exists(timeDb, "reading_time", "progress"));
        const double p1 = scalar_real(timeDb,
            "SELECT progress FROM reading_time WHERE spine_id = 1 LIMIT 1;");
        CHECK(std::fabs(p1 - 0.42) < 0.001);
        // 未知走 NULL：COUNT(progress) 只数到有值的那一行。
        CHECK(scalar(timeDb,
            "SELECT COUNT(*) FROM reading_time WHERE progress IS NULL;") == 1);
        CHECK(scalar(timeDb, "SELECT COUNT(progress) FROM reading_time;") == 1);
        sqlite3_close(timeDb);
    }

    sqlite3* booksDb = open_rw(dir8 + "Books.db");
    CHECK(booksDb != nullptr);
    if (booksDb) {
        CHECK(scalar(booksDb, "SELECT COUNT(*) FROM open_event;") == 2);
        CHECK(scalar(booksDb,
            "SELECT COUNT(*) FROM open_event WHERE book_id IS NULL AND result = 13;") == 1);
        CHECK(scalar(booksDb, "SELECT load_ms FROM open_event WHERE result = 0;") == 120);

        // 365 天保留：塞一条 400 天前的行，重启 recorder（写线程启动即清理）。
        {
            char sql[320];
            std::snprintf(sql, sizeof(sql),
                "INSERT INTO open_event(book_id, path, open_us, load_ms, result)"
                " VALUES(1, 'C:/old.epub', %lld, 50, 0);",
                static_cast<long long>(nowUs - 400LL * 86400 * 1000000));
            CHECK(exec(booksDb, sql));
        }
        CHECK(scalar(booksDb, "SELECT COUNT(*) FROM open_event;") == 3);

        // first_open_us：写进去再让 StatsModel 读。
        char sql[256];
        std::snprintf(sql, sizeof(sql),
            "UPDATE books SET first_open_us = %lld WHERE path = 'C:/books/progress.epub';",
            static_cast<long long>(nowUs - 30LL * 86400 * 1000000));
        CHECK(exec(booksDb, sql));
    }

    {
        ReadingRecorder rec(dir);   // 写线程启动 → 清理 365 天前的行
        rec.flush();
    }

    if (booksDb) {
        CHECK(scalar(booksDb, "SELECT COUNT(*) FROM open_event;") == 2);
        CHECK(scalar(booksDb, "SELECT COUNT(*) FROM open_event WHERE path = 'C:/old.epub';") == 0);
        sqlite3_close(booksDb);
    }

    // 读点：StatsModel 必须带回 first_open_us（全库最早 + 每本）。
    stats_model::Model m = stats_model::load(dir8);
    CHECK(m.booksOk);
    CHECK(m.firstUseUs > 0);
    CHECK(m.firstUseUs <= nowUs);
    bool sawBook = false;
    for (const auto& b : m.books) {
        if (b.path == "C:/books/progress.epub") {
            sawBook = true;
            CHECK(b.firstOpenUs > 0);
        }
    }
    CHECK(sawBook);

    fs::remove_all(dir, ec);
    if (g_fail) {
        std::printf("stats_schema_additions: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("stats_schema_additions: ALL PASS\n");
    if (!sr_test::cleanup_temp("stats_schema_additions", "test_stats_schema_additions")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return 0;
}
