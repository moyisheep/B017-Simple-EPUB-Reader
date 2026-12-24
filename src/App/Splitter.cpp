// Splitter.cpp —— 可拖分栏容器实现。
#include "Splitter.h"

#include <algorithm>

namespace ui_portable {

namespace {
constexpr int kSashW = 5;         // 夹条宽（DIP）
constexpr int kSplitMin = 140;    // 任一窗最小宽（DIP）
}

Splitter::Splitter(widgets::Widget* parent, widgets::Rect geom)
    : widgets::Widget(parent, geom, 0)
{
}

void Splitter::Initialize(widgets::Widget* win1)
{
    if (win2_ && win2_ != win1) win2_ = nullptr;
    win1_ = win1;
    Layout();
}

void Splitter::SplitVertically(widgets::Widget* win1, widgets::Widget* win2, int sash)
{
    win1_ = win1;
    win2_ = win2;
    sash_ = sash;
    Layout();
}

void Splitter::Unsplit(widgets::Widget* win)
{
    if (win2_ == win) win2_ = nullptr;
    else if (win1_ == win) win1_ = win2_, win2_ = nullptr;
    if (win) win->show(false);
    Layout();
}

void Splitter::Layout()
{
    const int w = rect().w, h = rect().h;
    if (win1_ && win2_) {
        const int sw = std::clamp(sash_, kSplitMin, std::max(kSplitMin, w - kSplitMin - kSashW));
        win1_->set_rect(widgets::Rect(0, 0, sw, h));
        win2_->set_rect(widgets::Rect(sw + kSashW, 0, std::max(0, w - sw - kSashW), h));
    } else if (win1_) {
        win1_->set_rect(widgets::Rect(0, 0, w, h));
    }
    invalidate();
}

widgets::Rect Splitter::SashRect() const
{
    if (!(win1_ && win2_)) return widgets::Rect();
    return widgets::Rect(win1_->rect().right(), 0, kSashW, rect().h);
}

void Splitter::on_paint(widgets::Canvas& c)
{
    if (!(win1_ && win2_)) return;
    const widgets::Rect s = SashRect();
    (void)c;
    (void)s;
}

bool Splitter::on_event(const SDL_Event& e)
{
    if (!(win1_ && win2_)) return false;
    const widgets::Rect s = SashRect();
    switch (e.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && e.button.x >= rect().x + s.x - 3 &&
            e.button.x <= rect().x + s.x + kSashW + 3) {
            dragging_ = true;
            capture_mouse();
            return true;
        }
        return false;
    case SDL_EVENT_MOUSE_MOTION:
        if (dragging_) {
            sash_ = std::clamp(static_cast<int>(e.motion.x) - rect().x, kSplitMin,
                               std::max(kSplitMin, rect().w - kSplitMin - kSashW));
            Layout();
            return true;
        }
        return false;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (dragging_ && e.button.button == SDL_BUTTON_LEFT) {
            dragging_ = false;
            release_mouse();
            return true;
        }
        return false;
    default:
        return false;
    }
}

}  // namespace ui_portable
