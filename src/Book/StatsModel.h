// StatsModel.h — 阅读统计中性数据面（只读 sqlite3 + 标准库，双平台同源）。
//
// 口径约定（与 ReadingRecorder Time.db v2 / Books.db 对齐）：
//   - 时长事实源 = Time.db 碎片（reading_time.duration，微秒）；Books.db 的
//     total_time_s 为每书内存累计缓存，仅作对照/兜底，不参与排行汇总。
//   - 活书碎片：book_id 引用 books.id，元数据（书名/作者/开书次数/字数/最后
//     打开时间）由 Books.db 行补齐；孤儿碎片：书已不在 Books.db，走
//     snap_path/snap_title/snap_authors 快照列；book_id 指向已失效行的碎片按
//     失联孤儿处理（标题回退未知书名）。
//   - 本模块不接触 wx / 平台路径 / 宽字符；目录以 UTF-8 窄串传入。
#pragma once

#include "ReadingStats.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <atomic>
#include <vector>

namespace stats_model {

// 近 N 天（含今天）滚动窗口合计，单位与 perDayUs 一致（微秒）。
// 口径单点：实现与测试都走这里，避免"界面按滚动窗口、导出处按日历月"两套数。
inline double rolling_days_us(const std::map<int64_t, double>& perDayUs, int64_t todayNum, int days)
{
    double sum = 0.0;
    for (int k = 0; k < days; ++k) {
        const auto it = perDayUs.find(todayNum - k);
        if (it != perDayUs.end()) sum += it->second;
    }
    return sum;
}

struct BookStat {
    std::string key;          // 分组稳定键：活书=path；孤儿=snap_path；失联=book:<id>
    std::string path;
    std::string title;
    std::string author;
    bool        orphan = false;      // 碎片在册书已不在 Books.db（含失联 book_id）
    int64_t     fragUs = 0;          // Time.db 碎片合计（微秒）
    int64_t     totalSec = 0;       // 碎片合计折算秒（四舍五入，排行/占比口径）
    int64_t     cachedTotalSec = 0;  // Books.db total_time_s 缓存值（对照用，不参与排行）
    int         openCount = 0;       // Books.db open_count（孤儿/失联为 0）
    int         totalWords = 0;      // Books.db total_words（孤儿/失联为 0）
    int64_t     firstOpenUs = 0;     // Books.db first_open_us（0 = 未知/旧行）
    int64_t     lastOpenUs = 0;      // Books.db last_open_us；孤儿取碎片最大 end_time
    int         sessionCount = 0;    // 会话段数（30 分钟间隔切分，近似值）
    int64_t     avgSessionSec = 0;   // 累计时长 / 会话数
    int64_t     longestSessionUs = 0;// 本书最长会话（微秒）
    int         lastSpine = -1;  // books.last_spine_id（章节进度分子，0 起；-1 = 该列缺失/未知）
    int         spineCount = -1; // books.spine_count（总章数；<=0 = 未知，进度格整块省略）
    double      anchorRatio = -1.0;  // books.anchor_ratio（章内定位比例；<0 = 未知）
};

struct DayBucket {
    int64_t dayNum = 0;   // 本地日序号（epoch day，吸附天中点，见实现）
    int64_t us = 0;
};

struct Model {
    bool    timeOk  = false;   // Time.db 可打开
    bool    booksOk = false;   // Books.db 可打开
    int64_t totalSec = 0;      // 全部碎片合计（秒，含孤儿）
    int64_t todaySec = 0;
    int64_t weekSec  = 0;
    int64_t monthSec = 0;      // 本地日历月（旧口径，待统计页重设计后移除）
    int64_t last30Sec = 0;     // 近 30 个本地日（滚动；2026-12-20 统一口径）
    int64_t dayAvgSec = 0;     // 近 7 日合计 / 近 7 日活跃天数
    int     streak = 0;         // 连续阅读天数（今天未读则从昨天起算）
    int     bookCount = 0;      // Books.db 在册书目数（全表计数，不受 TopN 截断）
    int     activeDays = 0;     // 近 7 日有阅读的天数
    double  day7Sec[7] = {};    // index 0 = 6 天前，6 = 今天
    std::string day7Label[7];
    int64_t day7Num[7] = {};
    std::vector<BookStat> books;        // 按碎片时长 desc，零碎片在册书排在末尾
    std::vector<DayBucket> last30;      // 近 30 天趋势（旧 → 新，含今天，无阅读为 0）
    std::vector<DayBucket> heatDays;    // 热力图：所有有阅读记录的日（旧 → 新）
    std::array<int64_t, 24> hourUs{};  // 时段分布（24h，按碎片开始时刻本地小时归属）
    int64_t longestSessionUs = 0;       // 全局最长单次阅读（微秒）
    std::map<int64_t, double> perDayUs; // 日序号 → 微秒（streak / 热力图推导用）
    int64_t firstUseUs = 0;             // 全库最早一次开书（0 = 无记录）
};

// 读取目录下 Books.db / Time.db（只读）。库缺失/不可读时对应 Ok=false，
// 其余维度按空数据返回，不抛异常。
// days > 0 时只统计「含今天在内的最近 days 个本地日」，行按重叠比例裁剪；
// days = 0（默认）= 全部历史，行为与旧版一致。缓存键含 days。
Model load(const std::string& dir8, int days = 0);

// 窗口起点（本地 days 天前零点，微秒）；days <= 0 返回 0 = 无下界。
int64_t window_start_us(int days);

// 会话行（供 readstats 纯函数聚合；带 progress 与书键）。
// cancel 非空时用 sqlite3_progress_handler 在扫描中途检查，命中即中止——
// 这样快速切范围时是「真的停下」，而不是读完再丢结果。
struct RowPage {
    std::vector<readstats::SessionRow> rows;
    bool timeOk = false;
    bool cancelled = false;
    int64_t windowStartUs = 0;   // 实际生效的窗口起点（0 = 全部）
    // 全库行数（不受窗口影响）：区分「从来没有记录」与「这段时间没有记录」。
    // 统计页空态要按它分支——「近 7 天没有记录」不等于「还没读过书」。
    int64_t totalRows = 0;
};
RowPage load_rows(const std::string& dir8, int days = 0,
                  const std::atomic<bool>* cancel = nullptr);

// 诊断计数器：本进程内统计读库实际执行的 SQL 语句条数。
// 判据用（切 scope A→B→A，第二次 A 必须 0 条）；生产路径只多一次原子加。
int64_t sql_statement_count();
void reset_sql_statement_count();
void note_sql_statement();   // 各 prepare 点自增（stats_model 内部使用）

} // namespace stats_model
