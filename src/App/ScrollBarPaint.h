// ScrollBarPaint.height —— 竖直滚动条共用几何 / 绘制 / 命中（spec §16）。
//
// 阅读视图（ScrollBar，自有 16 DIP 窄列）与统计页（StatsWindow，同一张自绘 Canvas
// 上覆盖）共用这一套数值与这一段绘制代码：同宽、同圆角、同四档取色，取帧必须逐通道
// 相同。本模块只做几何与绘制，**不创建任何窗口**、不持有状态、不碰事件面。
#pragma once

#include "../Core/Theme.h"
#include "ScrollMarks.h"
#include "Draw.h"

#include <vector>

namespace scrollbar {

// 矩形（DIP 整数坐标）。故意不依赖 wx：几何与命中是纯函数，便于单独核对。
struct Rect {
    int x = 0;
    int y = 0;
    union { int w = 0; int width; };
    union { int h = 0; int height; };

    int right() const { return x + w; }
    int bottom() const { return y + h; }
    bool empty() const { return w <= 0 || h <= 0; }
    bool contains(int px, int py) const
    {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

// 净空（正文墨迹右缘 → 轨道左缘）低于这个值就降级：右缩 2、轨宽 3、保护带 4。
constexpr int kDegradeGutter = 16;

// 尺寸（DIP）：轨 4 / 滑块 4（同宽）/ 圆角 2 / 右缩 4 / 上下留 4 / 滑块最小高 28 /
// 热区向左扩 8（死守 2 DIP 文字保护带）。
struct Metrics {
    int trackW = 6;
    int radius = 3;
    int rightInset = 3;
    int topInset = 6;
    int bottomInset = 6;
    int thumbMinH = 32;
    int hitExpand = 20;   // SIMP-97：热区 ≥24 DIP（视觉轨道宽不变）
    int textGuard = 2;
    bool degraded = false;
};

Metrics metrics_for(int gutterRight);

// 滚动范围，语义同 wxScrollBar::SetScrollbar：pos 滑块位置、thumb 视口、range 内容总长。
struct Range {
    int pos = 0;
    int thumb = 1;
    int range = 0;
};

// 一次布局的结果（全部已含内缩；visible=false 表示不可滚动 ⇒ 整条隐藏）。
struct Geometry {
    Rect track;
    Rect thumb;
    int radius = 2;
    bool visible = false;
};

// area = 可绘制区（DIP，调用方客户坐标）：横向用其右缘定轨道，纵向用上下内缩。
Geometry layout(const Rect& area, const Range& r, const Metrics& m);

// 刻度所在 y（-1 = 无）；绘制、浮层对齐、探针共用同一公式。
int mark_y(const Geometry& g, double norm);

// 拖拽：指针 y → pos。grab = 按下点相对滑块顶的偏移。
int pos_from_y(const Geometry& g, const Range& r, int y, int grab);

// 四档实色（mix(window_bg, text_primary, α)）+ 刻度档。**不用 accent**：彩色主题下
// 会把整条染成强调色，抢阅读注意力。
struct Palette {
    ColorRGBA8 track;
    ColorRGBA8 thumb;
    ColorRGBA8 hover;
    ColorRGBA8 drag;
    ColorRGBA8 tick;
};

Palette palette(const theme::ThemeTokens& t);

struct State {
    bool hover = false;
    bool drag = false;
};

void draw(draw::Canvas& cv, const Geometry& g, const State& s, const Palette& p,
          const std::vector<scrollmarks::Mark>& marks, bool showTicks);

// 命中热区：左扩 min(hitExpand, 净空 − textGuard)、向右吃满 rightInset。
// textRight = 正文墨迹右缘（同一客户坐标，可小于 0）。返回矩形与墨迹相交面积恒为 0。
Rect hit_rect(const Rect& area, const Metrics& m, int textRight);

bool hit_test(const Geometry& g, const Rect& area, const Metrics& m, int textRight, int x,
              int y);

} // namespace scrollbar
