// SIMP-18 S1 回归：统计缓存的失效判据必须是 WAL 感知的。
//
// 1) WAL 新鲜度：库以 WAL 模式运行，外部连接提交（只写 -wal、主库 size/mtime
//    不变）之后，stats_model::load() 必须返回新数据。旧实现用「主库 size +
//    mtime + 头 32 字节」做签名，这一步会命中旧缓存（最多滞后一个 checkpoint
//    周期，实测约 5 分钟）。
// 2) 复合索引：ReadingRecorder 起来后 idx_reading_time_merge 必须存在，且
//    writeTimeFragments 里那条合并探测 SQL 的计划要走索引而不是全表扫。
//
// 库目录经 fs::temp_directory_path 隔离，不触碰真实记录库。

#include "../Book/ReadingRecorder.h"
#include "../Book/StatsModel.h"

#include <sqlite3.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static std::string u8(const fs::path& p) {
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// 独立连接（模拟「另一个写入方」，也是 WAL 的真实形态）。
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

static std::string text_col(sqlite3* db, const char* sql) {
    sqlite3_stmt* st = nullptr;
    std::string out;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char* p = sqlite3_column_text(st, 0);
        if (p) out.assign(reinterpret_cast<const char*>(p),
                          static_cast<size_t>(sqlite3_column_bytes(st, 0)));
    }
    if (st) sqlite3_finalize(st);
    return out;
}

// 复合索引在写线程首次运行时创建（异步），给最多 3 秒落地。
static bool wait_for_index(sqlite3* db) {
    for (int i = 0; i < 60; ++i) {
        if (scalar(db, "SELECT COUNT(*) FROM sqlite_master WHERE type='index'"
                       " AND name='idx_reading_time_merge';") == 1)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

int main() {
    const fs::path dir = fs::temp_directory_path() / "simp18_stats_wal";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const std::string dir8 = u8(dir) + "/";

    {
        // 只借构造建表建库；写线程会顺手补复合索引。
        ReadingRecorder recorder(dir);
    }

    const std::string timeDb = dir8 + "Time.db";
    sqlite3* db = open_rw(timeDb);
    CHECK(db != nullptr);
    if (!db) { fs::remove_all(dir, ec); return 1; }

    CHECK(wait_for_index(db));
    CHECK(text_col(db, "PRAGMA journal_mode;") == "wal");

    // 第一次装载（此刻库是空的）——把 stats_model 的进程内缓存预热。
    stats_model::Model empty = stats_model::load(dir8);
    CHECK(empty.timeOk);
    CHECK(empty.totalSec == 0);

    // 外部连接提交：只在 -wal 里落数据，主库在 checkpoint 前不会被改。
    CHECK(exec(db, "INSERT INTO books(path, identity_key, first_open_us, last_open_us)"
                   " VALUES('/books/a.epub','key-a',1,1);"));
    const long long bookId = scalar(db, "SELECT id FROM books WHERE path='/books/a.epub';");
    CHECK(bookId > 0);
    {
        char sql[512];
        std::snprintf(sql, sizeof(sql),
            "INSERT INTO reading_time(book_id, spine_id, current_chapter,"
            " start_time, end_time, duration)"
            " VALUES(%lld, 3, '第三章', 1763913600000000, 1763917200000000, 3600000000);",
            bookId);
        CHECK(exec(db, sql));
    }

    // WAL 新鲜度：同一进程、同一签名窗口内再装载，必须看到刚提交的 1 小时。
    stats_model::Model fresh = stats_model::load(dir8);
    CHECK(fresh.totalSec >= 3600);
    CHECK(fresh.books.size() == 1);
    if (!fresh.books.empty()) {
        CHECK(fresh.books[0].totalSec >= 3600);
    }

    // 再提交一段，仍应立刻可见（不是只有第一次失效）。
    {
        char sql[512];
        std::snprintf(sql, sizeof(sql),
            "INSERT INTO reading_time(book_id, spine_id, current_chapter,"
            " start_time, end_time, duration)"
            " VALUES(%lld, 3, '第三章', 1763917300000000, 1763919100000000, 1800000000);",
            bookId);
        CHECK(exec(db, sql));
    }
    stats_model::Model again = stats_model::load(dir8);
    CHECK(again.totalSec >= 5400);

    // 索引可用性：造 3000 行后看计划，合并探测不能再走全表扫。
    {
        std::string bulk = "BEGIN;";
        for (int i = 0; i < 3000; ++i) {
            char sql[320];
            std::snprintf(sql, sizeof(sql),
                "INSERT INTO reading_time(book_id, spine_id, current_chapter,"
                " start_time, end_time, duration)"
                " VALUES(%d, %d, '第%d章', %lld, %lld, 60000000);",
                1 + (i % 50), i % 400, i % 400,
                1764000000000000LL + i * 60000000LL,
                1764000000000000LL + i * 60000000LL + 30000000LL);
            bulk += sql;
        }
        bulk += "COMMIT;";
        CHECK(exec(db, bulk.c_str()));
    }
    CHECK(exec(db, "ANALYZE;"));
    const std::string plan = text_col(db,
        "EXPLAIN QUERY PLAN SELECT id, end_time, duration FROM reading_time"
        " WHERE book_id = 7 AND current_chapter = '第7章' AND spine_id = 7"
        " ORDER BY end_time DESC LIMIT 1;");
    std::printf("merge probe plan: %s\n", plan.c_str());
    CHECK(plan.find("idx_reading_time_merge") != std::string::npos);

    // 3) 退出路径：关书后立刻结束（只 flushAsync 投递、不等落盘），析构必须
    //    把最后几条记录写进去。这是「UI 投递 + 写线程落盘」改造最容易漏的地方。
    {
        const fs::path exitDir = fs::temp_directory_path() / "simp18_stats_exit";
        fs::remove_all(exitDir, ec);
        fs::create_directories(exitDir);
        const std::string exit8 = u8(exitDir) + "/";
        {
            ReadingRecorder recorder(exitDir);
            recorder.openBook("C:/books/exit.epub", "key-exit");
            for (int i = 0; i < 20; ++i) {
                recorder.accumulateTick(2, "第二章", 1000000);
                std::this_thread::sleep_for(std::chrono::milliseconds(3));  // 真实间隔
            }
            recorder.flushAsync();   // 只投递，不等待
        }                            // 析构：flush() + stopWriter()
        sqlite3* exitDb = open_rw(exit8 + "Time.db");
        CHECK(exitDb != nullptr);
        if (exitDb) {
            CHECK(scalar(exitDb, "SELECT COUNT(*) FROM reading_time;") >= 1);
            CHECK(scalar(exitDb, "SELECT IFNULL(SUM(duration),0) FROM reading_time;") > 0);
            sqlite3_close(exitDb);
        }
        fs::remove_all(exitDir, ec);
    }

    sqlite3_close(db);
    fs::remove_all(dir, ec);

    if (g_fail) {
        std::printf("stats_wal_freshness: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("stats_wal_freshness: ALL PASS\n");
    return 0;
}
