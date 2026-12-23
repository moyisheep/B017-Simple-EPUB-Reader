// SIMP-79 数据一致性判据（统计页缺陷批 2 的 A1/A2/A3）。
//
// 三条判据各只判一件事，且都能在旧实现上变红：
//   1) KPI 与柱图同尺：同一 scope 下 summary.total_us == trend.total_us（差 0）。
//      旧实现 summarize 不接 range、不裁行 ⇒ SQL 的 6 h 余量里的行只进 KPI 不进柱图。
//   2) 分桶按「行」取偏移：写入期落的 tz_offset_min 变了日桶/小时桶，而改系统时区
//      不再重排历史（两条独立的失败面，各一条断言）。
//   3) 会话折叠确定性：同 (start,end) 不同书的两行，折叠后归谁不许取决于输入顺序
//      （旧实现只按 (start,end) 排序 ⇒ 由 std::sort 的稳定性决定）。
//
// 夹具自建 schema（不经 ReadingRecorder）：这样同一份用例在「加列前」的旧实现上也能
// 跑，缺列时旧 reader 按显式 SELECT 列表忽略它——红臂是「数值错」，不是「建表失败」。

#include "TempDir.h"
#include "../App/StatsPageData.h"

#include <sqlite3.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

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

// 固定 UTC 时刻（判据要跨季节，不能用「现在」）。
static int64_t utc_us(int year, int month, int day, int hour, int minute)
{
    std::tm t{};
    t.tm_year = year - 1900;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = minute;
    return static_cast<int64_t>(_mkgmtime(&t)) * kSec;
}

// 当前系统时区偏移（分钟）。用于自证「TZ 改了确实生效」——量具先能分辨。
static int current_tz_offset_min()
{
    const std::time_t now = std::time(nullptr);
    std::tm lt{};
    if (localtime_s(&lt, &now) != 0) return 0;
    return static_cast<int>((_mkgmtime(&lt) - now) / 60);
}

static fs::path fresh_dir(const char* name)
{
    const fs::path dir = sr_test::temp_root(name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

// 与 ReadingRecorder v2 等价的表结构 + tz_offset_min 追加列（见 code-conventions：
// 新列一律追加到表尾）。Books.db 只建 load() 会查询的那些列。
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
                       int64_t start, int64_t end, int64_t duration, int tz_offset_min)
{
    sqlite3* db = open_rw(dir8 + "Time.db");
    if (!db) return false;
    char sql[512];
    std::snprintf(sql, sizeof(sql),
        "INSERT INTO reading_time(book_id, spine_id, current_chapter, start_time, end_time,"
        " duration, progress, tz_offset_min) VALUES(%lld, 1, '%s', %lld, %lld, %lld, NULL, %d);",
        bookId, chapter.c_str(), static_cast<long long>(start), static_cast<long long>(end),
        static_cast<long long>(duration), tz_offset_min);
    const bool ok = exec(db, sql);
    sqlite3_close(db);
    return ok;
}

// ---------------- A1：KPI 与柱图同尺 ----------------
static void case_a1_summary_matches_trend()
{
    const fs::path dir = fresh_dir("stats_a1");
    const std::string dir8 = u8(dir) + "/";
    CHECK(create_schema(dir8));

    const int64_t windowStart = local_day_start_us(6);   // days=7 的窗口起点
    // 窗口内 1 小时
    CHECK(insert_row(dir8, 1, "ch1", local_day_start_us(1) + 10 * kHour,
                     local_day_start_us(1) + 11 * kHour, kHour, 480));
    // 跨窗口边界：窗口起点前 3 小时开始，窗口内 30 分钟结束（SQL 6 h 余量会把它捞上来）
    CHECK(insert_row(dir8, 2, "ch2", windowStart - 3 * kHour, windowStart + 30 * 60 * kSec,
                     static_cast<int64_t>(3.5 * 3600) * kSec, 480));

    StatsPage page;
    stats_page::build(dir8, 7, nullptr, page);
    CHECK(page.timeOk);
    CHECK(page.summary.total_us > 0);
    CHECK(page.trend.total_us > 0);
    std::printf("A1 summary.total_us=%lld trend.total_us=%lld hours.total_us=%lld"
                " (windowStart=%lld)\n",
                static_cast<long long>(page.summary.total_us),
                static_cast<long long>(page.trend.total_us),
                static_cast<long long>(page.hours.total_us),
                static_cast<long long>(windowStart));
    CHECK(page.summary.total_us == page.trend.total_us);   // 判据：差 0
    CHECK(page.hours.total_us == page.trend.total_us);     // 同一把尺

    std::error_code ec;
    fs::remove_all(dir, ec);
}

// ---------------- A2：分桶偏移按行走 ----------------
static void case_a2_per_row_offset()
{
    const fs::path dir = fresh_dir("stats_a2");
    const std::string dir8 = u8(dir) + "/";
    CHECK(create_schema(dir8));

    // 两行各自写库时的偏移不同（模拟夏令时/跨时区）：A 在 UTC+2，B 在 UTC+8。
    const int64_t aStart = utc_us(2026, 6, 1, 20, 0);    // +120 → 本地 06-01 22:00
    const int64_t bStart = utc_us(2026, 12, 1, 20, 0);   // +480 → 本地 12-02 04:00
    CHECK(insert_row(dir8, 1, "a", aStart, aStart + kHour, kHour, 120));
    CHECK(insert_row(dir8, 2, "b", bStart, bStart + kHour, kHour, 480));

    StatsPage first;
    stats_page::build(dir8, 0, nullptr, first);
    const int64_t dayA = readstats::day_number(aStart, 120);
    const int64_t dayB = readstats::day_number(bStart, 480);

    int64_t gotA = -1, gotB = -1;
    for (const auto& d : first.summary.days) {
        if (d.day_num == dayA) gotA = d.us;
        if (d.day_num == dayB) gotB = d.us;
    }
    std::printf("A2 dayA=%lld got=%lld dayB=%lld got=%lld hours[4]=%lld hours[22]=%lld\n",
                static_cast<long long>(dayA), static_cast<long long>(gotA),
                static_cast<long long>(dayB), static_cast<long long>(gotB),
                static_cast<long long>(first.summary.hour_us[4]),
                static_cast<long long>(first.summary.hour_us[22]));
    CHECK(gotA == kHour);   // A 落回它自己的本地日
    CHECK(gotB == kHour);   // B 落回它自己的本地日
    CHECK(first.summary.hour_us[22] == kHour);   // A 的本地小时 = 22
    CHECK(first.summary.hour_us[4] == kHour);    // B 的本地小时 = 4

    // 改系统时区 ±12 h 再查：日桶 / 小时桶必须逐项相同（历史不跟着今天的时区重排）。
    const fs::path dirCopy = fresh_dir("stats_a2_tz");
    const std::string copy8 = u8(dirCopy) + "/";
    std::error_code ec;
    fs::copy_file(dir / "Books.db", dirCopy / "Books.db", fs::copy_options::overwrite_existing, ec);
    fs::copy_file(dir / "Time.db", dirCopy / "Time.db", fs::copy_options::overwrite_existing, ec);

    const int before = current_tz_offset_min();
    _putenv_s("TZ", "XXX-12");   // POSIX 口径：比 UTC 快 12 小时
    _tzset();
    const int after = current_tz_offset_min();
    std::printf("A2 tz_offset before=%d after=%d\n", before, after);

    StatsPage shifted;
    stats_page::build(copy8, 0, nullptr, shifted);

    int sameDays = (first.summary.days.size() == shifted.summary.days.size()) ? 1 : 0;
    if (sameDays) {
        for (std::size_t i = 0; i < first.summary.days.size(); ++i) {
            if (first.summary.days[i].day_num != shifted.summary.days[i].day_num ||
                first.summary.days[i].us != shifted.summary.days[i].us) {
                sameDays = 0;
                break;
            }
        }
    }
    const bool sameHours =
        std::memcmp(first.summary.hour_us.data(), shifted.summary.hour_us.data(),
                    sizeof(first.summary.hour_us)) == 0;
    std::printf("A2 tz-armed same_days=%d same_hours=%d\n", sameDays, sameHours ? 1 : 0);
    CHECK(after != before);    // 量具自证：TZ 确实生效了（否则下面两条是空断言）
    CHECK(sameDays == 1);
    CHECK(sameHours);

    _putenv_s("TZ", "");
    _tzset();
    fs::remove_all(dir, ec);
    fs::remove_all(dirCopy, ec);
}

// ---------------- A3：会话折叠确定性 ----------------
static void case_a3_fold_deterministic()
{
    readstats::Params params;
    params.now_us = utc_us(2026, 12, 20, 12, 0);
    params.tz_offset_min = 480;

    readstats::SessionRow z;
    z.book_key = "/books/z-late.epub";
    z.start_us = utc_us(2026, 12, 1, 10, 0);
    z.end_us = z.start_us + kHour;
    z.duration_us = kHour;
    readstats::SessionRow a;
    a.book_key = "/books/a-early.epub";
    a.start_us = z.start_us;
    a.end_us = z.end_us;
    a.duration_us = kHour;

    std::string firstBook;
    int flips = 0;
    int empty = 0;
    for (int i = 0; i < 100; ++i) {
        std::vector<readstats::SessionRow> rows;
        if (i % 2 == 0) { rows.push_back(z); rows.push_back(a); }
        else            { rows.push_back(a); rows.push_back(z); }
        const readstats::Summary s = readstats::summarize(rows, params);
        if (s.sessions.empty()) { ++empty; continue; }
        const std::string book = s.sessions[0].book_key;
        if (firstBook.empty()) firstBook = book;
        else if (book != firstBook) ++flips;
    }
    std::printf("A3 folds=100 empty=%d flips=%d book=%s\n", empty, flips, firstBook.c_str());
    CHECK(empty == 0);
    CHECK(flips == 0);   // 判据：结果与输入顺序无关

    // 接线：写入序（rowid）先 B 后 A ⇒ 折叠归 B（若 row_id 没从 SQL 读上来，会落到
    // book_key 兜底 = A，本条就会红）。
    const fs::path dir = fresh_dir("stats_a3");
    const std::string dir8 = u8(dir) + "/";
    CHECK(create_schema(dir8));
    const int64_t s0 = utc_us(2026, 12, 3, 10, 0);
    CHECK(insert_row(dir8, 2, "b", s0, s0 + kHour, kHour, 480));   // id=1 → book b
    CHECK(insert_row(dir8, 1, "a", s0, s0 + kHour, kHour, 480));   // id=2 → book a
    StatsPage page;
    stats_page::build(dir8, 0, nullptr, page);
    CHECK(!page.summary.sessions.empty());
    if (!page.summary.sessions.empty()) {
        std::printf("A3 db_fold_book=%s (expect /books/b.epub)\n",
                    page.summary.sessions[0].book_key.c_str());
        CHECK(page.summary.sessions[0].book_key == "/books/b.epub");
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// ---------------- A1b：窗口上界（未来时间戳的行） ----------------
// 简报给的反臂（start = windowStart - 3h）在现实现里不会复现：load_rows 自己按
// windowStart 裁过一遍（StatsModelRows.cpp:92-101），那一行在进聚合前就被切了。
// 真正能破「KPI == 柱图」的是**上界**：load_rows 没有上界过滤，未来时间戳（时钟
// 回拨/手改系统时间）的行会进 summarize，却被 trend/heatmap 的 range.end_us 丢掉。
static void case_a1b_future_row()
{
    const fs::path dir = fresh_dir("stats_a1b");
    const std::string dir8 = u8(dir) + "/";
    CHECK(create_schema(dir8));

    CHECK(insert_row(dir8, 1, "ch1", local_day_start_us(1) + 10 * kHour,
                     local_day_start_us(1) + 11 * kHour, kHour, 480));
    // 两天后的行（在 7 天窗口上界之外）
    CHECK(insert_row(dir8, 2, "ch2", local_day_start_us(-2) + 10 * kHour,
                     local_day_start_us(-2) + 11 * kHour, kHour, 480));

    StatsPage page;
    stats_page::build(dir8, 7, nullptr, page);
    std::printf("A1b summary.total_us=%lld trend.total_us=%lld\n",
                static_cast<long long>(page.summary.total_us),
                static_cast<long long>(page.trend.total_us));
    CHECK(page.summary.total_us == page.trend.total_us);

    std::error_code ec;
    fs::remove_all(dir, ec);
}

int main()
{
    case_a1_summary_matches_trend();
    case_a1b_future_row();
    case_a2_per_row_offset();
    case_a3_fold_deterministic();
    if (g_fail == 0) std::printf("PASS stats_consistency\n");
    else std::printf("FAIL stats_consistency (%d checks)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
