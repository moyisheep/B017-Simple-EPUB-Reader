// ReadingStats 纯函数聚合回归（SIMP-18 S3）。
//
// 覆盖 Captain 指定的边界：单会话 / 跨午夜 / 跨时区 / 时长为 0 / 进度回退 /
// 极长会话（8 小时挂机）。全部输入显式给出 now 与时区，不依赖系统时间。

#include "../Book/ReadingStats.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static constexpr int64_t kSec = 1000000;
static constexpr int64_t kMin = 60 * kSec;
static constexpr int64_t kHour = 60 * kMin;
// 2026-01-15 00:00:00 UTC
static constexpr int64_t T0 = 1767225600LL * kSec + 14LL * 86400 * kSec;

static readstats::SessionRow row(const std::string& book, int spine,
                                 int64_t start, int64_t duration,
                                 bool progress_known, double progress)
{
    readstats::SessionRow r;
    r.book_key = book;
    r.spine_id = spine;
    r.start_us = start;
    r.end_us = start + duration;
    r.duration_us = duration;
    r.progress_known = progress_known;
    r.progress = progress;
    return r;
}

static readstats::Params params(int64_t now, int tz = 0)
{
    readstats::Params p;
    p.now_us = now;
    p.tz_offset_min = tz;
    return p;
}

int main() {
    // ---- 1) 单会话：30 分钟 ----
    {
        std::vector<readstats::SessionRow> rows{
            row("a", 1, T0 + 20 * kHour, 30 * kMin, false, 0.0)};
        const auto s = readstats::summarize(rows, params(T0 + 22 * kHour));
        CHECK(s.total_us == 30 * kMin);
        CHECK(s.today_us == 30 * kMin);
        CHECK(s.active_days == 1);
        CHECK(s.current_streak == 1);
        CHECK(s.longest_streak == 1);
        CHECK(s.day_avg_us.is_known() && s.day_avg_us.value == 30 * kMin);
        CHECK(s.best_day_us.is_known() && s.best_day_us.value == 30 * kMin);
        CHECK(s.sessions.size() == 1);
        CHECK(s.avg_session_us.is_known() && s.avg_session_us.value == 30 * kMin);
        CHECK(s.median_session_us.is_known() && s.median_session_us.value == 30 * kMin);
        CHECK(s.longest_session_us.is_known() && s.longest_session_us.value == 30 * kMin);
        CHECK(s.session_buckets[3] == 1);   // 30–60 分钟桶（含端点 30）
        CHECK(s.hour_us[20] == 30 * kMin);
        CHECK(s.skipped_rows == 0);
    }

    // ---- 2) 跨午夜：23:30 → 00:30，按比例摊到两天 ----
    {
        std::vector<readstats::SessionRow> rows{
            row("a", 1, T0 + 23 * kHour + 30 * kMin, 60 * kMin, false, 0.0)};
        const auto s = readstats::summarize(rows, params(T0 + 25 * kHour));
        CHECK(s.days.size() == 2);
        CHECK(s.active_days == 2);
        if (s.days.size() == 2) {
            CHECK(std::llabs(s.days[0].us - 30 * kMin) <= kSec);
            CHECK(std::llabs(s.days[1].us - 30 * kMin) <= kSec);
        }
        CHECK(std::llabs(s.today_us - 30 * kMin) <= kSec);
        CHECK(s.total_us == 60 * kMin);
    }

    // ---- 3) 跨时区：同一 UTC 时刻在 UTC+8 落到次日本地日 ----
    {
        std::vector<readstats::SessionRow> rows{
            row("a", 1, T0 + 20 * kHour, 30 * kMin, false, 0.0)};
        const auto utc = readstats::summarize(rows, params(T0 + 22 * kHour, 0));
        const auto cst = readstats::summarize(rows, params(T0 + 22 * kHour, 480));
        CHECK(cst.today_us == 30 * kMin);       // 本地看仍是「今天」
        CHECK(utc.today_us == 30 * kMin);
        const int64_t day_utc = readstats::day_number(T0 + 20 * kHour, 0);
        const int64_t day_cst = readstats::day_number(T0 + 20 * kHour, 480);
        CHECK(day_cst == day_utc + 1);
    }

    // ---- 4) 时长为 0 / 负：整行跳过，指标为「未知」而不是 0 ----
    {
        std::vector<readstats::SessionRow> rows{
            row("a", 1, T0 + 10 * kHour, 0, false, 0.0),
            row("a", 1, T0 + 11 * kHour, -5 * kMin, false, 0.0)};
        const auto s = readstats::summarize(rows, params(T0 + 12 * kHour));
        CHECK(s.skipped_rows == 2);
        CHECK(s.total_us == 0);
        CHECK(s.days.empty());
        CHECK(s.day_avg_us.is_unknown());
        CHECK(s.avg_session_us.is_unknown());
        CHECK(s.longest_streak == 0);
    }

    // ---- 5) 进度回退：往回翻不计速；只统计正向增量 ----
    {
        readstats::BookWords words;
        words.total_words = 3000;
        words.chapter_bytes = {3000};
        std::map<std::string, readstats::BookWords> table{{"a", words}};

        // 4 行同章、每行 5 分钟：0.1 → 0.5 → 0.2（回退）→ 0.9
        std::vector<readstats::SessionRow> rows{
            row("a", 0, T0 + 8 * kHour, 5 * kMin, true, 0.1),
            row("a", 0, T0 + 8 * kHour + 6 * kMin, 5 * kMin, true, 0.5),
            row("a", 0, T0 + 8 * kHour + 12 * kMin, 5 * kMin, true, 0.2),
            row("a", 0, T0 + 8 * kHour + 18 * kMin, 5 * kMin, true, 0.9)};
        const auto speed = readstats::reading_speed_cpm(rows, table, params(T0 + 9 * kHour));
        CHECK(speed.is_known());
        if (speed.is_known()) {
            // 计入 0.4 + 0.7 = 1.1 章 = 3300 字 / 10 分钟 = 330 字/分
            CHECK(std::fabs(speed.value - 330.0) < 1.0);
        }

        // 全是回退 → 没有正向样本 → 未知
        std::vector<readstats::SessionRow> backwards{
            row("a", 0, T0 + 8 * kHour, 5 * kMin, true, 0.8),
            row("a", 0, T0 + 8 * kHour + 6 * kMin, 5 * kMin, true, 0.3)};
        CHECK(readstats::reading_speed_cpm(backwards, table,
                                           params(T0 + 9 * kHour)).is_unknown());
    }

    // ---- 6) 极长会话（8 小时挂机）：不崩、进最长会话，且不进读速样本 ----
    {
        readstats::BookWords words;
        words.total_words = 3000;
        words.chapter_bytes = {3000};
        std::map<std::string, readstats::BookWords> table{{"a", words}};
        std::vector<readstats::SessionRow> rows{
            row("a", 0, T0 + 8 * kHour, 8 * kHour, true, 0.9),
            row("a", 0, T0 + 16 * kHour + kMin, 5 * kMin, true, 0.95)};
        const auto s = readstats::summarize(rows, params(T0 + 17 * kHour));
        CHECK(s.longest_session_us.is_known() &&
              s.longest_session_us.value >= 8 * kHour);
        CHECK(s.session_buckets[5] == 1);   // >120 分钟桶
        const auto speed = readstats::reading_speed_cpm(rows, table, params(T0 + 17 * kHour));
        // 唯一正向样本是 8h 那条（被 max_speed_sample_us=2h 排除），故未知。
        CHECK(speed.is_unknown());
    }

    // ---- 7) 无进度字段：读速「不适用」，而不是 0 ----
    {
        std::map<std::string, readstats::BookWords> table;
        std::vector<readstats::SessionRow> rows{
            row("comic", 3, T0 + 8 * kHour, 10 * kMin, false, 0.0)};
        CHECK(readstats::reading_speed_cpm(rows, table,
                                           params(T0 + 9 * kHour)).is_not_applicable());
    }

    if (g_fail) {
        std::printf("reading_stats: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("reading_stats: ALL PASS\n");
    return 0;
}
