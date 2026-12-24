#pragma once
// ============================================================================
// FlowPlan.height —— 连续滚动「单一坐标空间 + 视口绘制计划」（std-only，零 wx / 零 litehtml）。
//
// 连续模式下滚动位置的唯一真身是全局坐标 G（文档 px）：
//   prefix[i] = Σ height[0..i-1]，total = prefix[n]
//   G ∈ [0, max(0, total - viewport_height)]
// 锚点 (unit, local) 只是 G 的派生视图：G = prefix[unit] + local。
//
// plan() 把 G 变成一份有序的绘制切片表：每章的屏幕 y 与可见带，全部由同一张
// 高度表算出，因此相邻切片严格满足 y[i+1] == y[i] + height[i]——章与章之间
// 结构上不可能出现零高间隙或重叠。宿主只需按切片逐章 draw，不再各写一份几何。
//
// 线程模型：纯算法面，无回调/无锁；UI 线程串行调用，worker 只回投高度数值。
// 单测见 tests/unit/test_flow_plan.cpp（CTest flow_plan）。
// ============================================================================

#include "ScrollMetrics.h"

#include <vector>

namespace flow {

// 锚点：视口顶所在的单元（章/页/行）与单元内偏移。
// local 取值 [0, height(unit)]；local == height(unit) 等价于下一单元 local 0。
struct Anchor {
    int unit = -1;
    double local = 0.0;
};

// 单个可见单元的绘制切片（屏幕坐标系，单位文档 px）。
struct Slice {
    int unit = -1;
    double top = 0.0;          // 单元顶在屏幕上的 y（可负）
    double height = 0.0;       // 单元显示高 H[unit]
    double clip_top = 0.0;     // 视口内可见带的顶（[0, viewport_height]）
    double clip_height = 0.0;  // 可见带高，> 0
};

struct Plan {
    double global = 0.0;         // 钳制后的视口顶全局坐标（宿主应采纳此值）
    double viewport_height = 0.0;
    Anchor anchor;
    std::vector<Slice> slices;   // 按 unit 升序，可见带并集覆盖整个视口
};

// 可滚动的最大全局坐标（书短于视口时为 0）。
double max_global(const scrollmetrics::BookMetrics& metrics, double viewport_height);

// G 的唯一钳制出口：非有限值按 0 处理，结果落在 [0, max_global]。
double clamp_global(const scrollmetrics::BookMetrics& metrics, double global,
                    double viewport_height);

// G → 锚点；空表返回 {-1, 0}。local 落在 [0, height(unit))（章界归下一单元）。
Anchor from_global(const scrollmetrics::BookMetrics& metrics, double global);

// 锚点 → G；unit 越界按表头/表尾钳制，local 钳到 [0, height(unit)]。
double to_global(const scrollmetrics::BookMetrics& metrics, Anchor anchor);

// (unit, local) → G 的钳制出口：所有导航入口（目录/搜索/百分比/滚动条）折成锚点后
// 都从这里取全局坐标，禁止各处自己 prefix+local 再各自钳制。
// 越界 unit 落到表头 / 末章章顶并丢弃 local（跨章边界上 local 无意义）。
double global_at(const scrollmetrics::BookMetrics& metrics, int unit, double local,
                 double viewport_height);

// G → [0,1] 进度：滚动条滑块、状态栏百分比、顶边进度线共用这一份。
// 分母是 max_global（到书末为 1.0），书短于视口时恒 0。
double ratio_of(const scrollmetrics::BookMetrics& metrics, double global, double viewport_height);

// 视口绘制计划。零高单元不产生切片（不占带、也不留缝）。
Plan plan(const scrollmetrics::BookMetrics& metrics, double global, double viewport_height);

// 等价于 plan(to_global(anchor))：锚点章与其后各章走同一份几何。
Plan plan_at(const scrollmetrics::BookMetrics& metrics, Anchor anchor, double viewport_height);

} // namespace flow
