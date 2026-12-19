// ReadingStats.h — 阅读统计的纯函数聚合（SIMP-18 S3）。
//
// 设计约束（本模块的契约）：
//   - 输入是会话行序列 + 参数，输出是结构体；**不读数据库、不碰 UI、不调时间函数**。
//     「现在」与「时区偏移」都作为参数传入，跨午夜/跨时区/夏令时可无副作用地单测。
//   - 缺失 ≠ 0：任何「数据不够」的指标返回 Maybe（Known / Unknown / NotApplicable），
//     调用方据此显示「暂无数据」而不是 0。
//   - 所有时长单位微秒；本地日归属按 (utc + tz_offset) 的 86400 整除，日切点固定 0 点。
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
};

struct Params {
    int64_t now_us = 0;                       // 「现在」由调用方给
    int     tz_offset_min = 480;              // 本地时区偏移（分钟，东八区 = 480）
    int64_t session_gap_us = 30LL * 60 * 1000000;  // 会话切分：相邻行间隔超过它算新会话
    int64_t max_speed_sample_us = 2LL * 3600 * 1000000;  // 单样本上限（> 视为挂机离群）
    int     speed_min_chars = 1000;           // 读速最少字数样本
    int64_t speed_min_us = 60 * 1000000;      // 读速最少时长样本
};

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
    int64_t month_us = 0;          // 当前本地日历月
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
    std::array<int64_t, 24> hour_us{};   // 按行开始时刻的本地小时归属
    std::array<int64_t, 7>  weekday_us{};// 0 = 周一
    int     skipped_rows = 0;            // duration<=0 等被丢弃的行
};

// 章节字数：total_words 与逐章字节数（XHTML 未压缩字节，含标签）。
// 字数按 total_words / Σbytes 的比例摊到章上；缺数据 → 读速判 NotApplicable。
struct BookWords {
    int total_words = 0;
    std::vector<uint32_t> chapter_bytes;
};

// 本地日序号（供跨模块对齐；纯整数运算）。
int64_t day_number(int64_t us, int tz_offset_min);

// 汇总：日桶 / 连续天数 / 会话 / 时段 / 星期。
Summary summarize(const std::vector<SessionRow>& rows, const Params& params);

// 阅读速度（字/分钟）：同一本书同一章内相邻两行的进度差 × 章字数 ÷ 后一行时长。
// 进度回退（往回翻 / 跳读）与超长样本（> max_speed_sample_us）直接跳过。
Maybe<double> reading_speed_cpm(const std::vector<SessionRow>& rows,
                               const std::map<std::string, BookWords>& words,
                               const Params& params);

// 会话分桶索引（分钟 → [0..5]），供 UI 直接取用，避免各处重复阈值。
int session_bucket_of(int64_t duration_us);

} // namespace readstats
