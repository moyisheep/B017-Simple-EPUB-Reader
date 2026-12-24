// Window.cpp —— SDL3 原生 UI 层窗口/控件树/事件分发/绘制管线。
//
// 顶层窗口就是一个 SDL_Window*（SDL_CreateWindow / SDL_GetWindowSurface /
// SDL_UpdateWindowSurfaceRects）。绘制走 widgets::Canvas（软件光栅），每帧把 RGBA 画布
// 转进窗口表面并只更新脏区。事件直接来自 SDL_PollEvent，经命中测试落到控件后交给
// Widget::on_event(const SDL_Event&)。
#include "Detail.h"
#include "Widgets.h"
#include "SoftCanvas.h"

#include "../Platform/Platform.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace widgets {

struct Widget::Impl {
    // 顶层状态（parent_ == nullptr）
    SDL_Window* window = nullptr;
    SDL_Surface* surface = nullptr;
    double scale = 1.0;
    // 脏区列表（按物理像素）
    struct Dirty { int x, y, w, h; };
    std::vector<Dirty> dirty;
    bool dirty_all = true;
    bool shown = false;
    uint32_t window_flags = 0;
    // 每帧复用的软件画布（RGBA）
    std::unique_ptr<Canvas> canvas;
    int surf_w = 0, surf_h = 0;
};

static Widget::Impl* impl_of(Widget* w) { return static_cast<Widget::Impl*>(w->impl_); }

// 处理 SDL 窗口事件回写 set_rect 时置位，避免反向再调 SDL_SetWindowSize 形成回环。
static bool s_from_sdl = false;

static void refresh_window_surface(Widget* t)
{
    if (!t) return;
    auto* im = impl_of(t);
    if (!im->window) return;
    SDL_Surface* s = SDL_GetWindowSurface(im->window);
    if (s) im->surface = s;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(im->window, &ww, &wh);
    const double want = plat::ui_scale();
    double sc = im->scale;
    if (want > 0.0) sc = want;
    else if (im->surface && ww > 0) sc = static_cast<double>(im->surface->w) / ww;
    const bool scaleChanged = std::abs(sc - im->scale) > 1e-4;
    if (sc > 0.1) im->scale = sc;
    if (im->surface && (im->surface->w != im->surf_w || im->surface->h != im->surf_h ||
                        scaleChanged || !im->canvas)) {
        im->surf_w = im->surface->w;
        im->surf_h = im->surface->h;
        im->canvas.reset();
        im->dirty.clear();
        im->dirty_all = true;
    }
}

namespace detail {

Runtime& runtime()
{
    static Runtime r;
    return r;
}

Rect abs_rect(Widget* w)
{
    Rect r = w->rect();
    // 顶层 rect 的 x/y 是窗口屏幕位置而非客户区原点（paint_top 也不平移顶层），
    // 因此窗口内绝对原点只累加各子控件相对父节点的位移。
    for (Widget* p = w->parent(); p && p->parent(); p = p->parent()) {
        r.x += p->rect().x;
        r.y += p->rect().y;
    }
    return r;
}

Widget* detail::hit_test(Widget* root, int x, int y)
{
    if (!root->visible()) return nullptr;
    for (auto it = root->children().rbegin(); it != root->children().rend(); ++it) {
        Widget* c = *it;
        if (!c->visible()) continue;
        Rect ar = abs_rect(c);
        if (ar.contains(x, y)) {
            if (Widget* deeper = detail::hit_test(c, x, y)) return deeper;
            return c;
        }
    }
    return nullptr;
}

Widget* detail::top_of(Widget* w)
{
    while (w && w->parent()) w = w->parent();
    return w;
}

static SDL_Event to_client_coords(Widget* w, const SDL_Event& e)
{
    SDL_Event out = e;
    float ox = 0.0f, oy = 0.0f;
    if (w && w->parent()) {
        const Rect ar = abs_rect(w);
        ox = static_cast<float>(ar.x);
        oy = static_cast<float>(ar.y);
    }
    if (e.type == SDL_EVENT_MOUSE_MOTION) {
        out.motion.x -= ox;
        out.motion.y -= oy;
    } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
        out.button.x -= ox;
        out.button.y -= oy;
    } else if (e.type == SDL_EVENT_MOUSE_WHEEL) {
        out.wheel.mouse_x -= ox;
        out.wheel.mouse_y -= oy;
    }
    return out;
}

bool detail::deliver_event(Widget* target, const SDL_Event& e)
{
    for (Widget* w = target; w; w = w->parent()) {
        // 冒泡到父控件时也要换算成父控件客户区坐标。
        const SDL_Event local = to_client_coords(w, e);
        if (w->on_event(local)) return true;
    }
    return false;
}

SDL_Window* window_of(Widget* w) { return w ? impl_of(w)->window : nullptr; }
SDL_Surface* surface_of(Widget* w) { return w ? impl_of(w)->surface : nullptr; }
double scale_of(Widget* w) { return w ? impl_of(w)->scale : 0.0; }
void set_scale_of(Widget* w, double s) { if (w) impl_of(w)->scale = s; }
void drop_canvas(Widget* w) { if (w) impl_of(w)->canvas.reset(); }
void mark_dirty_all(Widget* w)
{
    if (!w) return;
    impl_of(w)->dirty.clear();
    impl_of(w)->dirty_all = true;
}

double primary_scale()
{
    for (Widget* t : runtime().tops) {
        auto* im = impl_of(t);
        if (im && im->window && im->scale > 0.0) return im->scale;
    }
    return 0.0;
}

void rescale_tops(double scale)
{
    const double eff = scale > 0.0 ? scale : 1.0;
    for (Widget* t : runtime().tops) {
        auto* im = impl_of(t);
        im->scale = eff;
        if (im->window && plat::ui_scale() > 0.0 && !(impl_of(t)->window_flags & kPopup)) {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(im->window, &ww, &wh);
            double pd = 1.0;
            if (im->surface && ww > 0) pd = static_cast<double>(im->surface->w) / ww;
            else { const float p = SDL_GetWindowPixelDensity(im->window); if (p > 0.1f) pd = p; }
            const int nw = std::max(320, static_cast<int>(std::lround(t->rect().w * eff / pd)));
            const int nh = std::max(240, static_cast<int>(std::lround(t->rect().h * eff / pd)));
            if (nw != ww || nh != wh) SDL_SetWindowSize(im->window, nw, nh);
        }
        refresh_window_surface(t);
        im->scale = eff;
        im->canvas.reset();
        im->dirty.clear();
        im->dirty_all = true;
        t->invalidate();
    }
}

bool grab_surface_rgba(SDL_Window* window, std::vector<unsigned char>& rgba, int* pw, int* ph)
{
    if (!window) return false;
    SDL_Surface* ws = SDL_GetWindowSurface(window);
    if (!ws || ws->w <= 0 || ws->h <= 0) return false;
    const size_t n = static_cast<size_t>(ws->w) * static_cast<size_t>(ws->h);
    rgba.resize(n * 4);
    if (!SDL_LockSurface(ws)) return false;
    const bool ok = SDL_ConvertPixels(ws->w, ws->h, ws->format, ws->pixels, ws->pitch,
                                      SDL_PIXELFORMAT_RGBA32, rgba.data(), ws->w * 4);
    SDL_UnlockSurface(ws);
    if (!ok) return false;
    if (pw) *pw = ws->w;
    if (ph) *ph = ws->h;
    return true;
}

}  // namespace detail

Widget::Widget(Widget* parent, Rect geom, uint32_t flags)
    : parent_(parent), rect_(geom), flags_(flags), impl_(new Impl())
{
    auto* im = impl_of(this);
    im->window_flags = flags;
    if (parent) parent->add_child(this);
    else detail::runtime().tops.push_back(this);
}

Widget::~Widget()
{
    // 顶层/弹窗销毁时同步清掉全局焦点与鼠标捕获，避免下次按键/移动分发到悬垂指针。
    if (detail::runtime().focus == this) detail::runtime().focus = nullptr;
    if (detail::runtime().capture == this) detail::runtime().capture = nullptr;
    auto* im = impl_of(this);
    if (im->window) {
        SDL_DestroyWindow(im->window);
        im->window = nullptr;
    }
    if (parent_) parent_->remove_child(this);
    else {
        auto& v = detail::runtime().tops;
        v.erase(std::remove(v.begin(), v.end(), this), v.end());
    }
    for (Widget* c : children_) c->parent_ = nullptr;
    delete im;
    impl_ = nullptr;
}

void Widget::add_child(Widget* c)
{
    if (c && std::find(children_.begin(), children_.end(), c) == children_.end())
        children_.push_back(c);
}

void Widget::remove_child(Widget* c)
{
    children_.erase(std::remove(children_.begin(), children_.end(), c), children_.end());
}

void Widget::reparent(Widget* new_parent)
{
    if (!new_parent || new_parent == parent_) return;
    if (parent_) parent_->remove_child(this);
    parent_ = new_parent;
    new_parent->add_child(this);
    invalidate();
}

void Widget::raise()
{
    if (!parent_) return;
    auto& v = parent_->children_;
    auto it = std::find(v.begin(), v.end(), this);
    if (it != v.end() && it + 1 != v.end()) {
        v.erase(it);
        v.push_back(this);
    }
    invalidate();
}

Widget* Widget::top_level()
{
    Widget* w = this;
    while (w->parent()) w = w->parent();
    return w;
}

SDL_Window* Widget::sdl_window()
{
    return top_level()->impl_ ? impl_of(top_level())->window : nullptr;
}

const SDL_Window* Widget::sdl_window() const
{
    return const_cast<Widget*>(this)->sdl_window();
}

void Widget::set_rect(Rect r)
{
    const bool sized = r.w != rect_.w || r.h != rect_.h;
    rect_ = r;
    if (!parent_ && !s_from_sdl) {
        if (SDL_Window* win = impl_of(this)->window) {
            int cx = 0, cy = 0;
            SDL_GetWindowPosition(win, &cx, &cy);
            if (cx != r.x || cy != r.y) SDL_SetWindowPosition(win, r.x, r.y);
            int cw = 0, ch = 0;
            SDL_GetWindowSize(win, &cw, &ch);
            if (cw != r.w || ch != r.h) SDL_SetWindowSize(win, r.w, r.h);
        }
    }
    invalidate();
    if (sized) on_size_changed();
}

bool Widget::show(bool visible)
{
    // 顶层控件 visible_ 默认 true：show(true) 时窗口还没建，必须继续走下去建窗，
    // 否则主窗永远不会 CreateWindow（实测：进程活着但没有窗口，采帧全空）。
    if (visible_ == visible && (!visible || parent_ || impl_of(this)->window)) return true;
    visible_ = visible;
    if (!parent_) {
        auto* im = impl_of(this);
        if (!im->window) {
            // 惰性创建 SDL 窗口（必须在 show 时主线程上）
            SDL_WindowFlags wf = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
            if (flags_ & kBorderNone) wf |= SDL_WINDOW_BORDERLESS;
            if (flags_ & kPopup) wf |= SDL_WINDOW_UTILITY | SDL_WINDOW_TOOLTIP;
            im->window = SDL_CreateWindow("SimpleReader", rect_.w > 0 ? rect_.w : 960,
                                          rect_.h > 0 ? rect_.h : 640, wf);
            if (im->window && (rect_.x != 0 || rect_.y != 0))
                SDL_SetWindowPosition(im->window, rect_.x, rect_.y);
            if (im->window) {
                im->surface = SDL_GetWindowSurface(im->window);
                im->surf_w = im->surface ? im->surface->w : 0;
                im->surf_h = im->surface ? im->surface->h : 0;
                refresh_window_surface(this);
            }
        }
        if (im->window) {
            if (visible) SDL_ShowWindow(im->window);
            else SDL_HideWindow(im->window);
        }
    }
    invalidate();
    return true;
}

void Widget::set_focus()
{
    Widget* prev = detail::runtime().focus;
    detail::runtime().focus = this;
    if (prev && prev != this) prev->on_focus(false);
    if (prev != this) on_focus(true);
}

bool Widget::has_focus() const { return detail::runtime().focus == this; }
Widget* Widget::focus_widget() { return detail::runtime().focus; }

void Widget::capture_mouse() { detail::runtime().capture = this; }
void Widget::release_mouse() { if (detail::runtime().capture == this) detail::runtime().capture = nullptr; }
Widget* Widget::capture_widget() { return detail::runtime().capture; }

void Widget::invalidate(const Rect* r)
{
    Widget* t = top_level();
    if (!t || !t->impl_) return;
    auto* im = impl_of(t);
    if (im->dirty.size() > 64) { im->dirty_all = true; return; }
    if (!r) { im->dirty_all = true; return; }
    Widget* self = this;
    Rect ar = detail::abs_rect(self);
    im->dirty.push_back({ar.x + r->x, ar.y + r->y, r->w, r->h});
}

void Widget::invalidate_now() { invalidate(); }

void Widget::set_title(const std::string& utf8)
{
    Widget* t = top_level();
    if (t && impl_of(t)->window) SDL_SetWindowTitle(impl_of(t)->window, utf8.c_str());
}

void Widget::maximize(bool on)
{
    Widget* t = top_level();
    if (!t || !impl_of(t)->window) return;
    if (on) SDL_MaximizeWindow(impl_of(t)->window);
    else SDL_RestoreWindow(impl_of(t)->window);
}

void Widget::fullscreen(bool on)
{
    Widget* t = top_level();
    if (!t || !impl_of(t)->window) return;
    SDL_SetWindowFullscreen(impl_of(t)->window, on);
}

bool Widget::is_fullscreen() const
{
    Widget* t = const_cast<Widget*>(this)->top_level();
    if (!t || !impl_of(t)->window) return false;
    return (SDL_GetWindowFlags(impl_of(t)->window) & SDL_WINDOW_FULLSCREEN) != 0;
}

void Widget::close()
{
    Widget* t = top_level();
    if (!t) return;
    // 与系统关闭键同一条链：关窗请求 → 顶层 on_event → on_close_request（拆宿主/回写设置），
    // 然后隐窗并退出主循环。重入时（处理器里再调 close）只隐窗 + 退出。
    static bool s_dispatching = false;
    if (!s_dispatching) {
        s_dispatching = true;
        SDL_Event ev{};
        ev.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        if (SDL_Window* w = t->sdl_window()) ev.window.windowID = SDL_GetWindowID(w);
        detail::sdlui_dispatch_event(ev);
        s_dispatching = false;
    }
    t->show(false);
    App::instance().quit();
}

// ---------------------------------------------------------------------------
// 绘制管线：每个顶层窗口一帧（脏才画）→ 转进 SDL 表面 → UpdateWindowSurfaceRects
// ---------------------------------------------------------------------------
// 坐标系说明：SoftCanvas 的 translate 是「累加」的（tx_ += dx），所以每一层只平移
// 自己相对父的位移；clip 必须在本层平移之前、以父坐标系给出（set_clip 会 save）。
// 之前把「绝对坐标」当位移逐层 translate，实测下推了两级（目录栏内容整体低 56 px）。
static void paint_widget(Widget* w, Canvas& c)
{
    if (!w->visible()) return;
    const Rect r = w->rect();
    c.set_clip(r);
    c.translate(r.x, r.y);
    w->on_paint(c);
    for (Widget* ch : w->children()) paint_widget(ch, c);
    c.clear_clip();
}

static void dump_tree_rec(widgets::Widget* w, int depth, std::string& out)
{
    for (int i = 0; i < depth; ++i) out += "  ";
    char buf[160];
    const widgets::Rect r = w->rect();
    std::snprintf(buf, sizeof buf, "rect=(%d,%d %dx%d) vis=%d kids=%d\n", r.x, r.y, r.w, r.h,
                  w->visible() ? 1 : 0, static_cast<int>(w->children().size()));
    out += buf;
    for (widgets::Widget* c : w->children()) dump_tree_rec(c, depth + 1, out);
}
void paint_top(Widget* t)
{
    auto* im = impl_of(t);
    if (!im->window) return;
    refresh_window_surface(t);
    if (!im->surface) return;
    if (const char* dumpPath = std::getenv("SR_TREE_DUMP")) {
        if (dumpPath[0]) {
            std::string out;
            dump_tree_rec(t, 0, out);
            if (FILE* f = std::fopen(dumpPath, "wb")) {
                std::fwrite(out.data(), 1, out.size(), f);
                std::fclose(f);
            }
        }
    }
    if (!im->dirty_all && im->dirty.empty()) return;
    if (!im->canvas) im->canvas = std::make_unique<Canvas>(im->surface, im->scale);
    Canvas& c = *im->canvas;
    c.clear(SDL_Color{0, 0, 0, 255});
    // 顶层控件的 rect 是「窗口在屏幕上的位置」不是客户区几何：它自己按客户区原点画，
    // 子窗再按各自 rect（相对父）逐层平移。
    t->on_paint(c);
    for (Widget* ch : t->children()) paint_widget(ch, c);
    // 画布（RGBA straight）→ SDL 表面
    c.present(im->surface);
    SDL_UpdateWindowSurface(im->window);
}

namespace detail {
void sdlui_paint_toplevels()
{
    for (Widget* t : detail::runtime().tops) {
        if (t->visible()) paint_top(t);
    }
}

static Widget* top_for_window_id(Uint32 wid)
{
    auto& tops = detail::runtime().tops;
    if (tops.empty()) return nullptr;
    if (wid != 0) {
        for (Widget* t : tops) {
            SDL_Window* win = window_of(t);
            if (win && SDL_GetWindowID(win) == wid) return t;
        }
    }
    return tops.front();
}

// 事件分发入口（Core 的 SDL_PollEvent 循环调用）
bool sdlui_dispatch_event(const SDL_Event& e)
{
    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL: {
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            const Uint32 downWid = e.button.windowID;
            for (Widget* pt : detail::runtime().tops) {
                if (!(impl_of(pt)->window_flags & kPopup)) continue;
                SDL_Window* pwin = window_of(pt);
                if (pwin && SDL_GetWindowID(pwin) == downWid) continue;
                SDL_Event lose{};
                lose.type = SDL_EVENT_WINDOW_FOCUS_LOST;
                lose.window.windowID = pwin ? SDL_GetWindowID(pwin) : 0;
                detail::deliver_event(pt, lose);
            }
        }
        if (detail::runtime().capture) return detail::deliver_event(detail::runtime().capture, e);
        if (detail::runtime().tops.empty()) return false;
        Uint32 wid = 0;
        float x = 0, y = 0;
        if (e.type == SDL_EVENT_MOUSE_WHEEL) {
            wid = e.wheel.windowID;
            x = e.wheel.mouse_x; y = e.wheel.mouse_y;
        } else if (e.type == SDL_EVENT_MOUSE_MOTION) {
            wid = e.motion.windowID;
            x = e.motion.x; y = e.motion.y;
        } else {
            wid = e.button.windowID;
            x = e.button.x; y = e.button.y;
        }
        Widget* t = top_for_window_id(wid);
        Widget* hit = detail::hit_test(t, static_cast<int>(x), static_cast<int>(y));
        if (hit) return detail::deliver_event(hit, e);
        return detail::deliver_event(t, e);
    }
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED: {
        // 顶层窗口尺寸变了：同步表面与画布后再回写 rect，并触发 on_resize 重排重绘。
        Widget* t = top_for_window_id(e.window.windowID);
        if (!t) return false;
        auto* im = impl_of(t);
        if (im->window) {
            refresh_window_surface(t);
            int ww = 0, wh = 0;
            SDL_GetWindowSize(im->window, &ww, &wh);
            s_from_sdl = true;
            t->set_rect(Rect(t->rect().x, t->rect().y, ww, wh));
            s_from_sdl = false;
        }
        return detail::deliver_event(t, e);
    }
    case SDL_EVENT_WINDOW_MOVED: {
        Widget* t = top_for_window_id(e.window.windowID);
        if (!t) return false;
        s_from_sdl = true;
        t->set_rect(Rect(e.window.data1, e.window.data2, t->rect().w, t->rect().h));
        s_from_sdl = false;
        return true;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        return detail::deliver_event(top_for_window_id(e.window.windowID), e);
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_TEXT_EDITING: {
        if (detail::runtime().focus) return detail::deliver_event(detail::runtime().focus, e);
        if (!detail::runtime().tops.empty()) return detail::deliver_event(detail::runtime().tops.front(), e);
        return false;
    }
    default:
        if (detail::runtime().tops.empty()) return false;
        return detail::deliver_event(top_for_window_id(0), e);
    }
}

}  // namespace detail

}  // namespace widgets
