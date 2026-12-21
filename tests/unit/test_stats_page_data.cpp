// SIMP-18 S6 回归：统计页整页装配（页族判定 / 趋势桶宽 / 端到端范围化）。
//
// 锁定的语义：
//   1) 页族书只认按页翻的扩展名（PDF/CBZ/CBR/CB7/DJVU），文字书不得判成页族；
//   2) 「全部」与长范围按周桶，短范围按日桶（避免上千根柱子）；
//   3) 端到端：同一份库里 7 天档只算窗口内时长，全部档算全量，完成率四态各自计数。

#include "TempDir.h"
#include "../App/StatsPageData.h"
#include "../Book/ReadingRecorder.h"

#include <sqlite3.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <filesystem>
#include <string>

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

static long long scalar(sqlite3* db, const char* sql)
{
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
constexpr int64_t kDay = 24 * kHour;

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

int main()
{
    // ---- 1) 页族判定 ----
    CHECK(stats_page::is_paged_book("/books/a.pdf"));
    CHECK(stats_page::is_paged_book("/books/a.cbz"));
    CHECK(stats_page::is_paged_book("/books/a.CBR"));      // 大写扩展名
    CHECK(stats_page::is_paged_book("/books/a.cb7"));
    CHECK(stats_page::is_paged_book("/books/a.djvu"));
    CHECK(!stats_page::is_paged_book("/books/a.epub"));    // 反向用例：文字书不得判成页族
    CHECK(!stats_page::is_paged_book("/books/a.txt"));
    CHECK(!stats_page::is_paged_book("/books/noext"));

    // ---- 2) 桶宽 ----
    CHECK(stats_page::trend_bucket_us(7) == kDay);
    CHECK(stats_page::trend_bucket_us(90) == kDay);        // 边界：90 天仍是日桶
    CHECK(stats_page::trend_bucket_us(91) == 7 * kDay);
    CHECK(stats_page::trend_bucket_us(0) == 7 * kDay);     // 全部 → 周桶

    // ---- 3) 端到端装配 ----
    const fs::path dir = sr_test::temp_root("stats_page_data");
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const std::string dir8 = u8(dir) + "/";

    { ReadingRecorder recorder(dir); }

    sqlite3* books = open_rw(dir8 + "Books.db");
    CHECK(books != nullptr);
    if (!books) { fs::remove_all(dir, ec); return 1; }

    // 两本书：a.epub 近 7 天读过（未读完，进度 40%）；b.pdf 全部已读完。
    const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    char buf[1024];
    std::snprintf(buf, sizeof(buf),
        "INSERT INTO books(path, identity_key, spine_count, last_spine_id, anchor_ratio,"
        " first_open_us, last_open_us) VALUES"
        "('/books/a.epub','k1',10,4,0.4,%lld,%lld),"
        "('/books/b.pdf','k2',50,50,1.0,%lld,%lld);",
        static_cast<long long>(nowUs - 3 * kDay), static_cast<long long>(nowUs - kHour),
        static_cast<long long>(nowUs - 60 * kDay), static_cast<long long>(nowUs - 40 * kDay));
    CHECK(exec(books, buf));
    const long long idA = scalar(books, "SELECT id FROM books WHERE path='/books/a.epub';");
    const long long idB = scalar(books, "SELECT id FROM books WHERE path='/books/b.pdf';");
    sqlite3_close(books);
    CHECK(idA > 0 && idB > 0);

    sqlite3* db = open_rw(dir8 + "Time.db");
    CHECK(db != nullptr);
    if (!db) { fs::remove_all(dir, ec); return 1; }
    {
        char sql[512];
        // 今天 2 小时（a.epub，页族判定的反向样本：epub 不是页族）
        std::snprintf(sql, sizeof(sql),
            "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time,"
            " end_time, duration, progress) VALUES(%lld, 4, 'ch', %lld, %lld, %lld, 0.4);",
            idA, static_cast<long long>(local_day_start_us(0) + 10 * kHour),
            static_cast<long long>(local_day_start_us(0) + 12 * kHour),
            static_cast<long long>(2 * kHour));
        CHECK(exec(db, sql));
        // 40 天前 3 小时（b.pdf，只在「全部」档出现）
        std::snprintf(sql, sizeof(sql),
            "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time,"
            " end_time, duration, progress) VALUES(%lld, 50, 'p', %lld, %lld, %lld, 1.0);",
            idB, static_cast<long long>(local_day_start_us(40) + 10 * kHour),
            static_cast<long long>(local_day_start_us(40) + 13 * kHour),
            static_cast<long long>(3 * kHour));
        CHECK(exec(db, sql));
    }
    sqlite3_close(db);

    StatsPage week;
    stats_page::build(dir8, 7, nullptr, week);
    CHECK(week.timeOk);
    CHECK(!week.cancelled);
    CHECK(!week.empty);
    CHECK(week.summary.total_us == 2 * kHour);          // 只算窗口内
    CHECK(week.perBook.books.size() == 1);
    CHECK(week.perBook.books.front().book_key == "/books/a.epub");
    CHECK(week.buildUs >= 0);
    // 没字数数据（book_cache 无该书记录）→ 不适用，不是 0
    CHECK(week.speedCpm.is_not_applicable());

    StatsPage all;
    stats_page::build(dir8, 0, nullptr, all);
    CHECK(all.summary.total_us == 5 * kHour);
    CHECK(all.perBook.books.size() == 2);
    CHECK(all.finished == 1);                          // b.pdf 读完
    CHECK(all.inProgress == 1);                        // a.epub 40% 在读
    CHECK(all.abandoned == 0);
    CHECK(all.completionUnknown == 0);

    // 空库：全新用户
    const fs::path emptyDir = sr_test::temp_root("stats_page_empty");
    fs::remove_all(emptyDir, ec);
    fs::create_directories(emptyDir);
    { ReadingRecorder recorder(emptyDir); }
    StatsPage fresh;
    stats_page::build(u8(emptyDir) + "/", 7, nullptr, fresh);
    CHECK(fresh.empty);
    CHECK(!fresh.cancelled);

    // 取消：置位后装配必须整份丢弃（cancelled = true，不产出半份数据）
    std::atomic<bool> cancel{true};
    StatsPage dropped;
    stats_page::build(dir8, 0, &cancel, dropped);
    CHECK(dropped.cancelled);
    CHECK(dropped.summary.total_us == 0);
    CHECK(dropped.perBook.books.empty());

    // ---- 4) 读速接线：注入逐书字数（真实实现读 book_cache，这里注入同一份结构） ----
    {
        const fs::path sdir = sr_test::temp_root("stats_page_speed");
        fs::remove_all(sdir, ec);
        fs::create_directories(sdir);
        const std::string sdir8 = u8(sdir) + "/";
        { ReadingRecorder recorder(sdir); }

        sqlite3* sb = open_rw(sdir8 + "Books.db");
        CHECK(sb != nullptr);
        {
            char sql[512];
            std::snprintf(sql, sizeof(sql),
                "INSERT INTO books(path, identity_key, spine_count, last_spine_id, anchor_ratio,"
                " first_open_us, last_open_us) VALUES('/books/s.epub','ks',2,1,0.5,%lld,%lld);",
                static_cast<long long>(nowUs - 2 * kHour),
                static_cast<long long>(nowUs - kHour));
            CHECK(exec(sb, sql));
        }
        const long long sid = scalar(sb, "SELECT id FROM books LIMIT 1;");
        sqlite3_close(sb);
        CHECK(sid > 0);

        sqlite3* sd = open_rw(sdir8 + "Time.db");
        CHECK(sd != nullptr);
        {
            char sql[512];
            // 同章两行：progress 0.1 → 0.7（Δ0.6 × 5000 字 = 3000 字），后一行时长 180 s
            // → 3000 / 3 分钟 = 1000 字/分。
            std::snprintf(sql, sizeof(sql),
                "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time,"
                " end_time, duration, progress) VALUES(%lld, 1, 'c', %lld, %lld, %lld, 0.1);",
                sid, static_cast<long long>(local_day_start_us(0) + 9 * kHour),
                static_cast<long long>(local_day_start_us(0) + 9 * kHour + kHour),
                static_cast<long long>(kHour));
            CHECK(exec(sd, sql));
            std::snprintf(sql, sizeof(sql),
                "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time,"
                " end_time, duration, progress) VALUES(%lld, 1, 'c', %lld, %lld, %lld, 0.7);",
                sid, static_cast<long long>(local_day_start_us(0) + 10 * kHour),
                static_cast<long long>(local_day_start_us(0) + 10 * kHour + 180 * kSec),
                static_cast<long long>(180 * kSec));
            CHECK(exec(sd, sql));
        }
        sqlite3_close(sd);

        auto words_cb = [](const std::vector<stats_model::BookStat>& books,
                           std::map<std::string, readstats::BookWords>& out) {
            for (const auto& b : books) {
                readstats::BookWords w;
                w.total_words = 10000;
                w.chapter_bytes = { 5000u, 5000u };
                out[b.path] = w;
            }
        };
        StatsPage sp;
        stats_page::build(sdir8, 7, nullptr, sp, words_cb);
        CHECK(sp.speedCpm.is_known());                     // 有字数、样本够 → 有值
        if (sp.speedCpm.is_known()) {
            CHECK(sp.speedCpm.value > 900.0 && sp.speedCpm.value < 1100.0);
        }

        // 不给字数来源 → 不适用（不是 0，也不是「样本不足」）
        StatsPage noWords;
        stats_page::build(sdir8, 7, nullptr, noWords);
        CHECK(noWords.speedCpm.is_not_applicable());
        // fs::remove_all(sdir, ec);  // DEBUG: 保留现场
    }

    // ---- 4) S1 提示链：归档记录能不能一路带到统计页，提示键给不给得出 ----
    // 正负两侧都要有：没发生归档时不许显示那一行，发生了必须显示且键非空。
    {
        reset_db_recovery_for_test();
        StatsPage plain;
        stats_page::build(dir8, 7, nullptr, plain);
        CHECK(!plain.dbRecovered);                                   // 负向：无归档 → 不显示
        CHECK(plain.dbRecoveryMode == 0);
        CHECK(stats_page::db_recovery_hint_key(plain.dbRecoveryMode).empty());

        DbRecoveryInfo info;
        info.hit = true;
        info.dbName = "Time.db";
        info.archiveName = "Time.db.corrupt-20261221-120000";
        info.mode = DbRecoveryMode::Archived;
        set_db_recovery_for_test(info);
        StatsPage hit;
        stats_page::build(dir8, 7, nullptr, hit);
        CHECK(hit.dbRecovered);                                      // 正向：归档 → 显示
        CHECK(hit.dbRecoveryMode == 1);
        CHECK(hit.dbArchiveName == info.archiveName);                 // 提示里要报出的文件名
        const std::string archivedKey = stats_page::db_recovery_hint_key(hit.dbRecoveryMode);
        CHECK(!archivedKey.empty());

        info.mode = DbRecoveryMode::Unavailable;                      // 改名失败 → 另一种文案
        info.archiveName.clear();
        set_db_recovery_for_test(info);
        StatsPage unavailable;
        stats_page::build(dir8, 7, nullptr, unavailable);
        CHECK(unavailable.dbRecovered);
        CHECK(unavailable.dbRecoveryMode == 2);
        const std::string unavailableKey =
            stats_page::db_recovery_hint_key(unavailable.dbRecoveryMode);
        CHECK(!unavailableKey.empty());
        CHECK(unavailableKey != archivedKey);                         // 不许两种状态共用一句
        reset_db_recovery_for_test();
    }

    fs::remove_all(dir, ec);
    fs::remove_all(emptyDir, ec);

    if (g_fail == 0) std::printf("stats_page_data: OK\n");
    return g_fail == 0 ? 0 : 1;
}
