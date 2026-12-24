// Window.cpp —— SDL3 原生 UI 层窗口/控件树/事件分发/绘制管线。
//
// 顶层窗口就是一个 SDL_Window*（SDL_CreateWindow / SDL_GetWindowSurface /
// SDL_UpdateWindowSurfaceRects）。绘制走 widgets::Canvas（软件光栅），每帧把 RGBA 画布
// 转进窗口表面并只更新脏区。事件直接来自 SDL_PollEvent，经命中测试落到控件后交给
// Widget::on_event(const SDL_Event&)。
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

bool sdlui_dispatch_event(const SDL_Event& e);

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

namespace {

struct Runtime {
    std::vector<Widget*> tops;
    Widget* focus = nullptr;
    Widget* capture = nullptr;
    Widget* hover = nullptr;
};

Runtime& rt()
{
    static Runtime r;
    return r;
}

Widget::Impl* impl_of(Widget* w) { return static_cast<Widget::Impl*>(w->impl_); }

Rect widget_abs_rect(Widget* w)
{
    Rect r = w->rect();
    for (Widget* p = w->parent(); p; p = p->parent()) {
        r.x += p->rect().x;
        r.y += p->rect().y;
    }
    return r;
}

Widget* hit_test(Widget* root, int x, int y)
{
    if (!root->visible()) return nullptr;
    for (auto it = root->children().rbegin(); it != root->children().rend(); ++it) {
        Widget* c = *it;
        if (!c->visible()) continue;
        Rect ar = widget_abs_rect(c);
        if (ar.contains(x, y)) {
            if (Widget* deeper = hit_test(c, x, y)) return deeper;
            return c;
        }
    }
    return nullptr;
}

Widget* top_of(Widget* w)
{
    while (w && w->parent()) w = w->parent();
    return w;
}

bool deliver_event(Widget* target, const SDL_Event& e)
{
    for (Widget* w = target; w; w = w->parent()) {
        if (w->on_event(e)) return true;
    }
    return false;
}

}  // namespace

Widget::Widget(Widget* parent, Rect geom, uint32_t flags)
    : parent_(parent), rect_(geom), flags_(flags), impl_(new Impl())
{
    auto* im = impl_of(this);
    im->window_flags = flags;
    if (parent) parent->add_child(this);
    else rt().tops.push_back(this);
}

Widget::~Widget()
{
    auto* im = impl_of(this);
    if (im->window) {
        SDL_DestroyWindow(im->window);
        im->window = nullptr;
    }
    if (parent_) parent_->remove_child(this);
    else {
        auto& v = rt().tops;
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
            if (im->window) {
                const double want = plat::ui_scale();
                im->scale = want > 0.0 ? want : SDL_GetWindowDisplayScale(im->window);
                if (im->scale <= 0.0) im->scale = 1.0;
                im->surface = SDL_GetWindowSurface(im->window);
                if (im->surface) {
                    im->surf_w = im->surface->w; im->surf_h = im->surface->h;
                    // 窗口表面真实像素 / 布局 DIP：两者不一致时（本机 125% 下 SDL 建出的
                    // 窗口只有 819 px 而布局是 1024 DIP）按表面算倍率，否则整幅被裁掉右侧 20%。
                    if (rect_.w > 0 && rect_.h > 0) {
                        const double sx = static_cast<double>(im->surface->w) / rect_.w;
                        const double sy = static_cast<double>(im->surface->h) / rect_.h;
                        if (sx > 0.1 && sy > 0.1) im->scale = std::min(sx, sy);
                    }
                }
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
    Widget* prev = rt().focus;
    rt().focus = this;
    if (prev && prev != this) prev->on_focus(false);
    if (prev != this) on_focus(true);
}

bool Widget::has_focus() const { return rt().focus == this; }
Widget* Widget::focus_widget() { return rt().focus; }

void Widget::capture_mouse() { rt().capture = this; }
void Widget::release_mouse() { if (rt().capture == this) rt().capture = nullptr; }
Widget* Widget::capture_widget() { return rt().capture; }

void Widget::invalidate(const Rect* r)
{
    Widget* t = top_level();
    if (!t || !t->impl_) return;
    auto* im = impl_of(t);
    if (im->dirty.size() > 64) { im->dirty_all = true; return; }
    if (!r) { im->dirty_all = true; return; }
    Widget* self = this;
    Rect ar = widget_abs_rect(self);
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
        sdlui_dispatch_event(ev);
        s_dispatching = false;
    }
    t->show(false);
    App::instance().quit();
}

// ---------------------------------------------------------------------------
// 绘制管线：每个顶层窗口一帧（脏才画）→ 转进 SDL 表面 → UpdateWindowSurfaceRects
// ---------------------------------------------------------------------------
namespace {

void paint_widget(Widget* w, Canvas& c, int ox, int oy)
{
    if (!w->visible()) return;
    const int x = ox + w->rect().x;
    const int y = oy + w->rect().y;
    c.set_clip(Rect(x, y, w->rect().w, w->rect().h));
    c.translate(x, y);
    w->on_paint(c);
    for (Widget* ch : w->children())
        paint_widget(ch, c, x, y);
    c.clear_clip();
}

namespace {
void dump_tree_rec(widgets::Widget* w, int depth, std::string& out)
{
    for (int i = 0; i < depth; ++i) out += "  ";
    char buf[160];
    const widgets::Rect r = w->rect();
    std::snprintf(buf, sizeof buf, "rect=(%d,%d %dx%d) vis=%d kids=%d\n", r.x, r.y, r.w, r.h,
                  w->visible() ? 1 : 0, static_cast<int>(w->children().size()));
    out += buf;
    for (widgets::Widget* c : w->children()) dump_tree_rec(c, depth + 1, out);
}
}  // namespace

void paint_top(Widget* t)
{
    auto* im = impl_of(t);
    if (!im->window || !im->surface) return;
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
    // 顶层控件的 rect 是「窗口在屏幕上的位置」，不能当画笔原点平移（否则整棵树被
    // 窗口坐标再推一遍，实测 (256,28) 全窗错位）。
    paint_widget(t, c, -t->rect().x, -t->rect().y);
    // 画布（RGBA straight）→ SDL 表面
    c.present(im->surface);
    SDL_UpdateWindowSurface(im->window);
    im->dirty.clear();
    im->dirty_all = false;
}

}  // namespace

bool dump_window_png(Widget* w, const std::string& utf8_path)
{
    if (!w || utf8_path.empty()) return false;
    Widget* t = w->top_level();
    if (!t || !t->impl_) return false;
    auto* im = impl_of(t);
    if (!im->window) return false;
    paint_top(t);
    SDL_Surface* ws = SDL_GetWindowSurface(im->window);
    if (!ws || ws->w <= 0 || ws->h <= 0) return false;
    const size_t n = static_cast<size_t>(ws->w) * static_cast<size_t>(ws->h);
    std::vector<unsigned char> rgba(n * 4);
    bool ok = false;
    if (SDL_LockSurface(ws)) {
        ok = SDL_ConvertPixels(ws->w, ws->h, ws->format, ws->pixels, ws->pitch,
                               SDL_PIXELFORMAT_RGBA32, rgba.data(), ws->w * 4);
        SDL_UnlockSurface(ws);
    }
    if (!ok) return false;
    Image img(ws->w, ws->h);
    for (size_t i = 0; i < n; ++i) {
        img.data()[i * 3 + 0] = rgba[i * 4 + 0];
        img.data()[i * 3 + 1] = rgba[i * 4 + 1];
        img.data()[i * 3 + 2] = rgba[i * 4 + 2];
    }
    return img.save_png(utf8_path);
}

bool capture_window_rgb(Widget* w, std::vector<unsigned char>& out, int* pw, int* ph)
{
    if (!w) return false;
    Widget* t = w->top_level();
    if (!t || !t->impl_) return false;
    auto* im = impl_of(t);
    if (!im->window) return false;
    paint_top(t);
    SDL_Surface* ws = SDL_GetWindowSurface(im->window);
    if (!ws || ws->w <= 0 || ws->h <= 0) return false;
    const size_t n = static_cast<size_t>(ws->w) * static_cast<size_t>(ws->h);
    std::vector<unsigned char> rgba(n * 4);
    bool ok = false;
    if (SDL_LockSurface(ws)) {
        ok = SDL_ConvertPixels(ws->w, ws->h, ws->format, ws->pixels, ws->pitch,
                               SDL_PIXELFORMAT_RGBA32, rgba.data(), ws->w * 4);
        SDL_UnlockSurface(ws);
    }
    if (!ok) return false;
    out.resize(n * 3);
    for (size_t i = 0; i < n; ++i) {
        out[i * 3 + 0] = rgba[i * 4 + 0];
        out[i * 3 + 1] = rgba[i * 4 + 1];
        out[i * 3 + 2] = rgba[i * 4 + 2];
    }
    if (pw) *pw = ws->w;
    if (ph) *ph = ws->h;
    return true;
}

// 供主循环调用的窗口泵（Core 调用）
void sdlui_paint_toplevels()
{
    for (Widget* t : rt().tops) {
        if (t->visible()) paint_top(t);
    }
}

// 事件分发入口（Core 的 SDL_PollEvent 循环调用）
bool sdlui_dispatch_event(const SDL_Event& e)
{
    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL: {
        if (rt().capture) return deliver_event(rt().capture, e);
        if (rt().tops.empty()) return false;
        Widget* t = rt().tops.front();
        float x = 0, y = 0;
        if (e.type == SDL_EVENT_MOUSE_WHEEL) { x = e.wheel.mouse_x; y = e.wheel.mouse_y; }
        else { x = e.motion.x; y = e.motion.y; }
        Widget* hit = hit_test(t, static_cast<int>(x), static_cast<int>(y));
        if (hit) return deliver_event(hit, e);
        return deliver_event(t, e);
    }
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED: {
        // 顶层窗口尺寸变了：把新尺寸写回顶层 Widget 的 rect（子窗布局据此重排）。
        for (Widget* t : rt().tops) {
            auto* im = impl_of(t);
            if (!im->window) continue;
            int ww = 0, wh = 0;
            if (!SDL_GetWindowSize(im->window, &ww, &wh)) continue;
            if (t->rect().w != ww || t->rect().h != wh)
                t->set_rect(Rect(t->rect().x, t->rect().y, ww, wh));
        }
        if (!rt().tops.empty()) return deliver_event(rt().tops.front(), e);
        return false;
    }
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_TEXT_EDITING: {
        if (rt().focus) return deliver_event(rt().focus, e);
        if (!rt().tops.empty()) return deliver_event(rt().tops.front(), e);
        return false;
    }
    default:
        if (!rt().tops.empty()) return deliver_event(rt().tops.front(), e);
        return false;
    }
}

}  // namespace widgets

// ---------------------------------------------------------------------------
// plat::ui_scale 家族 / 取证探针（原 SdlCompatWindow.cpp 的 SDL3 原生版）
// ---------------------------------------------------------------------------
namespace plat {

namespace { double g_ui_scale = 0.0; }

double ui_scale() { return g_ui_scale; }

void set_ui_scale(double scale) { g_ui_scale = scale > 0.0 ? scale : 0.0; }

double ui_scale_factor()
{
    if (g_ui_scale > 0.0) return g_ui_scale;
    // 以主窗实际用的倍率（窗口表面像素 / 布局 DIP）为准，否则 App 层按 1.25 算出的
    // 设备像素尺寸会和控件层的 0.8 打架（整帧按 1:1 落屏会放大 1.25 倍被裁）。
    for (widgets::Widget* t : widgets::rt().tops) {
        auto* im = widgets::impl_of(t);
        if (im && im->window && im->scale > 0.0) return im->scale;
    }
    const SDL_DisplayID d = SDL_GetPrimaryDisplay();
    float s = d ? SDL_GetDisplayContentScale(d) : 0.0f;
    if (s <= 0.0f) s = 1.0f;
    return static_cast<double>(s);
}

void apply_ui_scale(double scale)
{
    set_ui_scale(scale);
    const double eff = ui_scale_factor();
    for (widgets::Widget* t : widgets::rt().tops) {
        auto* im = widgets::impl_of(t);
        if (!im) continue;
        im->scale = eff > 0.0 ? eff : 1.0;
        im->canvas.reset();
        im->dirty_all = true;
        t->invalidate();
    }
}

namespace {

void probe_mouse(Uint32 type, float x, float y, Uint8 button, Uint8 clicks, Uint32 state)
{
    SDL_Event ev{};
    ev.type = type;
    if (type == SDL_EVENT_MOUSE_MOTION) {
        ev.motion.x = x;
        ev.motion.y = y;
        ev.motion.state = state;
    } else {
        ev.button.x = x;
        ev.button.y = y;
        ev.button.button = button;
        ev.button.clicks = clicks;
        ev.button.down = (type == SDL_EVENT_MOUSE_BUTTON_DOWN);
    }
    widgets::sdlui_dispatch_event(ev);
}

void to_window_coords(void* canvas, int cx, int cy, float* ox, float* oy)
{
    *ox = static_cast<float>(cx);
    *oy = static_cast<float>(cy);
    if (auto* w = static_cast<widgets::Widget*>(canvas)) {
        const widgets::Rect r = widgets::widget_abs_rect(w);
        *ox += static_cast<float>(r.x);
        *oy += static_cast<float>(r.y);
    }
}

}  // namespace

void probe_click_at(void* canvas, int cx, int cy)
{
    float x = 0, y = 0;
    to_window_coords(canvas, cx, cy, &x, &y);
    probe_mouse(SDL_EVENT_MOUSE_MOTION, x, y, 0, 0, 0);
    probe_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, SDL_BUTTON_LEFT, 1, SDL_BUTTON_LMASK);
    probe_mouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y, SDL_BUTTON_LEFT, 1, 0);
}

void probe_dclick_at(void* canvas, int cx, int cy)
{
    float x = 0, y = 0;
    to_window_coords(canvas, cx, cy, &x, &y);
    probe_mouse(SDL_EVENT_MOUSE_MOTION, x, y, 0, 0, 0);
    probe_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, SDL_BUTTON_LEFT, 1, SDL_BUTTON_LMASK);
    probe_mouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y, SDL_BUTTON_LEFT, 1, 0);
    probe_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, SDL_BUTTON_LEFT, 2, SDL_BUTTON_LMASK);
    probe_mouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y, SDL_BUTTON_LEFT, 2, 0);
}

void probe_drag_at(void* canvas, int x1, int y1, int x2, int y2, int steps)
{
    float ax = 0, ay = 0, bx = 0, by = 0;
    to_window_coords(canvas, x1, y1, &ax, &ay);
    to_window_coords(canvas, x2, y2, &bx, &by);
    probe_mouse(SDL_EVENT_MOUSE_MOTION, ax, ay, 0, 0, 0);
    probe_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, ax, ay, SDL_BUTTON_LEFT, 1, SDL_BUTTON_LMASK);
    const int n = steps > 0 ? steps : 1;
    for (int i = 1; i <= n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(n);
        probe_mouse(SDL_EVENT_MOUSE_MOTION, ax + (bx - ax) * t, ay + (by - ay) * t, 0, 0,
                    SDL_BUTTON_LMASK);
    }
    probe_mouse(SDL_EVENT_MOUSE_BUTTON_UP, bx, by, SDL_BUTTON_LEFT, 1, 0);
}

std::string window_probe_state()
{
    const int n = static_cast<int>(widgets::rt().tops.size());
    widgets::Widget* main_top = nullptr;
    for (widgets::Widget* t : widgets::rt().tops) {
        if (t->visible()) { main_top = t; break; }
    }
    if (!main_top && n > 0) main_top = widgets::rt().tops.front();
    SDL_Window* w = main_top ? main_top->sdl_window() : nullptr;
    if (!w) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "flags=0x0 tops=%d client=0x0 dpi=%.2f fs=0", n,
                      ui_scale_factor());
        return buf;
    }
    const Uint32 flags = SDL_GetWindowFlags(w);
    int ww = 0, wh = 0;
    SDL_GetWindowSize(w, &ww, &wh);
    const int fs = (flags & SDL_WINDOW_FULLSCREEN) ? 1 : 0;
    char buf[192];
    std::snprintf(buf, sizeof buf, "flags=0x%08X tops=%d client=%dx%d dpi=%.2f fs=%d",
                  static_cast<unsigned>(flags), n, ww, wh, ui_scale_factor(), fs);
    return buf;
}

}  // namespace plat
