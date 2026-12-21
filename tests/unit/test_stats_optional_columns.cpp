// SIMP-16 回归：books 表的「只追加」列缺失时，统计聚合不能整条查询失败。
//
// 事故背景：`spine_count` 是 ReadingRecorder 用 ALTER TABLE ... ADD COLUMN 后加的。
// StatsModel 的 SELECT 直接写上 `ifnull(spine_count,0)`，一旦库还没跑过迁移（旧库、
// 测试夹具），整条 SELECT 就是 SQLITE_ERROR → booksById 为空 → 统计页/主页书单整片
// 空白。口径要求「缺失当未知，不当 0」：探测不到列时不查该列，字段保持 -1。
//
// 本测试用两份夹具：
//   A 旧结构（无 last_spine_id / spine_count）→ 不报错、书单非空、进度为未知(-1)
//   B 当前结构（有这两列）→ 值被正确读回
// 纯 sqlite3 + 标准库，零 wx；库目录经 sr_test::temp_root 落工作区内。
#include "../Book/StatsModel.h"

#include <sqlite3.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
#include "TempDir.h"

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

std::string u8(const fs::path& p)
{
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

sqlite3* open_rw(const fs::path& path)
{
    sqlite3* db = nullptr;
    if (sqlite3_open(u8(path).c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return nullptr;
    }
    return db;
}

bool exec(sqlite3* db, const char* sql)
{
    return db && sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

// Time.db 只建最小结构：一条碎片，够让 load() 走进 Books 聚合分支。
void write_time_db(const fs::path& dir)
{
    sqlite3* time = open_rw(dir / "Time.db");
    exec(time, R"(
        CREATE TABLE reading_time(
            id INTEGER PRIMARY KEY AUTOINCREMENT, book_id INTEGER,
            snap_path TEXT, snap_title TEXT, snap_authors TEXT,
            spine_id INTEGER, current_chapter TEXT,
            start_time INTEGER, end_time INTEGER, duration INTEGER);
    )");
    const int64_t start = 1735689600000000LL;   // 固定时刻，避免依赖当天
    sqlite3_stmt* ins = nullptr;
    sqlite3_prepare_v2(time,
        "INSERT INTO reading_time(book_id,spine_id,current_chapter,start_time,end_time,duration)"
        " VALUES(1,0,'ch0',?,?,?);", -1, &ins, nullptr);
    sqlite3_bind_int64(ins, 1, start);
    sqlite3_bind_int64(ins, 2, start + 90LL * 1000000LL);
    sqlite3_bind_int64(ins, 3, 90LL * 1000000LL);
    sqlite3_step(ins);
    sqlite3_finalize(ins);
    sqlite3_close(time);
}

// legacy_schema=true：老 books 表（没有 last_spine_id / spine_count）。
void write_books_db(const fs::path& dir, bool legacy_schema)
{
    sqlite3* book = open_rw(dir / "Books.db");
    if (legacy_schema) {
        exec(book, R"(
            CREATE TABLE books(
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                path TEXT UNIQUE, title TEXT, author TEXT,
                open_count INTEGER DEFAULT 0, total_words INTEGER DEFAULT 0,
                font_size INTEGER DEFAULT 0, line_height_mul REAL DEFAULT 0.0,
                doc_width INTEGER DEFAULT 0, total_time_s INTEGER DEFAULT 0,
                first_open_us INTEGER DEFAULT 0, last_open_us INTEGER DEFAULT 0);
        )");
        exec(book, "INSERT INTO books(id,path,title,author,open_count,total_time_s,"
                   " last_open_us) VALUES(1,'/legacy/a.epub','旧库书 A','作者甲',3,120,"
                   " 1735689600000000);");
        exec(book, "INSERT INTO books(id,path,title,author,open_count,total_time_s,"
                   " last_open_us) VALUES(2,'/legacy/b.epub','旧库书 B','作者乙',1,60,"
                   " 1735603200000000);");
    } else {
        exec(book, R"(
            CREATE TABLE books(
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                path TEXT UNIQUE, title TEXT, author TEXT,
                open_count INTEGER DEFAULT 0, total_words INTEGER DEFAULT 0,
                last_spine_id INTEGER DEFAULT 0, last_offset INTEGER DEFAULT 0,
                font_size INTEGER DEFAULT 0, line_height_mul REAL DEFAULT 0.0,
                doc_width INTEGER DEFAULT 0, total_time_s INTEGER DEFAULT 0,
                first_open_us INTEGER DEFAULT 0, last_open_us INTEGER DEFAULT 0,
                spine_count INTEGER DEFAULT 0);
        )");
        exec(book, "INSERT INTO books(id,path,title,author,open_count,total_time_s,"
                   " last_open_us,last_spine_id,spine_count)"
                   " VALUES(1,'/current/a.epub','新库书 A','作者甲',3,120,"
                   " 1735689600000000,3,12);");
    }
    sqlite3_close(book);
}

} // namespace

int main()
{
    const fs::path base = sr_test::temp_root("stats_optional_columns");
    std::error_code ec;
    fs::remove_all(base, ec);

    // ---- A：旧结构（迁移未跑）----
    {
        const fs::path dir = base / "legacy";
        fs::create_directories(dir, ec);
        write_books_db(dir, /*legacy_schema=*/true);
        write_time_db(dir);

        const stats_model::Model m = stats_model::load(u8(dir));
        CHECK(m.booksOk);                       // 库能打开
        CHECK(m.timeOk);
        if (m.books.empty()) {
            std::printf("FAIL legacy: books 为空——缺列导致整条 SELECT 失败\n");
            ++g_fail;
        } else {
            // 元数据必须照常读回（证明查询没有整条失败）。
            bool sawA = false;
            for (const stats_model::BookStat& b : m.books) {
                if (b.path == "/legacy/a.epub") {
                    sawA = true;
                    CHECK(b.title == "旧库书 A");
                    CHECK(b.author == "作者甲");
                    CHECK(b.openCount == 3);
                    CHECK(b.cachedTotalSec == 120);
                }
                // 缺列 = 未知(-1)，不是 0（0 会被当成「第一章」）。
                CHECK(b.lastSpine == -1);
                CHECK(b.spineCount == -1);
            }
            CHECK(sawA);
        }
        CHECK(m.bookCount == 2);
    }

    // ---- B：当前结构，值必须被读回 ----
    {
        const fs::path dir = base / "current";
        fs::create_directories(dir, ec);
        write_books_db(dir, /*legacy_schema=*/false);
        write_time_db(dir);

        const stats_model::Model m = stats_model::load(u8(dir));
        CHECK(m.booksOk);
        CHECK(!m.books.empty());
        if (!m.books.empty()) {
            const stats_model::BookStat& b = m.books.front();
            CHECK(b.path == "/current/a.epub");
            CHECK(b.lastSpine == 3);
            CHECK(b.spineCount == 12);
        }
    }

    fs::remove_all(base, ec);
    if (g_fail == 0) std::printf("PASS stats_optional_columns\n");
    if (!sr_test::cleanup_temp("stats_optional_columns", "test_stats_optional_columns")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return g_fail == 0 ? 0 : 1;
}
