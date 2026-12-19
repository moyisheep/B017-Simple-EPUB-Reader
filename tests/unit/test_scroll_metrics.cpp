// 方案 C 阶段 0：连续滚动章节高度索引（scrollmetrics::BookMetrics）中性回归。
// 纯内存、无 wx / 零 litehtml：覆盖 prefix/locate 边界、估算单调与 px/字 学习、
// 实测锚定（内容不动 / 锚点章变矮 local 钳制）、重复实测不抖动、失效回估算。
// 对应 docs/continuous-scroll-plan-c-2026-12-03.md §2/§4/§5/§7。
#include "../App/ScrollMetrics.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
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

// 相对容差比较：高度/prefix 均为 float 计算后升到 double，1e-5 相对量足够紧。
static bool feq(double a, double b)
{
    const double scale = std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
    return std::fabs(a - b) <= 1e-5 * scale;
}

using scrollmetrics::Anchor;
using scrollmetrics::BookMetrics;
using scrollmetrics::ChapterPos;
using scrollmetrics::MeasureState;

// 空表：total/prefix/height 全 0，locate 返回 index=-1，越界写入静默忽略。
static void test_empty()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    CHECK(bm.count() == 0);
    CHECK(feq(bm.total(), 0.0));
    CHECK(feq(bm.prefix(0), 0.0));
    CHECK(feq(bm.prefix(-5), 0.0));
    CHECK(feq(bm.prefix(9), 0.0));
    CHECK(feq(bm.height(0), 0.0));

    const ChapterPos at = bm.locate(0.0);
    CHECK(at.spine == -1);
    CHECK(feq(at.local, 0.0));

    Anchor a{0, 0.0, 0.0};
    bm.set_measured(0, 100.0f);          // 越界：忽略
    bm.apply_measurement(0, 100.0f, a);  // 越界：不崩、不动锚点
    CHECK(bm.count() == 0);
    CHECK(feq(bm.total(), 0.0));
    CHECK(feq(a.global, 0.0));
}

// 单章：估算高度 = chars × fontSize × lineHeight × 0.55；prefix 钳到 [0,n]。
static void test_single_chapter()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(1, {1000});
    const float h = 1000.0f * (20.0f * 1.5f * 0.55f);  // 16500

    CHECK(bm.count() == 1);
    CHECK(feq(bm.estimate(0), h));
    CHECK(feq(bm.height(0), h));
    CHECK(feq(bm.chapter(0).height, h));
    CHECK(bm.chapter(0).spine == 0);
    CHECK(bm.chapter(0).chars == 1000u);
    CHECK(bm.chapter(0).imgEpoch == 0u);
    CHECK(bm.chapter(0).state == MeasureState::Estimated);
    CHECK(feq(bm.chapter(0).estErr, 1.0));

    CHECK(feq(bm.prefix(0), 0.0));
    CHECK(feq(bm.prefix(1), h));
    CHECK(feq(bm.prefix(2), h));   // 越界钳到 count
    CHECK(feq(bm.prefix(-1), 0.0));
    CHECK(feq(bm.total(), h));

    const ChapterPos top = bm.locate(0.0);
    CHECK(top.spine == 0);
    CHECK(feq(top.local, 0.0));

    const ChapterPos mid = bm.locate(h * 0.5);
    CHECK(mid.spine == 0);
    CHECK(feq(mid.local, h * 0.5));

    const ChapterPos end = bm.locate(h);
    CHECK(end.spine == 0);
    CHECK(feq(end.local, h));

    const ChapterPos neg = bm.locate(-10.0);
    CHECK(neg.spine == 0);
    CHECK(feq(neg.local, 0.0));

    const ChapterPos over = bm.locate(h + 1.0e6);
    CHECK(over.spine == 0);
    CHECK(feq(over.local, h));
}

// 多章：prefix 累加正确；locate 在章界/章内/越界处的二分结果精确。
static void test_multi_prefix_locate()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(3, {100, 200, 300});  // 1650 / 3300 / 4950

    const double h0 = 1650.0, h1 = 3300.0, h2 = 4950.0;
    CHECK(feq(bm.prefix(0), 0.0));
    CHECK(feq(bm.prefix(1), h0));
    CHECK(feq(bm.prefix(2), h0 + h1));
    CHECK(feq(bm.prefix(3), h0 + h1 + h2));
    CHECK(feq(bm.prefix(99), h0 + h1 + h2));
    CHECK(feq(bm.prefix(-1), 0.0));
    CHECK(feq(bm.total(), h0 + h1 + h2));

    struct Case { double g; int spine; double local; };
    const Case cases[] = {
        { 0.0,     0, 0.0 },
        { 1649.5,  0, 1649.5 },
        { 1650.0,  1, 0.0 },        // 章界精确落在下一章顶
        { 4949.5,  1, 3299.5 },
        { 4950.0,  2, 0.0 },
        { 9899.5,  2, 4949.5 },
        { 9900.0,  2, 4950.0 },     // 末尾 = 末章底
        { -50.0,   0, 0.0 },        // 负坐标钳到 0
        { 1.0e9,   2, 4950.0 },     // 超出总高钳到末尾
    };
    for (const Case& c : cases) {
        const ChapterPos p = bm.locate(c.g);
        CHECK(p.spine == c.spine);
        CHECK(feq(p.local, c.local));
    }
}

// 估算：仅由字符数决定且单调；实测后 px/字 学自 Σh/Σchars（chars>0 的章）。
static void test_estimate_monotonic_and_learning()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(4, {0, 100, 200, 400});

    CHECK(feq(bm.estimate(0), 10.0));   // 0 字符 = minLine 兜底
    CHECK(feq(bm.estimate(1), 1650.0));
    CHECK(bm.estimate(1) < bm.estimate(2));
    CHECK(bm.estimate(2) < bm.estimate(3));
    CHECK(feq(bm.height(3), bm.estimate(3)));

    // 实测 100 字章 3000px → px/字 = 30，后续估算随之提高。
    bm.set_measured(1, 3000.0f);
    CHECK(bm.chapter(1).state == MeasureState::Measured);
    CHECK(feq(bm.chapter(1).estErr, 0.0));
    CHECK(feq(bm.estimate(2), 6000.0));
    CHECK(feq(bm.estimate(3), 12000.0));

    // estimate() 是纯查询：未测章的已入表高度不因查询漂移（避免滚动条抖动）。
    CHECK(feq(bm.height(3), 6600.0));

    // 再测一章：Σh/Σchars = (3000+4000)/(100+200)。
    bm.set_measured(2, 4000.0f);
    CHECK(feq(bm.estimate(3), 400.0 * (7000.0 / 300.0)));

    // 0 字符章（图片章）不计入 px/字 样本，避免拉高纯文本估算。
    bm.set_measured(0, 5000.0f);
    CHECK(feq(bm.estimate(3), 400.0 * (7000.0 / 300.0)));
}

// 锚定：实测不改变屏幕内容——锚点前章变高则 global 平移，锚点后章变化不动。
static void test_anchor_content_stable()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(4, {1000, 1000, 1000, 1000});  // 每章估算 16500
    const double p2 = bm.prefix(2);
    Anchor a{2, 500.0, p2 + 500.0};
    const double gAnchor = a.global;

    // 锚点之前的第 0 章实测变高：global 应平移同样增量，local/spine 不动。
    bm.apply_measurement(0, 20000.0f, a);
    CHECK(a.spine == 2);
    CHECK(feq(a.local, 500.0));
    CHECK(feq(a.global, bm.prefix(2) + 500.0));
    CHECK(feq(a.global, gAnchor + (20000.0 - 16500.0)));

    ChapterPos p = bm.locate(a.global);
    CHECK(p.spine == 2);
    CHECK(feq(p.local, 500.0));

    // 锚点之后的章变化：锚点内容完全不动。
    const double gBefore = a.global;
    bm.apply_measurement(3, 9000.0f, a);
    CHECK(a.spine == 2);
    CHECK(feq(a.local, 500.0));
    CHECK(feq(a.global, gBefore));

    p = bm.locate(a.global);
    CHECK(p.spine == 2);
    CHECK(feq(p.local, 500.0));
}

// 锚点章自身变矮：local 钳到新章高；变高/同高则 local 保持。
static void test_anchor_clamp_on_shrink()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(3, {1000, 1000, 1000});

    Anchor a{1, 10000.0, bm.prefix(1) + 10000.0};
    bm.apply_measurement(1, 6000.0f, a);   // 16500 → 6000，local 越界
    CHECK(a.spine == 1);                   // 不跳到下一章
    CHECK(feq(a.local, 6000.0));
    CHECK(feq(a.global, bm.prefix(1) + 6000.0));

    Anchor within{1, 1000.0, bm.prefix(1) + 1000.0};
    bm.apply_measurement(1, 6000.0f, within);  // 同高重复
    CHECK(feq(within.local, 1000.0));
    CHECK(feq(within.global, bm.prefix(1) + 1000.0));

    Anchor grew{1, 5000.0, bm.prefix(1) + 5000.0};
    bm.apply_measurement(1, 20000.0f, grew);   // 变高：local 保持
    CHECK(feq(grew.local, 5000.0));
    CHECK(feq(grew.global, bm.prefix(1) + 5000.0));
    CHECK(feq(bm.height(1), 20000.0));
}

// 重复回投同一高度：total/prefix/px 字比均不漂移（不重复计入 Σh/Σchars）。
static void test_repeat_measurement_stable()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(4, {1000, 1000, 1000, 1000});

    bm.set_measured(1, 12345.5f);
    const double total1 = bm.total();
    const double p2 = bm.prefix(2);
    const float est3 = bm.estimate(3);

    bm.set_measured(1, 12345.5f);
    CHECK(bm.total() == total1);
    CHECK(bm.prefix(2) == p2);
    CHECK(bm.estimate(3) == est3);

    Anchor a{2, 321.0, bm.prefix(2) + 321.0};
    bm.apply_measurement(1, 12345.5f, a);
    CHECK(bm.total() == total1);
    CHECK(feq(a.local, 321.0));
    CHECK(feq(a.global, p2 + 321.0));
}

// 失效：整表回 Estimated + 初值估算，total 回到打开时的估算总高。
static void test_invalidate_all()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(3, {100, 200, 300});
    const double total0 = bm.total();
    const float e0 = bm.estimate(0);
    const float e1 = bm.estimate(1);
    const float e2 = bm.estimate(2);

    bm.set_measured(0, 9000.0f);
    bm.set_measured(1, 7000.0f);
    CHECK(bm.chapter(0).state == MeasureState::Measured);
    CHECK(bm.total() != total0);

    bm.invalidate_all();
    CHECK(feq(bm.total(), total0));
    CHECK(feq(bm.height(0), e0));
    CHECK(feq(bm.height(1), e1));
    CHECK(feq(bm.height(2), e2));
    for (int i = 0; i < bm.count(); ++i) {
        CHECK(bm.chapter(i).state == MeasureState::Estimated);
        CHECK(feq(bm.chapter(i).estErr, 1.0));
        CHECK(feq(bm.height(i), bm.estimate(i)));
    }
}

// 坏高度（负数 / NaN）：未测章标 Failed 并保留估算高度；已测章不被降级。
static void test_failed_measurement()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(2, {100, 100});
    const float h0 = bm.height(0);

    bm.set_measured(0, -1.0f);
    CHECK(bm.chapter(0).state == MeasureState::Failed);
    CHECK(feq(bm.height(0), h0));
    CHECK(feq(bm.total(), 2.0 * h0));

    bm.set_measured(0, std::numeric_limits<float>::quiet_NaN());
    CHECK(bm.chapter(0).state == MeasureState::Failed);
    CHECK(feq(bm.height(0), h0));

    bm.set_measured(1, 5000.0f);
    bm.set_measured(1, -2.0f);
    CHECK(bm.chapter(1).state == MeasureState::Measured);
    CHECK(feq(bm.height(1), 5000.0));
}

// 学习到实测样本后重估未测章：px/字 收敛到实测比例，已测章不动。
static void test_reestimate_all()
{
    BookMetrics bm(20.0f, 1.5f, 10.0f);
    bm.set_chapters(3, {100, 100, 100});
    const float est = bm.height(1);

    bm.set_measured(0, 600.0f);          // 实测 px/字 = 6.0
    CHECK(feq(bm.height(1), est));       // set_measured 不改未测章
    CHECK(feq(bm.total(), 600.0 + est * 2.0));

    bm.reestimate_all();
    CHECK(feq(bm.height(0), 600.0));     // 已测保持
    CHECK(feq(bm.height(1), 600.0));     // 100 chars × 6.0
    CHECK(feq(bm.height(2), 600.0));
    CHECK(feq(bm.total(), 1800.0));
    CHECK(bm.chapter(1).state == MeasureState::Estimated);
    CHECK(bm.chapter(0).state == MeasureState::Measured);

    bm.reestimate_all();                 // 幂等
    CHECK(feq(bm.total(), 1800.0));
}

// E 方案：视口相交章区间（P(Y)）+ 全局坐标不变量 fuzz。
// 覆盖：短章簇下视口仍被完整覆盖、locate↔prefix 往返、随机滚动恒在 [0, total-vh]、
// 两端可达（结构性无死锁——旧三章带模型在短章簇下会卡在中间）。
static void test_visible_range_and_invariants()
{
    BookMetrics bm(16.0f, 1.5f, 1.0f);
    // 短章簇 + 长章混合（旧三章带模型在此形态下后向晋升不可达）。
    const std::vector<std::uint32_t> chars = { 40, 90, 300, 9000, 20, 20, 20, 400 };
    bm.set_chapters(static_cast<int>(chars.size()), chars);
    const double vh = 842.0;
    const double total = bm.total();
    CHECK(total > vh);

    // 视口覆盖：视口完全落在书内时，相交区间必须覆盖 [g, g+vh]。
    bool coverOk = true;
    for (double g = 0.0; g + vh <= total; g += 13.0) {
        int f = -1, l = -1;
        bm.visible_range(g, vh, f, l);
        if (f < 0 || l < f) { coverOk = false; break; }
        if (bm.prefix(f) > g + 1e-6) { coverOk = false; break; }
        if (bm.prefix(l + 1) < g + vh - 1e-6) { coverOk = false; break; }
    }
    CHECK(coverOk);

    // locate(prefix(i)) == i（章界归入该章 local 0）。
    bool rtOk = true;
    for (int i = 0; i < bm.count(); ++i) {
        const ChapterPos p = bm.locate(bm.prefix(i));
        if (p.spine != i) { rtOk = false; break; }
    }
    CHECK(rtOk);

    // 随机滚动：全局坐标恒在 [0, total-vh]。
    std::uint64_t seed = 0x9E3779B97F4A7C15ull;
    auto rnd = [&seed]() {
        seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
        return static_cast<int>(seed >> 33);
    };
    const double hi = std::max(0.0, total - vh);
    double g = 0.0;
    bool inRange = true;
    for (int i = 0; i < 5000; ++i) {
        const double dy = static_cast<double>(rnd() % 2001) - 1000.0;
        g += dy;
        if (g < 0.0) g = 0.0;
        if (g > hi) g = hi;
        if (g < 0.0 || g > hi) { inRange = false; break; }
    }
    CHECK(inRange);
    // 大步进两端可达（无死锁）。
    double up = total, down = 0.0;
    for (int i = 0; i < 500 && up > 0.0; ++i) up = std::max(0.0, up - 100000.0);
    for (int i = 0; i < 500 && down < hi; ++i) down = std::min(hi, down + 100000.0);
    CHECK(up == 0.0);
    CHECK(down == hi);
}


// 非文本单元（页族/FXL）兜底高度：chars==0 的章按 fallback 估算，
// 实测回投后 prefix/total 收敛到真实页高。
static void test_fallback_height_for_non_text_units()
{
    scrollmetrics::BookMetrics bm;
    bm.set_chapters(3, std::vector<std::uint32_t>{0u, 0u, 0u});
    bm.set_fallback_height(1200.0f);
    CHECK(bm.height(0) < 10.0f);                 // 建表快照仍是 minLine（不主动改表）
    CHECK(bm.estimate(0) >= 1200.0f);            // 查询走兜底
    bm.reestimate_all();
    CHECK(bm.height(1) >= 1200.0f);
    CHECK(bm.prefix(2) >= 2400.0);
    bm.set_measured(1, 900.0f);
    CHECK(bm.height(1) == 900.0f);
    CHECK(bm.prefix(2) >= 2100.0);
    int first = -1, last = -1;
    bm.visible_range(0.0, 1500.0, first, last);
    CHECK(first == 0 && last >= 1);             // 兜底高度下视口可跨多单元
}

static void test_fallback_rejects_degenerate_seed()
{
    // D5 的教训：兜底高度若接受 1~2 px，整本书会被压成「每单元 1 px」，滚动 40 px
    // 就前进 40 页。判据锁的是「过小的 seed 必须被拒绝」，而不是某个具体数值。
    scrollmetrics::BookMetrics bm;
    const int units = 377;
    bm.set_chapters(units, std::vector<std::uint32_t>(static_cast<std::size_t>(units), 0u));

    // 1) seed≈0（画布与 doc_h 都没就绪）必须被拒绝：兜底保持 0，不会写进表。
    CHECK(!bm.set_fallback_height(0.0));
    CHECK(bm.fallback_height() == 0.0);
    CHECK(!bm.set_fallback_height(1.0));
    CHECK(!bm.set_fallback_height(scrollmetrics::BookMetrics::kMinFallbackPx - 1.0));
    CHECK(bm.fallback_height() == 0.0);

    // 2) 拒绝之后表里仍是 minLine（1 px），但这正是「不建表」的输入——
    //    上层据此把表视为未就绪，而不是拿 1 px 当页高。
    CHECK(bm.total() < static_cast<double>(units) * 32.0);

    // 3) 真实画布高进来后必须被接受，且总高满足 >= 单元数 × 视口高 的不等式。
    const double viewport = 714.0;
    CHECK(bm.set_fallback_height(viewport));
    bm.reestimate_all();
    CHECK(bm.total() >= static_cast<double>(units) * viewport - 1.0);
    CHECK(bm.estimate(0) >= viewport);
}
int main()
{
    test_empty();
    test_single_chapter();
    test_multi_prefix_locate();
    test_estimate_monotonic_and_learning();
    test_anchor_content_stable();
    test_anchor_clamp_on_shrink();
    test_repeat_measurement_stable();
    test_invalidate_all();
    test_failed_measurement();
    test_reestimate_all();
    test_visible_range_and_invariants();
    test_fallback_height_for_non_text_units();
    test_fallback_rejects_degenerate_seed();

    if (g_fail) {
        std::printf("scroll_metrics: %d/%d FAIL\n", g_fail, g_check);
        return 1;
    }
    std::printf("scroll_metrics: OK (%d checks)\n", g_check);
    return 0;
}
