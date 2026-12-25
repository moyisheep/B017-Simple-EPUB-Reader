// Window.cpp —— SDL3 原生 UI 层窗口/控件树/事件分发/绘制管线。
//
// 顶层窗口就是一个 SDL_Window*（SDL_CreateWindow / SDL_GetWindowSurface /
// SDL_UpdateWindowSurfaceRects）。绘制走 widgets::Canvas（软件光栅），每帧把 RGBA 画布
// 转进窗口表面并只更新脏区。事件直接来自 SDL_PollEvent，经命中测试落到控件后交给
// Widget::on_event(const SDL_Event&)。
#include "Detail.h"
#include "Widgets.h"
#include "SoftCanvas.h"
#include "ScreenCoords.h"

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
    std::string title;
    uint64_t gen = 0;   // 顶层窗口「显隐/几何」代数：本次事件里被复用/重排过的弹层不再算外部点击目标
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
    // Widget 坐标（rect/client_size/鼠标）一律是 DIP；画布倍率 = 物理像素 / DIP，
    // 只由界面缩放决定（显式 ui_scale 优先，否则窗口所在显示器缩放）。
    const double sc = window_dip_scale(im->window);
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

void rescale_tops()
{
    for (Widget* t : runtime().tops) {
        auto* im = impl_of(t);
        const double sc = im->window ? window_dip_scale(im->window) : 1.0;
        im->scale = sc;
        if (im->window) {
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(im->window, &pw, &ph);
            const int nw = std::max(1, static_cast<int>(std::lround(t->rect().w * sc)));
            const int nh = std::max(1, static_cast<int>(std::lround(t->rect().h * sc)));
            if (nw != pw || nh != ph) SDL_SetWindowSize(im->window, nw, nh);
        }
        refresh_window_surface(t);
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
    if (detail::runtime().hover == this) detail::runtime().hover = nullptr;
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
            const double sc = window_dip_scale(win);
            int cx = 0, cy = 0;
            SDL_GetWindowPosition(win, &cx, &cy);
            const int tx = static_cast<int>(std::lround(r.x * sc));
            const int ty = static_cast<int>(std::lround(r.y * sc));
            if (cx != tx || cy != ty) SDL_SetWindowPosition(win, tx, ty);
            int cw = 0, ch = 0;
            SDL_GetWindowSizeInPixels(win, &cw, &ch);
            const int tw = std::max(1, static_cast<int>(std::lround(r.w * sc)));
            const int th = std::max(1, static_cast<int>(std::lround(r.h * sc)));
            if (cw != tw || ch != th) SDL_SetWindowSize(win, tw, th);
        }
    }
    if (!parent_) ++impl_of(this)->gen;
    invalidate();
    if (sized) on_size_changed();
}

bool Widget::show(bool visible)
{
    // 顶层控件 visible_ 默认 true：show(true) 时窗口还没建，必须继续走下去建窗，
    // 否则主窗永远不会 CreateWindow（实测：进程活着但没有窗口，采帧全空）。
    if (visible_ == visible && (!visible || parent_ || impl_of(this)->window)) return true;
    visible_ = visible;
    if (!parent_) ++impl_of(this)->gen;
    if (!parent_) {
        auto* im = impl_of(this);
        if (!im->window) {
            // 必须用 WithProperties 一次性原子指定 HIDDEN + BORDERLESS + 非激活：
            // 旧的 SDL_CreateWindow 会先以默认 WS_OVERLAPPED 可见态建窗（带蓝标题栏 X），
            // 再补样式/移位，DWM 会短暂画出系统标题栏；show 还会抢走主窗激活让标题栏闪。
            // SDL3 的窗口尺寸/位置是物理像素（Windows 上 125% 不替我们乘倍率），
            // 布局 rect_ 是 DIP：建窗时按当前倍率折算成像素。
            const double sc = window_dip_scale(nullptr);
            im->scale = sc;
            const int dw = rect_.w > 0 ? rect_.w : 960;
            const int dh = rect_.h > 0 ? rect_.h : 640;
            // SDL3 Windows 的 borderless 默认用 STYLE_BORDERLESS_WINDOWED（WS_POPUP +
            // WS_CAPTION + WS_SYSMENU）；窗口逻辑上是无边框（WM_NCCALCSIZE 归零），
            // 但系统标题栏样式还在：WM_NCACTIVATE（激活切换）或标题改动时
            // DefWindowProc 会把系统标题栏画到内容上，表现为弹层偶发一瞬蓝标题栏
            // （SDL 3.2.22 已知问题，上游后由 #15275 修）。关掉该 hint 让 SDL 用
            // 纯 WS_POPUP 的 STYLE_BORDERLESS，样式里没有 caption 可画。
            // 本应用的 kBorderNone 顶层都是自绘弹层/提示窗，不需要系统 caption。
            if ((flags_ & kBorderNone) != 0) SDL_SetHint("SDL_BORDERLESS_WINDOWED_STYLE", "0");
            SDL_PropertiesID props = SDL_CreateProperties();
            SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
            SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING,
                                  im->title.empty() ? "SimpleReader" : im->title.c_str());
            SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER,
                                  std::max(1, static_cast<int>(std::lround(dw * sc))));
            SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER,
                                  std::max(1, static_cast<int>(std::lround(dh * sc))));
            SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER,
                                  static_cast<int>(std::lround(rect_.x * sc)));
            SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER,
                                  static_cast<int>(std::lround(rect_.y * sc)));
            SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
            SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN,
                                   (flags_ & kBorderNone) != 0);
            SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN,
                                   (flags_ & kBorderNone) == 0);
            if (flags_ & kPopup) {
                SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_UTILITY_BOOLEAN, true);
                SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, false);
            }
            im->window = SDL_CreateWindowWithProperties(props);
            SDL_DestroyProperties(props);
            if (im->window)
                SDL_SetWindowPosition(im->window,
                                      static_cast<int>(std::lround(rect_.x * sc)),
                                      static_cast<int>(std::lround(rect_.y * sc)));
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
    if (!t) return;
    impl_of(t)->title = utf8;
    if (impl_of(t)->window) SDL_SetWindowTitle(impl_of(t)->window, utf8.c_str());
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
    // 向目标顶层自身投递关窗请求；非主窗只关自己，绝不退出整个 App。
    // 处理器可能直接 delete t（如设置/统计 do_close），handled=true 后不再触碰 t。
    static bool s_dispatching = false;
    bool handled = false;
    if (!s_dispatching) {
        s_dispatching = true;
        SDL_Event ev{};
        ev.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        if (impl_of(t)->window) ev.window.windowID = SDL_GetWindowID(impl_of(t)->window);
        handled = detail::deliver_event(t, ev);
        s_dispatching = false;
    }
    if (!handled) t->show(false);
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
    // 画前清脏（快照语义）：绘制过程中若有控件再 invalidate()，标记会被重新置上，
    // 下一帧再画。不清脏会让主循环每 16 ms 无条件整窗重绘（空闲 CPU 高）。
    im->dirty_all = false;
    im->dirty.clear();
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

void paint_now(Widget* w)
{
    if (!w) return;
    Widget* t = w->top_level();
    if (!t) return;
    paint_top(t);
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
        return nullptr;   // 已销毁/未知窗口的事件绝不能误投给 tops.front()（主窗）
    }
    for (Widget* t : tops) {
        if (t->visible() && !(impl_of(t)->window_flags & kPopup)) return t;
    }
    return tops.front();
}

// 事件分发入口（Core 的 SDL_PollEvent 循环调用）
bool sdlui_dispatch_event(const SDL_Event& raw)
{
    // SDL 鼠标坐标是窗口物理像素；本层的命中测试与控件事件一律 DIP。
    SDL_Event scaled_storage;
    const SDL_Event* src = &raw;
    if (raw.type == SDL_EVENT_MOUSE_MOTION || raw.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
        raw.type == SDL_EVENT_MOUSE_BUTTON_UP || raw.type == SDL_EVENT_MOUSE_WHEEL) {
        scaled_storage = raw;
        Uint32 wid = 0;
        if (raw.type == SDL_EVENT_MOUSE_MOTION) wid = raw.motion.windowID;
        else if (raw.type == SDL_EVENT_MOUSE_WHEEL) wid = raw.wheel.windowID;
        else wid = raw.button.windowID;
        const double sc = window_dip_scale(wid ? SDL_GetWindowFromID(wid) : nullptr);
        if (sc > 0.1) {
            SDL_Event& ce = scaled_storage;
            if (raw.type == SDL_EVENT_MOUSE_MOTION) {
                ce.motion.x = static_cast<float>(raw.motion.x / sc);
                ce.motion.y = static_cast<float>(raw.motion.y / sc);
            } else if (raw.type == SDL_EVENT_MOUSE_WHEEL) {
                ce.wheel.mouse_x = static_cast<float>(raw.wheel.mouse_x / sc);
                ce.wheel.mouse_y = static_cast<float>(raw.wheel.mouse_y / sc);
            } else {
                ce.button.x = static_cast<float>(raw.button.x / sc);
                ce.button.y = static_cast<float>(raw.button.y / sc);
            }
        }
        src = &scaled_storage;
    }
    const SDL_Event& e = *src;
    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL: {
        // 记录 MOUSE_BUTTON_DOWN 所在的窗口——后续 MOUSE_BUTTON_UP 必须路由到同一窗口，
        // 否则刚创建的 popup 会被"打开菜单的那次点击的 UP"误关掉。
        static Uint32 s_downWindowID = 0;
        static bool   s_downValid = false;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            s_downWindowID = e.button.windowID;
            s_downValid = true;
        }
        // MOUSE_BUTTON_UP 路由到 DOWN 所在的窗口（而不是鼠标当前所在的窗口）
        if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && s_downValid) {
            s_downValid = false;
            Widget* t = top_for_window_id(s_downWindowID);
            if (!t) return false;
            const float x = e.button.x, y = e.button.y;
            Widget* hit = detail::hit_test(t, static_cast<int>(x), static_cast<int>(y));
            if (hit) return detail::deliver_event(hit, e);
            return detail::deliver_event(t, e);
        }
        std::vector<std::pair<Widget*, uint64_t>> prePopups;
        Widget* downTop = nullptr;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            for (Widget* pt : detail::runtime().tops) {
                if ((impl_of(pt)->window_flags & kPopup) && impl_of(pt)->window && pt->visible())
                    prePopups.emplace_back(pt, impl_of(pt)->gen);
            }
            downTop = top_for_window_id(e.button.windowID);
        }
        bool handled = false;
        if (detail::runtime().capture) {
            handled = detail::deliver_event(detail::runtime().capture, e);
        } else if (!detail::runtime().tops.empty()) {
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
            if (!t) return false;
            Widget* hit = detail::hit_test(t, static_cast<int>(x), static_cast<int>(y));
            // 指针命中从控件 A 移到 B 时，旧控件必须收到「鼠标离开」：框架的命中
            // 只投递给当前控件，不给旧控件补 leave，像目录悬浮提示（独立穿透窗，
            // 收不到自己的 MOUSE_LEAVE）就永远不消失。这里按上次命中补发一次
            // SDL_EVENT_WINDOW_MOUSE_LEAVE（现有控件都按「清 hover/收浮层」处理它）。
            if (e.type == SDL_EVENT_MOUSE_MOTION && detail::runtime().hover != hit) {
                if (Widget* prev = detail::runtime().hover) {
                    SDL_Event lv{};
                    lv.type = SDL_EVENT_WINDOW_MOUSE_LEAVE;
                    detail::deliver_event(prev, lv);
                }
                detail::runtime().hover = hit;
            }
            handled = detail::deliver_event(hit ? hit : t, e);
        }
        // 外部点击收菜单在事件投递之后、只收点击前已存在的弹层：本次点击刚弹出的
        // 新菜单不在快照里不会被当场关掉；点在弹层（含子菜单）窗口内不触发外部关闭；
        // 用自定义 SDL_EVENT_USER code 通知，不依赖 TOOLTIP 弹层的 OS 失焦事件。
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && !prePopups.empty() &&
            !(downTop && (impl_of(downTop)->window_flags & kPopup))) {
            const Uint32 downWid = e.button.windowID;
            for (const auto& pp : prePopups) {
                Widget* pt = pp.first;
                // 本次事件里被复用/重排（如菜单栏 Click 换菜单：同一个弹层 SwitchAt）：
                // gen 变了就不再是「旧弹层」，不能当外部点击把它关掉。
                if (impl_of(pt)->gen != pp.second) continue;
                SDL_Window* pwin = window_of(pt);
                if (!pwin || !pt->visible() || SDL_GetWindowID(pwin) == downWid) continue;
                SDL_Event dis{};
                dis.type = SDL_EVENT_USER;
                dis.user.type = SDL_EVENT_USER;
                dis.user.code = 0x4d454e55;
                dis.user.windowID = SDL_GetWindowID(pwin);
                detail::deliver_event(pt, dis);
            }
        }
        return handled;
    }
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED: {
        // 顶层窗口尺寸/所在显示器变了：同步表面与画布后再回写 rect，并触发 on_resize 重排重绘。
        Widget* t = top_for_window_id(e.window.windowID);
        if (!t) return false;
        auto* im = impl_of(t);
        if (im->window) {
            refresh_window_surface(t);
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(im->window, &pw, &ph);
            if (pw > 0 && ph > 0) {
                const double sc = im->scale > 0.1 ? im->scale : 1.0;
                const int wd = std::max(1, static_cast<int>(std::lround(pw / sc)));
                const int hd = std::max(1, static_cast<int>(std::lround(ph / sc)));
                s_from_sdl = true;
                t->set_rect(Rect(t->rect().x, t->rect().y, wd, hd));
                s_from_sdl = false;
            }
        }
        return detail::deliver_event(t, e);
    }
    case SDL_EVENT_WINDOW_MOVED: {
        Widget* t = top_for_window_id(e.window.windowID);
        if (!t) return false;
        auto* im = impl_of(t);
        const double sc = im->window ? window_dip_scale(im->window) : 1.0;
        s_from_sdl = true;
        t->set_rect(Rect(static_cast<int>(std::lround(e.window.data1 / sc)),
                         static_cast<int>(std::lround(e.window.data2 / sc)),
                         t->rect().w, t->rect().h));
        s_from_sdl = false;
        return true;
    }
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
        Widget* t = top_for_window_id(e.window.windowID);
        if (!t) return false;
        if (detail::deliver_event(t, e)) return true;   // 处理器可能已销毁 t
        t->show(false);
        return true;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: {
        // 窗口级离开：顶层只收到它自己的 on_event，子控件（目录栏等）拿不到。
        // 给最后命中的控件补发一次离开，并清空记录。
        if (Widget* prev = detail::runtime().hover) {
            detail::runtime().hover = nullptr;
            SDL_Event lv{};
            lv.type = SDL_EVENT_WINDOW_MOUSE_LEAVE;
            lv.window.windowID = e.window.windowID;
            detail::deliver_event(prev, lv);
        }
        return detail::deliver_event(top_for_window_id(e.window.windowID), e);
    }
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        return detail::deliver_event(top_for_window_id(e.window.windowID), e);
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_TEXT_EDITING: {
        Widget* fw = detail::runtime().focus;
        if (fw && fw->visible() && detail::deliver_event(fw, e)) return true;
        if (e.type == SDL_EVENT_KEY_DOWN) {
            for (Widget* t : detail::runtime().tops) {
                if (t->visible() && (impl_of(t)->window_flags & kPopup)) {
                    if (detail::deliver_event(t, e)) return true;
                }
            }
        }
        Widget* t = top_for_window_id(0);
        return t ? detail::deliver_event(t, e) : false;
    }
    default:
        if (detail::runtime().tops.empty()) return false;
        return detail::deliver_event(top_for_window_id(0), e);
    }
}

}  // namespace detail

}  // namespace widgets
