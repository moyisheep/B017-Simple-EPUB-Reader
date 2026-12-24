#pragma once
// ============================================================================
// ScrollMetrics.height —— 方案 C 连续滚动的章节高度索引（std-only，零 wx / 零 litehtml）。
//
// 对应 docs/continuous-scroll-plan-c-2026-12-03.md §2 数据结构 / §4 估算 /
// §5 锚定 / §7 失效：
//   - ChapterMetric 保存每章高度、估算置信度、测量状态、图片代数与字符数；
//   - prefix[i] = Σ height[0..i-1]，total() = prefix[n]，全局坐标 g ∈ [0,total]；
//   - locate(g) 二分得到 (章, 章内偏移)，是连续模式唯一的坐标换算入口；
//   - apply_measurement() 实测回投时只改 prefix/total，并用 Anchor 保持屏幕内容
//     不动：锚点之前的章变化 → 平移 anchor.global；锚点章变矮 → 钳制 local。
//
// 线程模型：无回调、无线程、无锁；由 UI 线程串行驱动，worker 只回投数值。
// 本模块不做排版、不持有文档；纯算法面，CTest 可直编（test_scroll_metrics.cpp）。
// ============================================================================

#include <cstdint>
#include <vector>

namespace scrollmetrics {

// 章节高度测量状态机。Queued/Measuring 由后续 worker 队列使用，本模块只读写
// Estimated / Measured / Failed（排队状态接入时再补 set_state，不在本批范围）。
enum class MeasureState : std::uint8_t {
    Estimated,
    Queued,
    Measuring,
    Measured,
    Failed,
};

// 单章度量。height 为估算或实测值；estErr 为估算置信误差（0 = 实测）。
struct ChapterMetric {
    int spine = 0;
    double height = 0.0;   // 与 prefix()/total() 同为 double：坐标只允许一种数值类型
    float estErr = 1.0f;   // 估算置信误差（非坐标量，保持 float）
    MeasureState state = MeasureState::Estimated;
    std::uint32_t imgEpoch = 0;  // 图片加载代数：变化即需重测
    std::uint32_t chars = 0;     // 预处理后纯文本字符数（估算用，0 = 非文本章）
};

// 视口顶部锚点：spine 章内 local 偏移，global 为其全局坐标派生值。
// 不变式：global == prefix[spine] + local（由 apply_measurement 维护）。
struct Anchor {
    int spine = 0;
    double local = 0.0;
    double global = 0.0;
};

// locate() 结果：index = -1 表示空表；local 为章内偏移 [0, height]。
struct ChapterPos {
    int spine = -1;
    double local = 0.0;
};

class BookMetrics {
public:
    // fontSize / lineHeight 仅用于无实测样本时的 px/字 初值：
    // base = fontSize × lineHeight × 0.55；minLine 为估算下限。
    explicit BookMetrics(float fontSize = 16.0f,
                         float lineHeight = 1.5f,
                         float minLine = 1.0f);

    // 重建整表：count 章，chars[i] 为第 i 章字符数（不足补 0）；
    // 全部章按初值估算，实测样本清零。
    void set_chapters(int count, const std::vector<std::uint32_t>& chars);

    // 非文本单元（页族/FXL 页）的高度兜底：chars==0 的章按此高度估算，
    // 避免「无字符数 → 估算成一行」把未测页压成极矮单元。
    // 下限断言：h 小于 kMinFallbackPx 一律**拒绝**并返回 false（保持原值）。
    // 1~2 px 的兜底一旦进表，整本书会被压成「每单元 1 px」，滚动 40 px 就是 40 页
    // ——那是静默灾难，宁可让表停在「未建」让上层走等待路径。
    bool set_fallback_height(double h);
    double fallback_height() const { return fallback_; }
    // 兜底高度可信下限（px）。低于此值只可能是「画布/doc_h 还没就绪」，不是真实页高。
    static constexpr double kMinFallbackPx = 32.0;

    int count() const { return static_cast<int>(ch_.size()); }

    // 全书总高 = prefix[n]（空表 0）。
    double total() const;

    // 第 i 章顶部全局坐标（= 前 i 章高度和），钳到 [0, count]。
    double prefix(int i) const;

    // 第 i 章高度（越界 0），返回表内快照值而非实时估算。
    // 与 prefix()/total() 统一为 double：同一套坐标 API 不允许 float/double 混用
    //（混用会在 std::max/std::clamp 处产生模板推导歧义，且非整数缩放下丢精度）。
    double height(int i) const;

    // 第 i 章度量只读访问（越界返回空度量）。
    const ChapterMetric& chapter(int i) const;

    // 全局坐标 → (章, 章内偏移)。二分定位；g 钳到 [0, total]，空表返回 {-1,0}。
    // 章界 g == prefix[i] 归入第 i 章 local 0。
    ChapterPos locate(double g) const;

    // 按当前 px/字（已测章 Σh/Σchars）实时计算第 i 章估算高度，不写表。
    // 未测章入表高度仍是 set_chapters/invalidate_all 时的快照，避免查询本身
    // 改动 prefix 引起滚动条抖动；重估时机由调用方显式选择。
    double estimate(int i) const;

    // 回投实测高度：更新章高、状态与 px/字样本，重建 prefix。
    // h 非法（负 / 非有限）时：未测章标 Failed 并保留估算值；已测章保持原值。
    // 同高重复回投是幂等的（Σh/Σchars 不重复计入）。
    void set_measured(int i, double h);

    // 带锚定的实测回投：更新第 i 章后保持锚点内容不动——
    //   i <  anchor.spine：anchor.global = prefix[spine] + local（整体平移）；
    //   i == anchor.spine：local 钳到 [0, height] 后重算 global（章变矮不越界）；
    //   i >  anchor.spine：global/local 均不动。
    // 测量失败（Failed）时不动锚点。
    void apply_measurement(int i, double h, Anchor& anchor);

    // 整表失效（换 MetricsKey / 字体排版变化 / 换书）：清空实测样本，
    // 全部章回 Estimated + 初值估算，prefix 重建。imgEpoch 与 chars 保留。
    void invalidate_all();

    // 视口相交章区间（E 方案 P(Y)）：全局坐标 g、视口高 vh 时与视口 [g, g+vh)
    // 相交的首末章下标。章界恰好命中时不含其后的章（半开区间）。
    // 空表或越界时 first=-1。该查询不改表，只读 prefix/locate。
    void visible_range(double g, double vh, int& first, int& last) const;

    // 学习到新实测样本后，用当前 px/字 重估所有未测章（Measured/Failed 保持），
    // 使未读章的估算随已测样本收敛；prefix/total 重建。
    void reestimate_all();

private:
    double base_px_per_char() const;
    double px_per_char() const;
    double estimate_for(std::uint32_t chars) const;
    void rebuild_prefix();

    std::vector<ChapterMetric> ch_;
    std::vector<double> prefix_;  // size = ch_.size() + 1
    float fontSize_ = 16.0f;
    float lineHeight_ = 1.5f;
    float minLine_ = 1.0f;
    double fallback_ = 0.0;         // 非文本单元兜底高度（0 = 不启用）
    double measured_h_ = 0.0;      // 已测且 chars>0 章的高度和
    double measured_chars_ = 0.0;  // 对应字符数和
};

} // namespace scrollmetrics
