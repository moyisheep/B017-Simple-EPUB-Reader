// 连续滚动单一坐标空间（flow::plan / from_global / to_global）中性回归。
// 纯内存、无 wx / 零 litehtml：覆盖空表、单章、零高单元、短章簇、钳制、
// 锚点往返、plan_at 与 plan 同源，以及随机书表 5000 个位姿下的结构不变量：
//   - 切片按 unit 升序且不重复；
//   - 相邻切片严格衔接 y[i+1] == y[i] + height[i]（章间无零高间隙/重叠）；
//   - 可见带并集精确覆盖视口（无空白带）；
//   - 锚点切片 y == -local；to_global(from_global(g)) == g。
// 对应 docs/continuous-scroll-continuity-2026-12-19.md §2 / §3 S1。
#include "FlowPlan.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

static int g_check = 0;
static int g_fail = 0;

static void check(bool ok, const char* expr, int line)
{
    ++g_check;
    if (!ok) {
        std::printf("FAIL %s:%d: %s\n", __FILE__, line, expr);
        ++g_fail;
    }
}
#define CHECK(cond) check((cond), #cond, __LINE__)

// 相对容差：高度/prefix 由 float 升到 double 求和，1e-6 足够紧。
static bool feq(double a, double b)
{
    const double scale = std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
    return std::fabs(a - b) <= 1e-6 * scale;
}

using scrollmetrics::BookMetrics;
using flow::Anchor;
using flow::Plan;
using flow::Slice;

// 显式高度建表（全部记为实测，避免估算干扰几何断言）。
static BookMetrics make_book(const std::vector<float>& heights)
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(static_cast<int>(heights.size()), std::vector<std::uint32_t>(heights.size(), 0u));
    for (std::size_t i = 0; i < heights.size(); ++i)
        bm.set_measured(static_cast<int>(i), heights[i]);
    return bm;
}

// 结构不变量：排序、衔接、覆盖、锚点切片位置。
static void check_plan_invariants(const BookMetrics& bm, const Plan& p)
{
    const int count = bm.count();
    if (count <= 0 || p.viewport_height <= 0.0) return;
    int previous_unit = -1;
    double previous_top = 0.0;
    double previous_height = 0.0;
    double previous_clip_bottom = 0.0;
    bool has_previous = false;
    for (const Slice& s : p.slices) {
        CHECK(s.unit >= 0 && s.unit < count);
        CHECK(s.unit > previous_unit);
        CHECK(s.height > 0.0);
        CHECK(s.clip_height > 0.0);
        CHECK(s.clip_top >= -1e-9 && s.clip_top + s.clip_height <= p.viewport_height + 1e-9);
        CHECK(feq(s.top, bm.prefix(s.unit) - p.global));
        CHECK(feq(s.clip_top, std::max(0.0, s.top)));
        CHECK(feq(s.clip_top + s.clip_height,
                  std::min(p.viewport_height, s.top + s.height)));
        if (has_previous) {
            // 章间严格衔接：上一片底 == 下一片顶（零高单元不参与，也不留缝）。
            CHECK(feq(s.top, previous_top + previous_height));
            // 可见带公共边界由同一前缀值导出：宿主按设备像素截断裁剪时相邻章
            // 恰好拼合（残差只可能是 double 累加的 1 ulp，远小于 1 设备像素）。
            if (s.clip_top > 0.0 && previous_clip_bottom < p.viewport_height)
                CHECK(std::fabs(s.clip_top - previous_clip_bottom) <= 1e-9);
        }
        previous_unit = s.unit;
        previous_top = s.top;
        previous_height = s.height;
        previous_clip_bottom = s.clip_top + s.clip_height;
        has_previous = true;
    }

    const double total = bm.total();
    if (p.viewport_height <= total) {
        double covered = 0.0;
        for (const Slice& s : p.slices) covered += s.clip_height;
        CHECK(feq(covered, p.viewport_height));
        if (!p.slices.empty()) {
            CHECK(feq(p.slices.front().clip_top, 0.0));
            const Slice& tail = p.slices.back();
            CHECK(feq(tail.clip_top + tail.clip_height, p.viewport_height));
        }
    } else {
        CHECK(feq(p.global, 0.0));
        double covered = 0.0;
        for (const Slice& s : p.slices) covered += s.clip_height;
        CHECK(feq(covered, total));
    }

    // 锚点章若可见且非零高，其切片必须与锚点同源（y == -local）。
    if (!p.slices.empty() && p.anchor.unit >= 0 &&
        bm.height(p.anchor.unit) > 0.0f && p.slices.front().unit == p.anchor.unit)
        CHECK(feq(p.slices.front().top, -p.anchor.local));
}

// 空表：一切返回中性值，不崩。
static void test_empty()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    CHECK(feq(flow::max_global(bm, 800.0), 0.0));
    CHECK(feq(flow::clamp_global(bm, 123.0, 800.0), 0.0));
    CHECK(flow::from_global(bm, 10.0).unit == -1);
    CHECK(feq(flow::to_global(bm, Anchor{0, 5.0}), 0.0));
    const Plan p = flow::plan(bm, 10.0, 800.0);
    CHECK(p.anchor.unit == -1);
    CHECK(p.slices.empty());
}

// 单章：滚动位置即章内偏移，切片顶 = -local。
static void test_single_unit()
{
    const BookMetrics bm = make_book({1000.0f});
    CHECK(feq(flow::max_global(bm, 400.0), 600.0));
    CHECK(feq(flow::clamp_global(bm, -5.0, 400.0), 0.0));
    CHECK(feq(flow::clamp_global(bm, 5000.0, 400.0), 600.0));

    const Plan p0 = flow::plan(bm, 0.0, 400.0);
    CHECK(p0.slices.size() == 1);
    CHECK(feq(p0.slices[0].top, 0.0));
    CHECK(feq(p0.slices[0].clip_height, 400.0));

    const Plan p1 = flow::plan(bm, 250.0, 400.0);
    CHECK(p1.slices.size() == 1);
    CHECK(feq(p1.slices[0].top, -250.0));
    CHECK(feq(p1.slices[0].clip_top, 0.0));
    CHECK(feq(p1.slices[0].clip_height, 400.0));
    CHECK(feq(p1.anchor.local, 250.0));
    check_plan_invariants(bm, p1);
}

// 三章相邻：切片严格衔接，视口底落在最后一片时不含下一章。
static void test_adjacency()
{
    const BookMetrics bm = make_book({100.0f, 200.0f, 300.0f});
    const Plan p = flow::plan(bm, 50.0, 250.0);
    CHECK(p.slices.size() == 2);
    CHECK(p.slices[0].unit == 0 && feq(p.slices[0].top, -50.0));
    CHECK(p.slices[0].clip_top == 0.0 && feq(p.slices[0].clip_height, 50.0));
    CHECK(p.slices[1].unit == 1 && feq(p.slices[1].top, 50.0));
    CHECK(feq(p.slices[1].clip_height, 200.0));
    check_plan_invariants(bm, p);

    // 视口下沿正好落在章界：下一章不产生切片（半开区间）。
    const Plan edge = flow::plan(bm, 0.0, 100.0);
    CHECK(edge.slices.size() == 1 && edge.slices[0].unit == 0);
    CHECK(feq(edge.slices[0].clip_height, 100.0));
    check_plan_invariants(bm, edge);
}

// 零高单元（空章/空白页）：不占带、不留缝，后续章直接衔接。
static void test_zero_height_units()
{
    const BookMetrics bm = make_book({40.0f, 0.0f, 30.0f, 0.0f, 60.0f});
    const Plan p = flow::plan(bm, 0.0, 100.0);
    CHECK(p.slices.size() == 3);
    CHECK(p.slices[0].unit == 0 && feq(p.slices[0].top, 0.0));
    CHECK(p.slices[1].unit == 2 && feq(p.slices[1].top, 40.0));
    CHECK(p.slices[2].unit == 4 && feq(p.slices[2].top, 70.0));
    CHECK(feq(p.slices[2].clip_height, 30.0));
    check_plan_invariants(bm, p);

    // 全部零高：没有可画内容，但坐标层不越界、不崩。
    const BookMetrics empty_book = make_book({0.0f, 0.0f});
    const Plan pe = flow::plan(empty_book, 0.0, 100.0);
    CHECK(pe.slices.empty());
    CHECK(feq(pe.global, 0.0));
}

// 短章簇：视口同屏覆盖 5+ 章，全部按阅读顺序衔接。
static void test_short_cluster()
{
    const BookMetrics bm = make_book({18.0f, 12.0f, 25.0f, 9.0f, 31.0f, 14.0f});
    const Plan p = flow::plan(bm, 0.0, 100.0);
    CHECK(p.slices.size() >= 5);
    double expected_top = 0.0;
    for (std::size_t i = 0; i < p.slices.size(); ++i) {
        CHECK(feq(p.slices[i].top, expected_top));
        expected_top += p.slices[i].height;
    }
    check_plan_invariants(bm, p);
}

// 钳制与锚点往返：章界归下一单元 local 0；章底等价下一章顶。
static void test_clamp_and_anchor_roundtrip()
{
    const BookMetrics bm = make_book({120.0f, 80.0f, 200.0f});
    CHECK(feq(flow::clamp_global(bm, -1.0, 100.0), 0.0));
    CHECK(feq(flow::clamp_global(bm, 1e9, 100.0), 300.0));
    CHECK(feq(flow::clamp_global(bm, std::nan(""), 100.0), 0.0));

    const Anchor at_boundary = flow::from_global(bm, 120.0);
    CHECK(at_boundary.unit == 1 && feq(at_boundary.local, 0.0));

    const Anchor a{1, 80.0};   // 章底 == 下一章顶
    CHECK(feq(flow::to_global(bm, a), 200.0));
    const Anchor next = flow::from_global(bm, flow::to_global(bm, a));
    CHECK(next.unit == 2 && feq(next.local, 0.0));

    const Anchor clamped_local = flow::from_global(bm, flow::to_global(bm, Anchor{0, 999.0}));
    CHECK(clamped_local.unit == 1 && feq(clamped_local.local, 0.0));
}

// 两个读数出口：global_at 必须等价 to_global+clamp_global；ratio_of 必须与滑块的
// 分母同源（max_global），且首/末各为 0/1、单调不减。
static void test_nav_readouts()
{
    const BookMetrics bm = make_book({120.0f, 80.0f, 200.0f});
    const double vh = 100.0;
    CHECK(feq(flow::max_global(bm, vh), 300.0));

    // global_at == clamp_global(to_global(anchor))
    for (int unit = 0; unit <= 2; ++unit) {
        for (double local : {0.0, 40.0, 999.0}) {
            const Anchor a{unit, local};
            CHECK(feq(flow::global_at(bm, unit, local, vh),
                      flow::clamp_global(bm, flow::to_global(bm, a), vh)));
        }
    }
    // 越界 unit 按表头/表尾钳制，非有限 local 不产生 NaN
    CHECK(feq(flow::global_at(bm, -5, 10.0, vh), 0.0));
    // 越界 unit 落到表尾末章章顶（prefix(count-1) = 200），local 丢弃：
    // 跨章边界上 local 无意义，「spine 传成 1 基」这类差一错误也落在这里。
    CHECK(feq(flow::global_at(bm, 99, 0.0, vh), 200.0));
    CHECK(feq(flow::global_at(bm, 99, 500.0, vh), 200.0));
    CHECK(feq(flow::global_at(bm, 3, 500.0, vh), 200.0));
    CHECK(feq(flow::global_at(bm, 1, std::nan(""), vh), 120.0));

    // ratio_of：端点、单调、越界钳制
    CHECK(feq(flow::ratio_of(bm, 0.0, vh), 0.0));
    CHECK(feq(flow::ratio_of(bm, 300.0, vh), 1.0));
    CHECK(feq(flow::ratio_of(bm, 150.0, vh), 0.5));
    CHECK(feq(flow::ratio_of(bm, -1e9, vh), 0.0));
    CHECK(feq(flow::ratio_of(bm, 1e9, vh), 1.0));
    double prev = -1.0;
    for (double g = 0.0; g <= 300.0; g += 7.0) {
        const double r = flow::ratio_of(bm, g, vh);
        CHECK(r >= prev - 1e-12);
        prev = r;
    }
    // 书短于视口：max_global == 0 时恒 0（不得除零）
    const BookMetrics tiny = make_book({50.0f});
    CHECK(feq(flow::max_global(tiny, 100.0), 0.0));
    CHECK(feq(flow::ratio_of(tiny, 10.0, 100.0), 0.0));

    // 往返：任意 G 的进度读数反解回 G 必须回到原值（滚动条拖拽的闭环）。
    for (double g = 0.0; g <= 300.0; g += 13.0) {
        const double r = flow::ratio_of(bm, g, vh);
        CHECK(feq(r * flow::max_global(bm, vh), g));
    }
}

// plan_at 与 plan(to_global(anchor)) 必须逐字段一致（锚点章与其后各章同一份几何）。
static void test_plan_at_matches_plan()
{
    const BookMetrics bm = make_book({100.0f, 220.0f, 70.0f, 330.0f});
    const Anchor anchor{1, 55.0};
    const Plan a = flow::plan_at(bm, anchor, 180.0);
    const Plan b = flow::plan(bm, flow::to_global(bm, anchor), 180.0);
    CHECK(a.slices.size() == b.slices.size());
    CHECK(feq(a.global, b.global));
    CHECK(a.anchor.unit == b.anchor.unit && feq(a.anchor.local, b.anchor.local));
    for (std::size_t i = 0; i < std::min(a.slices.size(), b.slices.size()); ++i) {
        CHECK(a.slices[i].unit == b.slices[i].unit);
        CHECK(feq(a.slices[i].top, b.slices[i].top));
        CHECK(feq(a.slices[i].clip_height, b.slices[i].clip_height));
    }
}

// 随机书表 × 随机位姿：结构不变量（含短章簇、零高章、单章远高于视口）。
static void test_random_plans()
{
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    auto next = [&state]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };
    auto next_in = [&next](std::uint64_t bound) { return next() % bound; };

    for (int round = 0; round < 40; ++round) {
        const int count = 1 + static_cast<int>(next_in(12));
        std::vector<float> heights;
        heights.reserve(static_cast<std::size_t>(count));
        const bool zero_heavy = (next_in(3) == 0);
        for (int i = 0; i < count; ++i) {
            const std::uint64_t pick = next_in(10);
            if (zero_heavy && pick < 3) { heights.push_back(0.0f); continue; }
            if (pick == 4) { heights.push_back(static_cast<float>(1 + next_in(5))); continue; }
            heights.push_back(static_cast<float>(next_in(1600)));
        }
        const BookMetrics bm = make_book(heights);
        const double vh = 40.0 + static_cast<double>(next_in(1200));
        const double max_g = flow::max_global(bm, vh);
        for (int step = 0; step < 120; ++step) {
            const double g = (next_in(3) == 0)
                ? static_cast<double>(next_in(static_cast<std::uint64_t>(max_g) + 2))
                : max_g * (static_cast<double>(next_in(1000)) / 1000.0);
            const Plan p = flow::plan(bm, g, vh);
            CHECK(feq(p.global, flow::clamp_global(bm, g, vh)));
            check_plan_invariants(bm, p);
            // 全局 ↔ 锚点往返：坐标层不丢精度。
            CHECK(feq(flow::to_global(bm, flow::from_global(bm, p.global)), p.global));
        }
    }
}

// 5000 步滚动：g 严格按输入推进（章界不吞输入），锚点与切片始终自洽。
static void test_scroll_walk()
{
    const BookMetrics bm = make_book({90.0f, 0.0f, 45.0f, 310.0f, 0.0f, 160.0f, 1200.0f, 70.0f});
    const double vh = 140.0;
    const double max_g = flow::max_global(bm, vh);
    double g = 0.0;
    std::uint64_t state = 0x2545F4914F6CDD1Dull;
    int crossed = 0;
    int previous_unit = flow::from_global(bm, g).unit;
    for (int step = 0; step < 5000; ++step) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        const double dy = (state % 2 == 0) ? 4.0 : -3.0;
        const double want = flow::clamp_global(bm, g + dy, vh);
        g = want;
        const Plan p = flow::plan(bm, g, vh);
        CHECK(feq(p.global, want));
        check_plan_invariants(bm, p);
        const Anchor a = flow::from_global(bm, g);
        CHECK(feq(flow::to_global(bm, a), g));
        CHECK(feq(a.local, g - bm.prefix(a.unit)));
        if (a.unit != previous_unit) ++crossed;
        previous_unit = a.unit;
    }
    CHECK(g >= 0.0 && g <= max_g + 1e-9);
    CHECK(crossed > 0);   // 确实跨过章界
}

// 大单元数（3000 章量级，TXT 按真章节切分的规模）：前缀和精度、定位/往返、
// 滚动遍历在长书下仍满足同一组结构不变量。
static void test_large_book_3000_units()
{
    std::uint64_t state = 0x68E31DA4B5839C1Full;
    auto next = [&state]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };
    std::vector<float> heights;
    heights.reserve(3000);
    for (int i = 0; i < 3000; ++i) {
        const std::uint64_t pick = next() % 100;
        if (pick < 3) { heights.push_back(0.0f); continue; }          // 空章
        if (pick < 8) { heights.push_back(static_cast<float>(1 + next() % 80)); continue; }  // 短章
        heights.push_back(static_cast<float>(1 + next() % 20000));    // 常规长章
    }
    const BookMetrics bm = make_book(heights);
    CHECK(bm.count() == 3000);
    const double total = bm.total();
    CHECK(total > 1.0e6);
    const double vh = 800.0;
    const double max_g = flow::max_global(bm, vh);

    // 2000 个随机位姿：计划结构 + 覆盖 + 往返。
    for (int step = 0; step < 2000; ++step) {
        const double g = max_g * (static_cast<double>(next() % 100000) / 100000.0);
        const Plan p = flow::plan(bm, g, vh);
        CHECK(feq(p.global, flow::clamp_global(bm, g, vh)));
        check_plan_invariants(bm, p);
        CHECK(feq(flow::to_global(bm, flow::from_global(bm, p.global)), p.global));
    }

    // 3000 个锚点（含章界/章底）：往返必须逐位稳定，缺省不因单元数放大。
    for (int unit = 0; unit < 3000; ++unit) {
        const double height = static_cast<double>(bm.height(unit));
        const Anchor anchor{unit, height * 0.5};
        const double g = flow::to_global(bm, anchor);
        const Anchor back = flow::from_global(bm, g);
        if (height > 0.0) {
            CHECK(back.unit == unit);
            CHECK(feq(back.local, anchor.local));
        }
        CHECK(feq(flow::to_global(bm, back), g));
    }

    // 首尾与远跳落点：钳制后仍在合法区间，且计划自洽。
    CHECK(feq(flow::clamp_global(bm, -1.0e9, vh), 0.0));
    CHECK(feq(flow::clamp_global(bm, 1.0e12, vh), max_g));
    const Plan tail = flow::plan(bm, max_g, vh);
    check_plan_invariants(bm, tail);
    CHECK(!tail.slices.empty());
    CHECK(feq(tail.slices.back().clip_top + tail.slices.back().clip_height, vh));

    // 全书遍历（3000 单元、每步 4px 的抽样式滚动）：g 精确跟随输入。
    double g = 0.0;
    int crossed = 0;
    int previous_unit = flow::from_global(bm, g).unit;
    for (int step = 0; step < 5000; ++step) {
        g = flow::clamp_global(bm, g + 4.0, vh);
        const Anchor a = flow::from_global(bm, g);
        CHECK(feq(flow::to_global(bm, a), g));
        if (a.unit != previous_unit) ++crossed;
        previous_unit = a.unit;
    }
    CHECK(crossed > 0);
}

int main()
{
    test_empty();
    test_single_unit();
    test_adjacency();
    test_zero_height_units();
    test_short_cluster();
    test_clamp_and_anchor_roundtrip();
    test_nav_readouts();
    test_plan_at_matches_plan();
    test_random_plans();
    test_scroll_walk();
    test_large_book_3000_units();

    if (g_fail) {
        std::printf("flow_plan: %d/%d FAIL\n", g_fail, g_check);
        return 1;
    }
    std::printf("flow_plan: OK (%d checks)\n", g_check);
    return 0;
}
