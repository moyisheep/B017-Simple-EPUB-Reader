// ScrollBarPaint.cpp —— 见 ScrollBarPaint.h（spec §16 的共用实现）。
#include "ScrollBarPaint.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace scrollbar {
namespace {

// 四档混合量（spec §16 表）：轨道 0.10 / 常态滑块 0.36 / hover 0.52 / 拖动 0.68。
constexpr float kAlphaTrack = 0.10f;
constexpr float kAlphaThumb = 0.36f;
constexpr float kAlphaHover = 0.52f;
constexpr float kAlphaDrag = 0.68f;
constexpr float kAlphaTick = 0.30f;

// 不透明混色（+0.5 四舍五入，与历来自绘滚动条的取色一致）。ColorRGBA8 的构造序是
// (a,r,g,b)，这里逐字段赋值，避免把 alpha 串进红通道。
ColorRGBA8 mix_rgb(const ColorRGBA8& a, const ColorRGBA8& b, float t)
{
    const auto lerp = [t](std::uint8_t x, std::uint8_t y) -> std::uint8_t {
        return static_cast<std::uint8_t>(x + (y - x) * t + 0.5f);
    };
    ColorRGBA8 c;
    c.a = 255;
    c.r = lerp(a.r, b.r);
    c.g = lerp(a.g, b.g);
    c.b = lerp(a.b, b.b);
    return c;
}

wxRect to_wx(const Rect& r) { return wxRect(r.x, r.y, r.w, r.h); }

} // namespace

Metrics metrics_for(int gutterRight)
{
    Metrics m;
    if (gutterRight >= kDegradeGutter) return m;
    m.trackW = 3;        // 窄窗：3 DIP 轨，1 DIP 省给正文
    m.rightInset = 2;
    m.textGuard = 4;     // 与墨迹的最小距离从 2 抬到 4
    m.degraded = true;
    return m;
}

Geometry layout(const Rect& area, const Range& r, const Metrics& m)
{
    Geometry g;
    g.radius = m.radius;
    const int trackH = area.h - m.topInset - m.bottomInset;
    const int maxPos = r.range - std::max(1, r.thumb);
    // 不可滚动（内容 ≤ 视口）/ 放不下：整条隐藏，不画轨也不画滑块。
    if (area.w <= 0 || trackH <= 0 || r.range <= 0 || maxPos <= 0) return g;
    const int trackX = area.right() - m.rightInset - m.trackW;
    if (trackX < area.x) return g;
    g.track = Rect{trackX, area.y + m.topInset, m.trackW, trackH};
    // 滑块 = 轨道长 × 视口/内容，带 28 DIP 最小高（细到抓不住就没有反馈）。
    const long long scaled = static_cast<long long>(trackH) * std::max(1, r.thumb) / r.range;
    const int thumbH = std::clamp(static_cast<int>(scaled), std::min(trackH, m.thumbMinH), trackH);
    const int travel = trackH - thumbH;
    const int pos = std::clamp(r.pos, 0, maxPos);
    const int thumbY = g.track.y + static_cast<int>(std::lround(
                                        static_cast<double>(travel) * static_cast<double>(pos) /
                                        static_cast<double>(maxPos)));
    g.thumb = Rect{trackX, thumbY, m.trackW, thumbH};
    g.visible = true;
    return g;
}

int mark_y(const Geometry& g, double norm)
{
    if (!g.visible || g.track.h <= 0) return -1;
    const int rel =
        std::clamp(static_cast<int>(std::lround(norm * g.track.h)), 0, g.track.h - 1);
    return g.track.y + rel;
}

int pos_from_y(const Geometry& g, const Range& r, int y, int grab)
{
    const int maxPos = r.range - std::max(1, r.thumb);
    if (!g.visible || maxPos <= 0) return 0;
    const int travel = g.track.h - g.thumb.h;
    if (travel <= 0) return 0;
    const int top = std::clamp(y - grab - g.track.y, 0, travel);
    return std::clamp(static_cast<int>(std::lround(static_cast<double>(maxPos) *
                                                   static_cast<double>(top) /
                                                   static_cast<double>(travel))),
                      0, maxPos);
}

Palette palette(const theme::ThemeTokens& t)
{
    const ColorRGBA8& bg = t.window_bg;
    const ColorRGBA8& ink = t.text_primary;
    Palette p;
    p.track = mix_rgb(bg, ink, kAlphaTrack);
    p.thumb = mix_rgb(bg, ink, kAlphaThumb);
    p.hover = mix_rgb(bg, ink, kAlphaHover);
    p.drag = mix_rgb(bg, ink, kAlphaDrag);
    p.tick = mix_rgb(bg, ink, kAlphaTick);
    return p;
}

void draw(uikit::Canvas& cv, const Geometry& g, const State& s, const Palette& p,
          const std::vector<scrollmarks::Mark>& marks, bool showTicks)
{
    if (!g.visible || g.track.empty()) return;
    cv.Round(to_wx(g.track), g.radius, uikit::Col(p.track));
    // 刻度：与轨道同宽（绝不越出轨道横向范围），只靠深一档表示章边界；画在滑块之下。
    if (showTicks && !marks.empty()) {
        for (const scrollmarks::Mark& m : marks) {
            const int y = mark_y(g, m.norm);
            if (y < 0) continue;
            cv.Line(g.track.x, y, g.track.x + g.track.w - 1, y, uikit::Col(p.tick), 1.0);
        }
    }
    if (g.thumb.empty()) return;
    cv.Round(to_wx(g.thumb), g.radius,
             uikit::Col(s.drag ? p.drag : (s.hover ? p.hover : p.thumb)));
}

Rect hit_rect(const Rect& area, const Metrics& m, int textRight)
{
    const int trackX = area.right() - m.rightInset - m.trackW;
    // 净空 = 轨道左缘 − 正文墨迹右缘。左扩最多 8，且必须给墨迹留 textGuard 的保护带，
    // 所以热区与正文墨迹的相交面积恒为 0（宁可窄，不许压字）。
    const int gap = trackX - textRight;
    const int expand = std::clamp(std::min(m.hitExpand, gap - m.textGuard), 0, m.hitExpand);
    const int left = trackX - expand;
    return Rect{left, area.y, area.right() - left, area.h};
}

bool hit_test(const Geometry& g, const Rect& area, const Metrics& m, int textRight, int x, int y)
{
    if (!g.visible) return false;
    return hit_rect(area, m, textRight).contains(x, y);
}

} // namespace scrollbar
