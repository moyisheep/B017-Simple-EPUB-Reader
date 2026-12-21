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

    // ---- 8) 热力图：30 天连续 + 断档 + 单日多次 ----
    {
        std::vector<readstats::SessionRow> rows;
        for (int day = 0; day < 30; ++day) {
            if (day == 12) continue;            // 断档一天
            const int64_t base = T0 + day * 86400LL * kSec + 9 * kHour;
            rows.push_back(row("a", 1, base, 30 * kMin, false, 0.0));
            if (day == 5)                        // 同一天两次（间隔 > 30 分钟 = 两个会话）
                rows.push_back(row("a", 1, base + 2 * kHour, 20 * kMin, false, 0.0));
        }
        const auto range = readstats::range_days(30, T0 + 29 * 86400LL * kSec + 12 * kHour, 0);
        const auto heat = readstats::heatmap(rows, params(T0 + 29 * 86400LL * kSec), range);
        CHECK(heat.days.size() == 30);          // 连续 30 个日桶（含 0 值）
        CHECK(heat.active_days == 29);          // 断档那天为 0
        CHECK(heat.max_us == 50 * kMin);        // 单日多次 = 30 + 20
        CHECK(heat.total_us == 29 * 30 * kMin + 20 * kMin);
        bool gap_zero = false;
        for (const auto& d : heat.days) if (d.us == 0) gap_zero = true;
        CHECK(gap_zero);
    }

    // ---- 9) 时段分布：跨午夜按占比摊分（旧口径会把整段塞进 23 点） ----
    {
        std::vector<readstats::SessionRow> rows{
            row("a", 1, T0 + 23 * kHour + 30 * kMin, 60 * kMin, false, 0.0)};
        const auto hours = readstats::hour_distribution(
            rows, params(T0 + 25 * kHour), readstats::Range{});
        CHECK(std::llabs(hours.us[23] - 30 * kMin) <= kSec);
        CHECK(std::llabs(hours.us[0] - 30 * kMin) <= kSec);
        CHECK(hours.total_us == 60 * kMin);
    }

    // ---- 10) 单册分布：按时长降序 / 会话数 / 首末 ----
    {
        std::vector<readstats::SessionRow> rows{
            row("b", 1, T0 + 9 * kHour, 30 * kMin, false, 0.0),
            row("a", 1, T0 + 10 * kHour, 40 * kMin, false, 0.0),
            row("a", 2, T0 + 12 * kHour, 10 * kMin, false, 0.0)};   // 间隔 80 分钟 → 新会话
        const auto per = readstats::per_book(rows, params(T0 + 13 * kHour), {});
        CHECK(per.books.size() == 2);
        CHECK(per.total_us == 80 * kMin);
        if (per.books.size() == 2) {
            CHECK(per.books[0].book_key == "a");
            CHECK(per.books[0].us == 50 * kMin);
            CHECK(per.books[0].sessions == 2);
            CHECK(per.books[1].book_key == "b");
            CHECK(per.books[1].sessions == 1);
            CHECK(per.books[0].first_us == T0 + 10 * kHour);
            CHECK(per.books[0].last_us == T0 + 12 * kHour + 10 * kMin);
        }
    }

    // ---- 11) 完成率与弃读 ----
    {
        readstats::BookProgress unknown;
        unknown.spine_count = 0;             // 旧行 / 未统计章数
        CHECK(readstats::completion_of(unknown, T0, 90).state ==
              readstats::CompletionState::Unknown);

        readstats::BookProgress half;
        half.spine_count = 10;
        half.last_spine = 3;
        half.anchor_ratio = -1.0;            // 进度缺失：只用章号
        const auto half_state = readstats::completion_of(half, T0, 90);
        CHECK(half_state.state == readstats::CompletionState::InProgress);
        CHECK(std::fabs(half_state.ratio - 0.3) < 1e-6);

        readstats::BookProgress finished;
        finished.spine_count = 10;
        finished.last_spine = 10;
        CHECK(readstats::completion_of(finished, T0, 90).state ==
              readstats::CompletionState::Finished);

        readstats::BookProgress abandoned = half;
        abandoned.last_open_us = T0 - 200LL * 86400 * kSec;
        CHECK(readstats::completion_of(abandoned, T0, 90).state ==
              readstats::CompletionState::Abandoned);
    }

    // ---- 12) 时间范围边界：7 天含今天、不含第 8 天 ----
    {
        const int64_t now = T0 + 12 * kHour;          // 2026-01-15 12:00 UTC
        const auto range = readstats::range_days(7, now, 0);
        CHECK(range.start_us == T0 - 6 * 86400LL * kSec);   // 01-09 00:00（含）
        CHECK(range.end_us == T0 + 86400LL * kSec);         // 01-16 00:00（不含）

        std::vector<readstats::SessionRow> rows{
            row("a", 1, T0 - 7 * 86400LL * kSec + 12 * kHour, 10 * kMin, false, 0.0),  // 第 8 天
            row("a", 1, T0 - 6 * 86400LL * kSec, 10 * kMin, false, 0.0),               // 边界含
            row("a", 1, T0 + 1 * kHour, 10 * kMin, false, 0.0),                        // 今天
            row("a", 1, T0 + 86400LL * kSec, 10 * kMin, false, 0.0)};                  // 明天之外
        const auto heat = readstats::heatmap(rows, params(now), range);
        CHECK(heat.total_us == 20 * kMin);      // 只有边界内两条
        CHECK(heat.active_days == 2);
    }

    if (g_fail) {
        std::printf("reading_stats: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("reading_stats: ALL PASS\n");
    return 0;
}
