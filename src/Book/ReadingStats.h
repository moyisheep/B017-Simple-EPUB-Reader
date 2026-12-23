// ReadingStats.h — 阅读统计的纯函数聚合（SIMP-18 S3/S5）。
//
// 设计约束（本模块的契约）：
//   - 输入是会话行序列 + 参数，输出是结构体；**不读数据库、不碰 UI、不调时间函数**。
//     「现在」与「时区偏移」都作为参数传入，跨午夜/跨时区/夏令时可无副作用地单测。
//   - 缺失 ≠ 0：任何「数据不够」的指标返回 Maybe（Known / Unknown / NotApplicable），
//     调用方据此显示「暂无数据」而不是 0。
//   - 所有时长单位微秒；本地日归属按 (utc + tz_offset) 的 86400 整除，日切点固定 0 点。
//   - 时间范围一律用 Range（左闭右开，end_us = 0 表示无上界）；行按重叠比例裁剪。
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace readstats {

enum class ValueState {
    Known,          // 有值
    Unknown,        // 数据不够（样本不足 / 缺字段）
    NotApplicable,  // 该指标对此对象无意义（如无字数的漫画算读速）
};

template <typename T>
struct Maybe {
    ValueState state = ValueState::Unknown;
    T value{};

    static Maybe known(T v) {
        Maybe m;
        m.state = ValueState::Known;
        m.value = v;
        return m;
    }
    static Maybe unknown() { return Maybe{}; }
    static Maybe not_applicable() {
        Maybe m;
        m.state = ValueState::NotApplicable;
        return m;
    }
    bool is_known() const { return state == ValueState::Known; }
    bool is_unknown() const { return state == ValueState::Unknown; }
    bool is_not_applicable() const { return state == ValueState::NotApplicable; }
};

// 一条阅读会话（= reading_time 的一行）。
struct SessionRow {
    std::string book_key;        // 稳定书键（活书 path / 孤儿 snap_path）
    int         spine_id = 0;
    std::string chapter;
    int64_t     start_us = 0;
    int64_t     end_us = 0;
    int64_t     duration_us = 0;
    bool        progress_known = false;  // false = 该行没有章内进度
    double      progress = 0.0;          // 0..1 章内进度（progress_known 为 false 时无效）
    // 写入序（reading_time.id）：会话折叠的第三键。同 (start,end) 不同书的行
    // 谁在前的唯一确定性来源——不许由 std::sort 的实现决定。
    int64_t     row_id = 0;
    int         tz_offset_min = 0;   // 该行起点当时的本地偏移（写入期落库）
    bool        tz_known = false;    // false = 旧行缺列，退回 Params 的「当前」偏移
};

struct Params {
    int64_t now_us = 0;                       // 「现在」由调用方给
    int     tz_offset_min = 480;              // 本地时区偏移（分钟，东八区 = 480）
    int64_t session_gap_us = 30LL * 60 * 1000000;  // 会话切分：相邻行间隔超过它算新会话
    int64_t max_speed_sample_us = 2LL * 3600 * 1000000;  // 单样本上限（> 视为挂机离群）
    int     speed_min_chars = 1000;           // 读速最少字数样本
    int64_t speed_min_us = 60 * 1000000;      // 读速最少时长样本
};

// 时间范围：左闭右开；end_us = 0 表示「无上界（全部）」。
struct Range {
    int64_t start_us = 0;
    int64_t end_us = 0;
};

// 行的分桶偏移：写入期落库的偏移优先（跨 DST / 跨时区历史不被今天的偏移重排），
// 旧行（无该列）回退 Params.tz_offset_min。
int row_tz_offset(const SessionRow& row, const Params& params);

// days = 0 → 全部；否则 = 含今天的最近 days 个本地日。
Range range_days(int days, int64_t now_us, int tz_offset_min);

struct Session {
    int64_t     start_us = 0;
    int64_t     end_us = 0;
    int64_t     duration_us = 0;
    std::string book_key;
};

struct DayBucket {
    int64_t day_num = 0;   // 本地日序号（epoch day）
    int64_t us = 0;
};

// 会话时长分桶（分钟）：[0,5) [5,15) [15,30) [30,60) [60,120) [120,∞)
inline constexpr int kSessionBucketCount = 6;

struct Summary {
    int64_t total_us = 0;
    int64_t today_us = 0;
    int64_t last7_us = 0;          // 含今天在内的近 7 个本地日
    int64_t last30_us = 0;         // 含今天在内的近 30 个本地日（与「本周/本月」旧口径统一）
    int     active_days = 0;       // 有阅读的全部天数
    int     active_days_last7 = 0;
    int     current_streak = 0;    // 今天未读则从昨天起算
    int     longest_streak = 0;
    Maybe<int64_t> day_avg_us;     // 总时长 / 活跃天数
    Maybe<int64_t> best_day_us;
    int64_t best_day_num = 0;
    std::vector<DayBucket> days;   // 全部有阅读的日（升序、无零值项）
    std::vector<Session> sessions;  // 升序
    Maybe<int64_t> avg_session_us;
    Maybe<int64_t> median_session_us;
    Maybe<int64_t> longest_session_us;
    std::array<int64_t, kSessionBucketCount> session_buckets{};
    std::array<int64_t, 24> hour_us{};   // 按行跨小时的占比摊分
    std::array<int64_t, 7>  weekday_us{};// 0 = 周一
    int     skipped_rows = 0;            // duration<=0 或整行落在 range 外的行数
};

// 章节字数：total_words 与逐章字节数（XHTML 未压缩字节，含标签）。
struct BookWords {
    int total_words = 0;
    std::vector<uint32_t> chapter_bytes;
};

// ---------------- 维度 1：日历热力图 ----------------
struct Heatmap {
    std::vector<DayBucket> days;   // 范围内**连续**的每一天（含 0 值），升序
    int64_t total_us = 0;
    int     active_days = 0;
    int64_t max_us = 0;            // 单日峰值（色阶归一用）
};

Heatmap heatmap(const std::vector<SessionRow>& rows, const Params& params,
                const Range& range);

// ---------------- 维度 2：时段分布 ----------------
struct HourDistribution {
    std::array<int64_t, 24> us{};
    int64_t total_us = 0;
};

// 跨小时的会话按时长占比摊到各小时（旧实现整段算开始小时，会出现 23 点虚高）。
HourDistribution hour_distribution(const std::vector<SessionRow>& rows,
                                   const Params& params, const Range& range);

// ---------------- 维度 3：趋势 ----------------
struct TimeBucket {
    int64_t start_us = 0;   // 桶起点（本地整点/整日对齐）
    int64_t us = 0;
};

struct Trend {
    std::vector<TimeBucket> buckets;
    int64_t total_us = 0;
    // 页数只在「页族书」有意义（spine == 页号）；文字书返回 NotApplicable，
    // 由调用方改画「阅读时长趋势」，绝不拿章数冒充页数。
    Maybe<int64_t> pages;
};

// bucket_us 为桶宽（少于一周用整小时/整日）；paged 标记每本书是否为页族书。
Trend trend(const std::vector<SessionRow>& rows, const Params& params,
            const Range& range, int64_t bucket_us,
            const std::map<std::string, bool>& paged_books);

// ---------------- 维度 4：单册分布 ----------------
struct BookTotals {
    std::string book_key;
    int64_t     us = 0;
    int         sessions = 0;
    int64_t     first_us = 0;
    int64_t     last_us = 0;
};

struct PerBook {
    std::vector<BookTotals> books;   // 按时长降序
    int64_t total_us = 0;
};

PerBook per_book(const std::vector<SessionRow>& rows, const Params& params,
                 const Range& range);

// ---------------- 维度 5：完成率与弃读 ----------------
enum class CompletionState {
    Finished,     // 进度 ≥ 98%
    InProgress,   // 在读
    Abandoned,    // 超过 abandon_days 未打开且未读完
    Unknown,      // spine_count = 0 / 进度缺失（旧行、PDF 未统计章数）
};

struct BookProgress {
    std::string book_key;
    int         last_spine = 0;
    int         spine_count = 0;
    double      anchor_ratio = -1.0;   // <0 = 未知
    int64_t     last_open_us = 0;
};

struct Completion {
    CompletionState state = CompletionState::Unknown;
    double ratio = -1.0;   // 0..1；<0 = 未知
};

Completion completion_of(const BookProgress& book, int64_t now_us,
                         int64_t abandon_days);

// ---------------- 汇总与读速 ----------------
int64_t day_number(int64_t us, int tz_offset_min);

// range 是「与柱图/趋势同一把尺」：范围外的行按重叠比例裁剪后再计，
// 所以同 scope 下 summary.total_us == trend.total_us（差 0）。
// 默认 Range{} = 无上界无下界（全部），与旧行为一致。
Summary summarize(const std::vector<SessionRow>& rows, const Params& params,
                  const Range& range = Range{});

Maybe<double> reading_speed_cpm(const std::vector<SessionRow>& rows,
                               const std::map<std::string, BookWords>& words,
                               const Params& params);

int session_bucket_of(int64_t duration_us);

} // namespace readstats
