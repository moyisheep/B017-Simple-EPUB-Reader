#include "ChapterFlow.h"

#include <algorithm>

namespace reading {
namespace flow {

void Index::rebuild()
{
    offset.assign(height.size() + 1, 0);
    for (std::size_t i = 0; i < height.size(); ++i)
        offset[i + 1] = offset[i] + static_cast<int64_t>(std::max(0, height[i]));
}

int64_t limit(const Index& ix, int vh)
{
    const int64_t v = vh > 0 ? vh : 1;
    return std::max<int64_t>(0, ix.total() - v);
}

int segment_at(const Index& ix, int64_t y)
{
    if (ix.empty()) return -1;
    const int64_t yy = std::max<int64_t>(0, y);
    // offset 单调递增（height >= 0）→ 二分定位。
    auto it = std::upper_bound(ix.offset.begin(), ix.offset.end(), yy);
    int idx = static_cast<int>(it - ix.offset.begin()) - 1;
    if (idx < 0) idx = 0;
    if (idx >= ix.size()) idx = ix.size() - 1;
    return idx;
}

Span visible(const Index& ix, int64_t y, int vh)
{
    Span s;
    if (ix.empty()) return s;
    const int64_t v = vh > 0 ? vh : 1;
    const int64_t yy = std::max<int64_t>(0, y);
    const int64_t y2 = yy + v;
    int first = segment_at(ix, yy);
    if (first < 0) return s;
    int last = first;
    // 向后扩张到覆盖视口下沿（段数多时线性扩张代价可控：窗口通常 < 10 段）。
    while (last + 1 < ix.size() && ix.offset[static_cast<std::size_t>(last + 1)] < y2)
        ++last;
    s.first = first;
    s.last = last;
    return s;
}

Anchor to_anchor(const Index& ix, int64_t y)
{
    Anchor a;
    if (ix.empty()) return a;
    const int seg = segment_at(ix, y);
    if (seg < 0) return a;
    a.seg = seg;
    a.off = std::max<int64_t>(0, y - ix.offset[static_cast<std::size_t>(seg)]);
    return a;
}

int64_t to_y(const Index& ix, const Anchor& a)
{
    if (ix.empty() || !a.valid() || a.seg >= ix.size()) return 0;
    const int64_t base = ix.offset[static_cast<std::size_t>(a.seg)];
    const int64_t h = static_cast<int64_t>(std::max(0, ix.height[static_cast<std::size_t>(a.seg)]));
    return std::max<int64_t>(0, base + std::min<int64_t>(a.off, h));
}

int64_t scroll_by(const Index& ix, int64_t y, int64_t dy, int vh)
{
    const int64_t hi = limit(ix, vh);
    const int64_t cur = std::max<int64_t>(0, y);
    const int64_t next = cur + dy;
    if (next < 0) return 0;
    if (next > hi) return hi;
    return next;
}

} // namespace flow
} // namespace reading
