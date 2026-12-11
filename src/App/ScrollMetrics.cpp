// ============================================================================
// ScrollMetrics.cpp —— 连续滚动章节高度索引实现（std-only，零 wx / litehtml）。
// 见 ScrollMetrics.h 与 docs/continuous-scroll-plan-c-2026-12-03.md §2/§4/§5/§7。
// ============================================================================
#include "ScrollMetrics.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace scrollmetrics {

namespace {
const ChapterMetric kEmptyMetric{};
} // namespace

BookMetrics::BookMetrics(float fontSize, float lineHeight, float minLine)
    : fontSize_(std::max(0.0f, fontSize)),
      lineHeight_(std::max(0.0f, lineHeight)),
      minLine_(std::max(0.0f, minLine))
{
}

float BookMetrics::base_px_per_char() const
{
    // 无实测样本时的 px/字 初值（CJK 偏 1.0，此处取 0.55 的保守中值）。
    return fontSize_ * lineHeight_ * 0.55f;
}

float BookMetrics::px_per_char() const
{
    if (measured_chars_ > 0.0) {
        return static_cast<float>(measured_h_ / measured_chars_);
    }
    return base_px_per_char();
}

void BookMetrics::set_chapters(int count, const std::vector<std::uint32_t>& chars)
{
    if (count < 0) count = 0;
    measured_h_ = 0.0;
    measured_chars_ = 0.0;

    ch_.assign(static_cast<std::size_t>(count), ChapterMetric{});
    for (int i = 0; i < count; ++i) {
        ChapterMetric& c = ch_[static_cast<std::size_t>(i)];
        c.spine = i;
        c.chars = (static_cast<std::size_t>(i) < chars.size()) ? chars[static_cast<std::size_t>(i)] : 0u;
        c.height = estimate_for(c.chars);
        c.state = MeasureState::Estimated;
        c.estErr = 1.0f;
    }
    rebuild_prefix();
}

double BookMetrics::total() const
{
    return prefix_.empty() ? 0.0 : prefix_.back();
}

double BookMetrics::prefix(int i) const
{
    if (prefix_.empty()) return 0.0;
    return prefix_[static_cast<std::size_t>(std::clamp(i, 0, count()))];
}

float BookMetrics::height(int i) const
{
    if (i < 0 || i >= count()) return 0.0f;
    return ch_[static_cast<std::size_t>(i)].height;
}

const ChapterMetric& BookMetrics::chapter(int i) const
{
    if (i < 0 || i >= count()) return kEmptyMetric;
    return ch_[static_cast<std::size_t>(i)];
}

ChapterPos BookMetrics::locate(double g) const
{
    if (ch_.empty()) return ChapterPos{};

    const double x = std::isfinite(g) ? std::clamp(g, 0.0, total()) : 0.0;
    // upper_bound 找第一个 > x 的前缀：prefix[i] <= x < prefix[i+1] → 第 i 章。
    // 章界 x == prefix[i] 时 upper_bound 越过 i，减一仍得 i（local 0）。
    const auto it = std::upper_bound(prefix_.begin(), prefix_.end(), x);
    int idx = static_cast<int>(it - prefix_.begin()) - 1;
    idx = std::clamp(idx, 0, count() - 1);

    double local = x - prefix_[static_cast<std::size_t>(idx)];
    if (local < 0.0) local = 0.0;
    return ChapterPos{idx, local};
}

void BookMetrics::set_fallback_height(float h)
{
    fallback_ = (h > 0.0f && std::isfinite(h)) ? h : 0.0f;
}

void BookMetrics::set_chapter_gap(float gap_px, const std::unordered_set<int>& starts)
{
    chapter_gap_px_ = (gap_px > 0.0f && std::isfinite(gap_px)) ? gap_px : 0.0f;
    chapter_starts_ = starts;
    if (chapter_gap_px_ <= 0.0f || chapter_starts_.empty()) {
        chapter_gap_px_ = 0.0f;
        chapter_starts_.clear();
    }
    rebuild_prefix();
}

float BookMetrics::estimate_for(std::uint32_t chars) const
{
    if (chars == 0u && fallback_ > 0.0f) return std::max(minLine_, fallback_);
    return std::max(minLine_, static_cast<float>(chars) * px_per_char());
}

float BookMetrics::estimate(int i) const
{
    if (i < 0 || i >= count()) return 0.0f;
    const ChapterMetric& c = ch_[static_cast<std::size_t>(i)];
    return estimate_for(c.chars);
}

void BookMetrics::set_measured(int i, float h)
{
    if (i < 0 || i >= count()) return;

    ChapterMetric& c = ch_[static_cast<std::size_t>(i)];
    if (!std::isfinite(h) || h < 0.0f) {
        // 坏值：未测章标记失败并保留估算高度；已测章保留上次有效值。
        if (c.state != MeasureState::Measured) {
            c.state = MeasureState::Failed;
            c.estErr = 1.0f;
        }
        return;
    }

    const bool wasMeasured = (c.state == MeasureState::Measured);
    if (c.chars > 0) {
        if (wasMeasured) {
            measured_h_ += static_cast<double>(h) - static_cast<double>(c.height);
        } else {
            measured_h_ += static_cast<double>(h);
            measured_chars_ += static_cast<double>(c.chars);
        }
    }

    c.height = h;
    c.state = MeasureState::Measured;
    c.estErr = 0.0f;
    rebuild_prefix();
}

void BookMetrics::apply_measurement(int i, float h, Anchor& anchor)
{
    if (i < 0 || i >= count()) return;

    set_measured(i, h);
    if (ch_[static_cast<std::size_t>(i)].state != MeasureState::Measured) return;
    if (anchor.spine < 0 || anchor.spine >= count()) return;

    if (i < anchor.spine) {
        // 锚点之前的章改变高度：整体平移，保持锚点内容（章 + 局部偏移）不动。
        anchor.global = prefix(anchor.spine) + anchor.local;
    } else if (i == anchor.spine) {
        // 锚点章自身改变：local 不能越过新章高（变矮时向下钳制）。
        const double hNow = static_cast<double>(ch_[static_cast<std::size_t>(i)].height);
        anchor.local = std::clamp(anchor.local, 0.0, hNow);
        anchor.global = prefix(i) + anchor.local;
    }
    // i > anchor.spine：屏幕上方内容未变，global/local 保持原值。
}

void BookMetrics::invalidate_all()
{
    measured_h_ = 0.0;
    measured_chars_ = 0.0;

    for (ChapterMetric& c : ch_) {
        c.height = estimate_for(c.chars);
        c.state = MeasureState::Estimated;
        c.estErr = 1.0f;
    }
    rebuild_prefix();
}

void BookMetrics::reestimate_all()
{
    for (ChapterMetric& c : ch_) {
        if (c.state != MeasureState::Estimated) continue;
        c.height = estimate_for(c.chars);
        c.estErr = 1.0f;
    }
    rebuild_prefix();
}

void BookMetrics::visible_range(double g, double vh, int& first, int& last) const
{
    first = -1;
    last = -1;
    if (ch_.empty()) return;
    const double v = vh > 0.0 ? vh : 1.0;
    const double gg = std::max(0.0, std::min(g, total()));
    const ChapterPos a = locate(gg);
    if (a.spine < 0) return;
    first = a.spine;
    last = a.spine;
    const ChapterPos b = locate(gg + v);
    if (b.spine > first) {
        // 视口下沿恰好落在章界时不含该章（半开区间）→ 取其前章末尾。
        last = (b.local <= 0.0) ? b.spine - 1 : b.spine;
        if (last < first) last = first;
    }
}

void BookMetrics::rebuild_prefix()
{
    prefix_.resize(ch_.size() + 1);
    prefix_[0] = 0.0;
    for (std::size_t i = 0; i < ch_.size(); ++i) {
        double gap = 0.0;
        if (chapter_gap_px_ > 0.0f &&
            chapter_starts_.count(static_cast<int>(i)))
            gap = static_cast<double>(chapter_gap_px_);
        prefix_[i + 1] = prefix_[i] + static_cast<double>(ch_[i].height) + gap;
    }
}

} // namespace scrollmetrics
