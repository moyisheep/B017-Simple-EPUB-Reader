// FlowPlan.cpp —— 连续滚动单一坐标空间与视口绘制计划（纯模型）。
// 见 FlowPlan.height；不变量与随机位姿断言在 tests/unit/test_flow_plan.cpp。
#include "FlowPlan.h"

#include <algorithm>
#include <cmath>

namespace flow {

double max_global(const scrollmetrics::BookMetrics& metrics, double viewport_height)
{
    const double viewport = std::max(0.0, viewport_height);
    return std::max(0.0, metrics.total() - viewport);
}

double clamp_global(const scrollmetrics::BookMetrics& metrics, double global,
                    double viewport_height)
{
    if (!std::isfinite(global)) global = 0.0;
    return std::clamp(global, 0.0, max_global(metrics, viewport_height));
}

Anchor from_global(const scrollmetrics::BookMetrics& metrics, double global)
{
    if (metrics.count() <= 0) return Anchor{};
    const double total = metrics.total();
    const double g = std::isfinite(global) ? std::clamp(global, 0.0, total) : 0.0;
    const scrollmetrics::ChapterPos pos = metrics.locate(g);
    if (pos.spine < 0) return Anchor{};
    Anchor anchor;
    anchor.unit = pos.spine;
    anchor.local = std::max(0.0, g - metrics.prefix(pos.spine));
    return anchor;
}

double to_global(const scrollmetrics::BookMetrics& metrics, Anchor anchor)
{
    if (metrics.count() <= 0) return 0.0;
    const int unit = std::clamp(anchor.unit, 0, metrics.count() - 1);
    const double local = std::isfinite(anchor.local) ? anchor.local : 0.0;
    return metrics.prefix(unit) +
           std::clamp(local, 0.0, static_cast<double>(metrics.height(unit)));
}

double global_at(const scrollmetrics::BookMetrics& metrics, int unit, double local,
                 double viewport_height)
{
    const int count = metrics.count();
    if (count <= 0) return 0.0;
    // 越界 unit 落到表头 / 末章章顶，local 一律丢弃。保留 local 等于承认「一个属于
    // 不存在章节的偏移量可以搬到合法章节上」，那是把错误坐标合法化——跨章跳转会在
    // 章界处莫名多出十几像素（难以归因的「差一点」）。另外「spine 传成 1 基」这类
    // 差一错误落到末章顶比落到书末（max_global）安全得多，用户还能看见内容。
    if (unit < 0) return clamp_global(metrics, 0.0, viewport_height);
    if (unit >= count) return clamp_global(metrics, metrics.prefix(count - 1), viewport_height);
    return clamp_global(metrics, to_global(metrics, Anchor{unit, local}), viewport_height);
}

double ratio_of(const scrollmetrics::BookMetrics& metrics, double global, double viewport_height)
{
    const double maxG = max_global(metrics, viewport_height);
    if (!(maxG > 0.0)) return 0.0;
    return std::clamp(clamp_global(metrics, global, viewport_height) / maxG, 0.0, 1.0);
}

Plan plan(const scrollmetrics::BookMetrics& metrics, double global, double viewport_height)
{
    Plan out;
    out.viewport_height = std::max(1.0, viewport_height);
    out.global = clamp_global(metrics, global, out.viewport_height);
    out.anchor = from_global(metrics, out.global);
    if (out.anchor.unit < 0) return out;

    int first = -1;
    int last = -1;
    metrics.visible_range(out.global, out.viewport_height, first, last);
    if (first < 0 || last < first) return out;

    const int count = metrics.count();
    for (int unit = std::max(0, first); unit <= std::min(count - 1, last); ++unit) {
        // 上下边界都取自相邻前缀（prefix[unit+1] 对 unit=count-1 即 total），
        // 相邻切片的公共边界因此是同一个 double 值：宿主按设备像素截断裁剪时
        // 不会出现 1px 缝/叠。
        const double top = metrics.prefix(unit) - out.global;
        const double bottom = metrics.prefix(unit + 1) - out.global;
        const double height = bottom - top;
        if (!(height > 0.0)) continue;   // 零高单元不占带
        const double clip_top = std::max(0.0, top);
        const double clip_bottom = std::min(out.viewport_height, bottom);
        if (!(clip_bottom > clip_top)) continue;

        Slice slice;
        slice.unit = unit;
        slice.top = top;
        slice.height = height;
        slice.clip_top = clip_top;
        slice.clip_height = clip_bottom - clip_top;
        out.slices.push_back(slice);
    }
    return out;
}

Plan plan_at(const scrollmetrics::BookMetrics& metrics, Anchor anchor, double viewport_height)
{
    return plan(metrics, to_global(metrics, anchor), viewport_height);
}

} // namespace flow
