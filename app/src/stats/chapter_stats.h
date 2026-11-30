// ChapterStats.h — F14：章节维度阅读时长聚合（中性数据面，双平台同源）。
//
// 事实源 = Time.db reading_time（spine_id + current_chapter + duration 微秒）。
// 本模块提供：
//   1) aggregate()：纯内存碎片聚合（同 spine+章名合并、按时长降序），可无头测试；
//   2) load_for_book()：只读打开 <dir>/Time.db，按书路径聚合章节时长；
//   3) today_seconds()：只读汇总今日（本地零点起）阅读秒数，供目标达成提示。
// 不接触 wx / 平台宽字符；目录以 UTF-8 窄串传入。库缺失/不可读时返回空/0，不抛异常。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace chapter_stats {

struct ChapterDuration {
    int         spineId = 0;
    std::string title;        // 章节名（current_chapter；空串时宿主可回退 “Chapter N”）
    int64_t     us = 0;       // 合计微秒
    int64_t     sec = 0;      // 合计秒（四舍五入）
    int64_t     fragments = 0;// 碎片条数（会话段近似）
};

struct Fragment {
    int         spineId = 0;
    std::string title;
    int64_t     durationUs = 0;
};

// 纯聚合：相同 (spineId, title) 的碎片合并时长与条数；结果按 us 降序（同长按 spine 升序）。
std::vector<ChapterDuration> aggregate(const std::vector<Fragment>& frags);

// 只读查询 Time.db：按书路径（books.path 活书 或 snap_path 孤儿快照）聚合章节时长。
// dir8 为数据目录 UTF-8 窄串；库缺失/查询失败返回空 vector。
std::vector<ChapterDuration> load_for_book(const std::string& dir8, const std::string& bookPath);

// 只读汇总今日本地零点以来的阅读秒数（duration 微秒求和后四舍五入到秒）。
// dir8 为数据目录；库缺失/失败返回 0。
int64_t today_seconds(const std::string& dir8);

// 只读汇总本周（本地周一零点以来）阅读秒数；库缺失/失败返回 0。
int64_t week_seconds(const std::string& dir8);

} // namespace chapter_stats
