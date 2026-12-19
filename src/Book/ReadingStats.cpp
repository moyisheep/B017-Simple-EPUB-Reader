// ReadingStats.cpp — 纯函数聚合实现（见头文件契约）。
#include "ReadingStats.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace readstats {
namespace {

constexpr int64_t kUsPerSecond = 1'000'000;
constexpr int64_t kSecondsPerDay = 86'400;

int64_t floor_div(int64_t a, int64_t b)
{
    const int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

int64_t local_seconds(int64_t us, int tz_offset_min)
{
    return us / kUsPerSecond + static_cast<int64_t>(tz_offset_min) * 60;
}

// 星期：0 = 周一。epoch day 0 = 1970-01-01 = 周四。
int weekday_of_day(int64_t day_num)
{
    // 1970-01-01 是周四 → day 0 对应索引 3（0 = 周一）。
    return static_cast<int>(((day_num + 3) % 7 + 7) % 7);
}

// 本地日序号 → 公历年月日（Howard Hinnant 的 civil_from_days）。
void civil_from_days(int64_t z, int64_t& year, unsigned& month, unsigned& day)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    day = doy - (153 * mp + 2) / 5 + 1;
    month = mp < 10 ? mp + 3 : mp - 9;
    year = y + (month <= 2 ? 1 : 0);
}

// 把一行按本地日切分，按区间长度比例摊到各天（跨午夜用）。
void split_days(int64_t start_us, int64_t end_us, int64_t duration_us,
                int tz_offset_min, std::map<int64_t, int64_t>& out)
{
    if (duration_us <= 0) return;
    if (end_us < start_us) std::swap(start_us, end_us);
    if (end_us <= start_us) {
        out[day_number(start_us, tz_offset_min)] += duration_us;
        return;
    }
    const double scale =
        static_cast<double>(duration_us) / static_cast<double>(end_us - start_us);
    int64_t cursor = start_us;
    for (int guard = 0; guard < 400; ++guard) {
        const int64_t day_num = day_number(cursor, tz_offset_min);
        // 下一个本地零点（µs，UTC）
        const int64_t local_now = local_seconds(cursor, tz_offset_min);
        const int64_t next_local_midnight =
            (floor_div(local_now, kSecondsPerDay) + 1) * kSecondsPerDay;
        const int64_t day_end_us = (next_local_midnight -
                                    static_cast<int64_t>(tz_offset_min) * 60) * kUsPerSecond;
        const int64_t seg_end = std::min(end_us, day_end_us);
        out[day_num] += static_cast<int64_t>(
            std::llround(static_cast<double>(seg_end - cursor) * scale));
        if (seg_end >= end_us) return;
        cursor = seg_end;
    }
    out[day_number(cursor, tz_offset_min)] += duration_us;
}

int64_t percentile(std::vector<int64_t> values, double p)
{
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    const double idx = p * static_cast<double>(values.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(idx);
    const std::size_t hi = std::min(lo + 1, values.size() - 1);
    const double frac = idx - static_cast<double>(lo);
    return static_cast<int64_t>(static_cast<double>(values[lo]) * (1.0 - frac) +
                                static_cast<double>(values[hi]) * frac);
}

} // namespace

int session_bucket_of(int64_t duration_us)
{
    const double minutes = static_cast<double>(duration_us) / (60.0 * kUsPerSecond);
    if (minutes < 5.0) return 0;
    if (minutes < 15.0) return 1;
    if (minutes < 30.0) return 2;
    if (minutes < 60.0) return 3;
    if (minutes < 120.0) return 4;
    return 5;
}

int64_t day_number(int64_t us, int tz_offset_min)
{
    return floor_div(local_seconds(us, tz_offset_min), kSecondsPerDay);
}

Summary summarize(const std::vector<SessionRow>& rows, const Params& params)
{
    Summary out;

    std::map<int64_t, int64_t> per_day;
    std::vector<SessionRow> valid;
    valid.reserve(rows.size());

    for (const SessionRow& row : rows) {
        if (row.duration_us <= 0) { ++out.skipped_rows; continue; }
        valid.push_back(row);
    }

    // 日桶：逐行按区间比例跨天摊分。
    for (const SessionRow& row : valid) {
        split_days(row.start_us, row.end_us, row.duration_us, params.tz_offset_min, per_day);
        out.total_us += row.duration_us;

        const int64_t local = local_seconds(row.start_us, params.tz_offset_min);
        const int hour = static_cast<int>(((local % kSecondsPerDay) + kSecondsPerDay) %
                                         kSecondsPerDay / 3600);
        out.hour_us[static_cast<std::size_t>(std::clamp(hour, 0, 23))] += row.duration_us;
        const int wd = weekday_of_day(day_number(row.start_us, params.tz_offset_min));
        out.weekday_us[static_cast<std::size_t>(std::clamp(wd, 0, 6))] += row.duration_us;
    }

    for (const auto& entry : per_day) {
        if (entry.second <= 0) continue;
        out.days.push_back(DayBucket{entry.first, entry.second});
        if (entry.second > (out.best_day_us.is_known() ? out.best_day_us.value : -1)) {
            out.best_day_us = Maybe<int64_t>::known(entry.second);
            out.best_day_num = entry.first;
        }
    }
    out.active_days = static_cast<int>(out.days.size());

    // 今天 / 近 7 日 / 本月
    const int64_t today_num = day_number(params.now_us, params.tz_offset_min);
    int64_t year_now = 0;
    unsigned month_now = 0, day_now = 0;
    civil_from_days(today_num, year_now, month_now, day_now);

    for (const DayBucket& bucket : out.days) {
        if (bucket.day_num == today_num) out.today_us += bucket.us;
        if (bucket.day_num > today_num - 7) {
            out.last7_us += bucket.us;
            ++out.active_days_last7;
        }
        int64_t y = 0;
        unsigned m = 0, d = 0;
        civil_from_days(bucket.day_num, y, m, d);
        if (y == year_now && m == month_now) out.month_us += bucket.us;
    }

    if (out.active_days > 0)
        out.day_avg_us = Maybe<int64_t>::known(out.total_us / out.active_days);

    // 连续天数：当前（今天未读则从昨天起算）+ 历史最长。
    const auto has_day = [&](int64_t day) {
        return per_day.find(day) != per_day.end() && per_day[day] > 0;
    };
    int64_t cursor = has_day(today_num) ? today_num : today_num - 1;
    while (has_day(cursor)) {
        ++out.current_streak;
        --cursor;
    }
    int streak = 0;
    int64_t prev_day = 0;
    bool first = true;
    for (const DayBucket& bucket : out.days) {
        if (!first && bucket.day_num == prev_day + 1) ++streak;
        else streak = 1;
        first = false;
        prev_day = bucket.day_num;
        out.longest_streak = std::max(out.longest_streak, streak);
    }

    // 会话切分（全局时间轴；相邻行间隔超过阈值即新会话）
    std::vector<SessionRow> by_start = valid;
    std::sort(by_start.begin(), by_start.end(),
              [](const SessionRow& a, const SessionRow& b) {
                  if (a.start_us != b.start_us) return a.start_us < b.start_us;
                  return a.end_us < b.end_us;
              });
    for (const SessionRow& row : by_start) {
        if (out.sessions.empty() ||
            row.start_us - out.sessions.back().end_us > params.session_gap_us) {
            Session s;
            s.start_us = row.start_us;
            s.end_us = row.end_us;
            s.duration_us = row.duration_us;
            s.book_key = row.book_key;
            out.sessions.push_back(std::move(s));
        } else {
            Session& tail = out.sessions.back();
            tail.end_us = std::max(tail.end_us, row.end_us);
            tail.duration_us += row.duration_us;
        }
    }

    if (!out.sessions.empty()) {
        std::vector<int64_t> durations;
        durations.reserve(out.sessions.size());
        int64_t total = 0;
        int64_t longest = 0;
        for (const Session& s : out.sessions) {
            durations.push_back(s.duration_us);
            total += s.duration_us;
            longest = std::max(longest, s.duration_us);
            ++out.session_buckets[static_cast<std::size_t>(session_bucket_of(s.duration_us))];
        }
        out.avg_session_us = Maybe<int64_t>::known(total / static_cast<int64_t>(durations.size()));
        out.median_session_us = Maybe<int64_t>::known(percentile(durations, 0.5));
        out.longest_session_us = Maybe<int64_t>::known(longest);
    }

    return out;
}

Maybe<double> reading_speed_cpm(const std::vector<SessionRow>& rows,
                               const std::map<std::string, BookWords>& words,
                               const Params& params)
{
    struct Sample { int64_t start; double progress; int64_t duration; int spine; };
    std::map<std::pair<std::string, int>, std::vector<Sample>> by_chapter;
    bool any_progress = false;

    for (const SessionRow& row : rows) {
        if (!row.progress_known || row.duration_us <= 0) continue;
        any_progress = true;
        by_chapter[{row.book_key, row.spine_id}].push_back(
            Sample{row.start_us, row.progress, row.duration_us, row.spine_id});
    }
    if (!any_progress) return Maybe<double>::not_applicable();

    double chars = 0.0;
    int64_t speed_us = 0;
    bool had_char_data = false;

    for (auto& entry : by_chapter) {
        const std::string& book_key = entry.first.first;
        const auto words_it = words.find(book_key);
        if (words_it == words.end()) continue;
        const BookWords& bw = words_it->second;
        const int spine = entry.first.second;
        if (bw.total_words <= 0 || spine < 0 ||
            static_cast<std::size_t>(spine) >= bw.chapter_bytes.size())
            continue;
        uint64_t sum_bytes = 0;
        for (uint32_t b : bw.chapter_bytes) sum_bytes += b;
        const uint32_t chapter_bytes = bw.chapter_bytes[static_cast<std::size_t>(spine)];
        if (sum_bytes == 0 || chapter_bytes == 0) continue;
        had_char_data = true;
        const double chapter_chars =
            static_cast<double>(bw.total_words) *
            static_cast<double>(chapter_bytes) / static_cast<double>(sum_bytes);

        std::vector<Sample>& samples = entry.second;
        std::sort(samples.begin(), samples.end(),
                  [](const Sample& a, const Sample& b) { return a.start < b.start; });
        for (std::size_t i = 1; i < samples.size(); ++i) {
            const double delta = samples[i].progress - samples[i - 1].progress;
            if (delta <= 0.0) continue;              // 往回翻 / 跳读：不计速
            if (samples[i].duration <= 0) continue;
            if (samples[i].duration > params.max_speed_sample_us) continue;  // 挂机离群
            chars += delta * chapter_chars;
            speed_us += samples[i].duration;
        }
    }

    if (!had_char_data) return Maybe<double>::not_applicable();
    if (chars < static_cast<double>(params.speed_min_chars) ||
        speed_us < params.speed_min_us)
        return Maybe<double>::unknown();

    const double minutes = static_cast<double>(speed_us) / (60.0 * kUsPerSecond);
    if (minutes <= 0.0) return Maybe<double>::unknown();
    return Maybe<double>::known(chars / minutes);
}

} // namespace readstats
