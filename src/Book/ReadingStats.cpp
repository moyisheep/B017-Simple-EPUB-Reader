// ReadingStats.cpp — 纯函数聚合实现（见头文件契约）。
#include "ReadingStats.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <utility>

namespace readstats {
namespace {

constexpr int64_t kUsPerSecond = 1'000'000;
constexpr int64_t kSecondsPerDay = 86'400;
constexpr int64_t kSecondsPerHour = 3'600;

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
    return static_cast<int>(((day_num + 3) % 7 + 7) % 7);
}

// 行与范围求交；完全不重叠返回 false。占比裁剪保证「窗口内的时长」正确。
bool clip_row(const SessionRow& row, const Range& range, int64_t& start, int64_t& end,
              int64_t& duration)
{
    start = row.start_us;
    end = row.end_us > row.start_us ? row.end_us : row.start_us;
    duration = row.duration_us;
    if (duration <= 0) return false;
    if (range.end_us != 0 && start >= range.end_us) return false;
    if (end <= range.start_us) return false;   // 整行落在窗口之前
    const int64_t span_start = start;
    const int64_t span_end = end;
    int64_t lo = span_start;
    int64_t hi = span_end;
    if (lo < range.start_us) lo = range.start_us;
    if (range.end_us != 0 && hi > range.end_us) hi = range.end_us;
    if (hi <= lo) return false;
    if (span_end > span_start) {
        const double scale = static_cast<double>(duration) /
                             static_cast<double>(span_end - span_start);
        duration = static_cast<int64_t>(
            std::llround(static_cast<double>(hi - lo) * scale));
    }
    start = lo;
    end = hi;
    return duration > 0;
}

// 把 [start,end) 的 duration 按小时摊分（本地时间）。
void spread_hours(int64_t start, int64_t end, int64_t duration, int tz_offset_min,
                  std::array<int64_t, 24>& out)
{
    if (duration <= 0) return;
    if (end <= start) {
        const int64_t local = local_seconds(start, tz_offset_min);
        const int hour = static_cast<int>(floor_div(local, kSecondsPerHour) % 24);
        out[static_cast<std::size_t>((hour + 24) % 24)] += duration;
        return;
    }
    const double scale =
        static_cast<double>(duration) / static_cast<double>(end - start);
    int64_t cursor = start;
    for (int guard = 0; guard < 400 && cursor < end; ++guard) {
        const int64_t local = local_seconds(cursor, tz_offset_min);
        const int64_t next_hour_local =
            (floor_div(local, kSecondsPerHour) + 1) * kSecondsPerHour;
        const int64_t next_hour_us =
            (next_hour_local - static_cast<int64_t>(tz_offset_min) * 60) * kUsPerSecond;
        const int64_t seg_end = std::min(end, next_hour_us);
        const int hour = static_cast<int>(floor_div(local, kSecondsPerHour) % 24);
        out[static_cast<std::size_t>((hour + 24) % 24)] +=
            static_cast<int64_t>(std::llround(static_cast<double>(seg_end - cursor) * scale));
        cursor = seg_end > cursor ? seg_end : cursor + kSecondsPerHour;
    }
}

// 把 [start,end) 的 duration 按本地日摊分。
void spread_days(int64_t start, int64_t end, int64_t duration, int tz_offset_min,
                 std::map<int64_t, int64_t>& out)
{
    if (duration <= 0) return;
    if (end <= start) {
        out[day_number(start, tz_offset_min)] += duration;
        return;
    }
    const double scale =
        static_cast<double>(duration) / static_cast<double>(end - start);
    int64_t cursor = start;
    for (int guard = 0; guard < 400 && cursor < end; ++guard) {
        const int64_t day_num = day_number(cursor, tz_offset_min);
        const int64_t local = local_seconds(cursor, tz_offset_min);
        const int64_t next_midnight_local =
            (floor_div(local, kSecondsPerDay) + 1) * kSecondsPerDay;
        const int64_t next_midnight_us =
            (next_midnight_local - static_cast<int64_t>(tz_offset_min) * 60) * kUsPerSecond;
        const int64_t seg_end = std::min(end, next_midnight_us);
        out[day_num] += static_cast<int64_t>(
            std::llround(static_cast<double>(seg_end - cursor) * scale));
        cursor = seg_end > cursor ? seg_end : cursor + kSecondsPerDay;
    }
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

int64_t day_number(int64_t us, int tz_offset_min)
{
    return floor_div(local_seconds(us, tz_offset_min), kSecondsPerDay);
}

Range range_days(int days, int64_t now_us, int tz_offset_min)
{
    Range range;
    if (days <= 0) return range;   // 0 = 全部
    const int64_t today = day_number(now_us, tz_offset_min);
    const int64_t first = today - (days - 1);
    range.start_us = (first * kSecondsPerDay - static_cast<int64_t>(tz_offset_min) * 60) *
                     kUsPerSecond;
    range.end_us = ((today + 1) * kSecondsPerDay -
                    static_cast<int64_t>(tz_offset_min) * 60) * kUsPerSecond;
    return range;
}

int row_tz_offset(const SessionRow& row, const Params& params)
{
    return row.tz_known ? row.tz_offset_min : params.tz_offset_min;
}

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

Summary summarize(const std::vector<SessionRow>& rows, const Params& params,
                  const Range& range)
{
    Summary out;

    std::map<int64_t, int64_t> per_day;
    std::vector<SessionRow> valid;
    valid.reserve(rows.size());

    // 与 heatmap / hour_distribution / trend / per_book 同一把尺：先按 range 裁剪
    // 再汇总。SQL 侧的 6 h 余量因此只会带来「被裁掉」的行，不会把窗口外的时长
    // 计进 KPI（旧实现 KPI 与柱图对不上的根因）。
    for (const SessionRow& row : rows) {
        if (row.duration_us <= 0) { ++out.skipped_rows; continue; }
        int64_t start = 0, end = 0, duration = 0;
        if (!clip_row(row, range, start, end, duration)) { ++out.skipped_rows; continue; }
        SessionRow clipped = row;
        clipped.start_us = start;
        clipped.end_us = end;
        clipped.duration_us = duration;
        valid.push_back(std::move(clipped));
    }

    for (const SessionRow& row : valid) {
        const int tz = row_tz_offset(row, params);
        const int64_t span_start = row.start_us;
        const int64_t span_end = row.end_us > row.start_us ? row.end_us : row.start_us;
        spread_days(span_start, span_end, row.duration_us, tz, per_day);
        spread_hours(span_start, span_end, row.duration_us, tz, out.hour_us);
        out.total_us += row.duration_us;
        const int wd = weekday_of_day(day_number(row.start_us, tz));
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

    const int64_t today_num = day_number(params.now_us, params.tz_offset_min);
    for (const DayBucket& bucket : out.days) {
        if (bucket.day_num == today_num) out.today_us += bucket.us;
        if (bucket.day_num > today_num - 7) {
            out.last7_us += bucket.us;
            ++out.active_days_last7;
        }
        if (bucket.day_num > today_num - 30) out.last30_us += bucket.us;
    }

    if (out.active_days > 0)
        out.day_avg_us = Maybe<int64_t>::known(out.total_us / out.active_days);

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

    std::vector<SessionRow> by_start = valid;
    // 第三键 = 写入序（row_id）：同 (start,end) 不同书的两行，折叠后归谁必须是
    // 确定值，不能取决于 std::sort 的不稳定实现。row_id 唯一 ⇒ 比较器无等价类。
    std::sort(by_start.begin(), by_start.end(),
              [](const SessionRow& a, const SessionRow& b) {
                  if (a.start_us != b.start_us) return a.start_us < b.start_us;
                  if (a.end_us != b.end_us) return a.end_us < b.end_us;
                  if (a.row_id != b.row_id) return a.row_id < b.row_id;
                  return a.book_key < b.book_key;
              });
    for (const SessionRow& row : by_start) {
        const int64_t row_end = row.end_us > row.start_us ? row.end_us : row.start_us;
        if (out.sessions.empty() ||
            row.start_us - out.sessions.back().end_us > params.session_gap_us) {
            Session s;
            s.start_us = row.start_us;
            s.end_us = row_end;
            s.duration_us = row.duration_us;
            s.book_key = row.book_key;
            out.sessions.push_back(std::move(s));
        } else {
            Session& tail = out.sessions.back();
            tail.end_us = std::max(tail.end_us, row_end);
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

Heatmap heatmap(const std::vector<SessionRow>& rows, const Params& params,
                const Range& range)
{
    Heatmap out;
    std::map<int64_t, int64_t> per_day;
    for (const SessionRow& row : rows) {
        int64_t start = 0, end = 0, duration = 0;
        if (!clip_row(row, range, start, end, duration)) continue;
        spread_days(start, end, duration, params.tz_offset_min, per_day);
    }

    const int64_t today = day_number(params.now_us, params.tz_offset_min);
    int64_t first_day = today - 119;   // 默认近 120 天
    int64_t last_day = today;
    if (range.end_us != 0) {
        first_day = day_number(range.start_us, params.tz_offset_min);
        last_day = day_number(range.end_us - 1, params.tz_offset_min);
    } else if (!per_day.empty()) {
        first_day = std::min(first_day, per_day.begin()->first);
    }
    if (last_day < first_day) last_day = first_day;
    if (last_day - first_day > 4000) first_day = last_day - 4000;   // 防炸

    for (int64_t day = first_day; day <= last_day; ++day) {
        const auto it = per_day.find(day);
        const int64_t us = it == per_day.end() ? 0 : it->second;
        out.days.push_back(DayBucket{day, us});
        out.total_us += us;
        out.max_us = std::max(out.max_us, us);
        if (us > 0) ++out.active_days;
    }
    return out;
}

HourDistribution hour_distribution(const std::vector<SessionRow>& rows,
                                   const Params& params, const Range& range)
{
    HourDistribution out;
    for (const SessionRow& row : rows) {
        int64_t start = 0, end = 0, duration = 0;
        if (!clip_row(row, range, start, end, duration)) continue;
        spread_hours(start, end, duration, params.tz_offset_min, out.us);
        out.total_us += duration;
    }
    return out;
}

Trend trend(const std::vector<SessionRow>& rows, const Params& params,
            const Range& range, int64_t bucket_us,
            const std::map<std::string, bool>& paged_books)
{
    Trend out;
    if (bucket_us <= 0) bucket_us = kSecondsPerDay * kUsPerSecond;

    const int64_t tz_us = static_cast<int64_t>(params.tz_offset_min) * 60 * kUsPerSecond;
    std::map<int64_t, int64_t> by_bucket;
    bool all_paged = true;
    bool any_book = false;
    int64_t pages = 0;

    // 页数：同一本书内按开始时间排序，Δspine > 0 记为翻页（只在页族书上成立）。
    std::map<std::string, std::vector<const SessionRow*>> per_book_rows;
    for (const SessionRow& row : rows) {
        int64_t start = 0, end = 0, duration = 0;
        if (!clip_row(row, range, start, end, duration)) continue;
        // 桶按「该行当时的本地日」归位：跨 DST / 跨时区读过的那一段不会被今天的
        // 偏移挪到隔壁桶。轴（空桶补齐）仍用今天的偏移，见下方 range 分支。
        const int64_t row_tz_us =
            static_cast<int64_t>(row_tz_offset(row, params)) * 60 * kUsPerSecond;
        const int64_t bucket = floor_div(start + row_tz_us, bucket_us);
        by_bucket[bucket] += duration;
        out.total_us += duration;
        per_book_rows[row.book_key].push_back(&row);
        any_book = true;
        const auto it = paged_books.find(row.book_key);
        if (it == paged_books.end() || !it->second) all_paged = false;
    }

    for (auto& entry : per_book_rows) {
        std::vector<const SessionRow*>& list = entry.second;
        std::sort(list.begin(), list.end(),
                  [](const SessionRow* a, const SessionRow* b) {
                      return a->start_us < b->start_us;
                  });
        int64_t prev_end = 0;
        int prev_spine = -1;
        for (const SessionRow* row : list) {
            const int64_t row_end = row->end_us > row->start_us ? row->end_us : row->start_us;
            const bool same_session = prev_spine >= 0 &&
                row->start_us - prev_end <= params.session_gap_us;
            if (same_session && row->spine_id > prev_spine)
                pages += row->spine_id - prev_spine;
            prev_spine = row->spine_id;
            prev_end = std::max(prev_end, row_end);
        }
    }

    if (range.end_us != 0) {
        // 范围模式：把空桶也补齐，图表不用自己补洞。
        const int64_t first = floor_div(range.start_us + tz_us, bucket_us);
        const int64_t last = floor_div(range.end_us - 1 + tz_us, bucket_us);
        for (int64_t index = first; index <= last; ++index) {
            const auto it = by_bucket.find(index);
            TimeBucket bucket;
            bucket.start_us = index * bucket_us - tz_us;
            bucket.us = it == by_bucket.end() ? 0 : it->second;
            out.buckets.push_back(bucket);
        }
    } else {
        for (const auto& entry : by_bucket) {
            TimeBucket bucket;
            bucket.start_us = entry.first * bucket_us - tz_us;
            bucket.us = entry.second;
            out.buckets.push_back(bucket);
        }
    }

    if (!any_book || !all_paged) out.pages = Maybe<int64_t>::not_applicable();
    else if (pages <= 0) out.pages = Maybe<int64_t>::unknown();
    else out.pages = Maybe<int64_t>::known(pages);
    return out;
}

PerBook per_book(const std::vector<SessionRow>& rows, const Params& params,
                 const Range& range)
{
    PerBook out;
    struct Acc {
        int64_t us = 0;
        int64_t first = 0;
        int64_t last = 0;
        std::vector<std::pair<int64_t, int64_t>> spans;   // start/end，用于会话切分
    };
    std::map<std::string, Acc> acc;

    for (const SessionRow& row : rows) {
        int64_t start = 0, end = 0, duration = 0;
        if (!clip_row(row, range, start, end, duration)) continue;
        Acc& a = acc[row.book_key];
        a.us += duration;
        if (a.first == 0 || start < a.first) a.first = start;
        a.last = std::max(a.last, end);
        a.spans.push_back({start, end});
        out.total_us += duration;
    }

    for (auto& entry : acc) {
        BookTotals book;
        book.book_key = entry.first;
        book.us = entry.second.us;
        book.first_us = entry.second.first;
        book.last_us = entry.second.last;
        std::sort(entry.second.spans.begin(), entry.second.spans.end());
        int64_t prev_end = 0;
        bool first = true;
        for (const auto& span : entry.second.spans) {
            if (first || span.first - prev_end > params.session_gap_us) ++book.sessions;
            prev_end = std::max(prev_end, span.second);
            first = false;
        }
        out.books.push_back(std::move(book));
    }

    std::sort(out.books.begin(), out.books.end(),
              [](const BookTotals& a, const BookTotals& b) {
                  if (a.us != b.us) return a.us > b.us;
                  return a.book_key < b.book_key;
              });
    return out;
}

Completion completion_of(const BookProgress& book, int64_t now_us,
                         int64_t abandon_days)
{
    Completion out;
    if (book.spine_count <= 0) return out;   // Unknown：旧行 / 未统计章数的格式

    double ratio = static_cast<double>(std::max(0, book.last_spine)) /
                   static_cast<double>(book.spine_count);
    if (book.anchor_ratio >= 0.0)
        ratio += std::clamp(book.anchor_ratio, 0.0, 1.0) /
                 static_cast<double>(book.spine_count);
    ratio = std::clamp(ratio, 0.0, 1.0);
    out.ratio = ratio;
    if (ratio >= 0.98) {
        out.state = CompletionState::Finished;
        return out;
    }
    const int64_t abandon_us =
        static_cast<int64_t>(abandon_days) * 24 * 3600 * kUsPerSecond;
    if (book.last_open_us > 0 && abandon_us > 0 &&
        now_us - book.last_open_us > abandon_us)
        out.state = CompletionState::Abandoned;
    else
        out.state = CompletionState::InProgress;
    return out;
}

Maybe<double> reading_speed_cpm(const std::vector<SessionRow>& rows,
                               const std::map<std::string, BookWords>& words,
                               const Params& params)
{
    struct Sample { int64_t start; double progress; int64_t duration; };
    std::map<std::pair<std::string, int>, std::vector<Sample>> by_chapter;
    bool any_progress = false;

    for (const SessionRow& row : rows) {
        if (!row.progress_known || row.duration_us <= 0) continue;
        any_progress = true;
        by_chapter[{row.book_key, row.spine_id}].push_back(
            Sample{row.start_us, row.progress, row.duration_us});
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
            if (delta <= 0.0) continue;
            if (samples[i].duration <= 0) continue;
            if (samples[i].duration > params.max_speed_sample_us) continue;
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
