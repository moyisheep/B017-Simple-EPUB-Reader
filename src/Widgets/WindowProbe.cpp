// WindowProbe.cpp —— 点击/双击/拖选探针与窗口状态串（原 SdlCompatWindow.cpp）。
//
// 走的是同一条命中测试 + 事件投递链路（sdlui_dispatch_event），只省掉真实鼠标那层。
#include "Detail.h"
#include "ScreenCoords.h"
#include "../Platform/Platform.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <string>

namespace plat {

static Uint32 g_probe_window_id = 0;

static void probe_mouse(Uint32 type, float x, float y, Uint8 button, Uint8 clicks, Uint32 state)
{
    // 探针入参是 DIP；sdlui_dispatch_event 按 SDL 原始事件口径把像素折回 DIP，
    // 所以这里先乘回该窗口的倍率。
    SDL_Window* win = g_probe_window_id ? SDL_GetWindowFromID(g_probe_window_id) : nullptr;
    const double sc = widgets::window_dip_scale(win);
    SDL_Event ev{};
    ev.type = type;
    if (type == SDL_EVENT_MOUSE_MOTION) ev.motion.windowID = g_probe_window_id;
    else if (type == SDL_EVENT_MOUSE_BUTTON_DOWN || type == SDL_EVENT_MOUSE_BUTTON_UP) ev.button.windowID = g_probe_window_id;
    if (type == SDL_EVENT_MOUSE_MOTION) {
        ev.motion.x = static_cast<float>(x * sc);
        ev.motion.y = static_cast<float>(y * sc);
        ev.motion.state = state;
    } else {
        ev.button.x = static_cast<float>(x * sc);
        ev.button.y = static_cast<float>(y * sc);
        ev.button.button = button;
        ev.button.clicks = clicks;
        ev.button.down = (type == SDL_EVENT_MOUSE_BUTTON_DOWN);
    }
    widgets::detail::sdlui_dispatch_event(ev);
}

// 客户区 DIP → 顶层窗口坐标（canvas 控件在窗口树里的绝对原点要加上）。
static void to_window_coords(void* canvas, int cx, int cy, float* ox, float* oy)
{
    *ox = static_cast<float>(cx);
    *oy = static_cast<float>(cy);
    if (auto* w = static_cast<widgets::Widget*>(canvas)) {
        const widgets::Rect r = widgets::detail::abs_rect(w);
        *ox += static_cast<float>(r.x);
        *oy += static_cast<float>(r.y);
        if (SDL_Window* win = w->sdl_window()) g_probe_window_id = SDL_GetWindowID(win);
    }
}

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
    widgets::detail::Runtime& rt = widgets::detail::runtime();
    const int n = static_cast<int>(rt.tops.size());
    widgets::Widget* main_top = nullptr;
    for (widgets::Widget* t : rt.tops) {
        if (t->visible()) { main_top = t; break; }
    }
    if (!main_top && n > 0) main_top = rt.tops.front();
    SDL_Window* w = widgets::detail::window_of(main_top);
    if (!w) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "flags=0x0 tops=%d client=0x0 dpi=%.2f fs=0", n,
                      ui_scale_factor());
        return buf;
    }
    const Uint32 flags = SDL_GetWindowFlags(w);
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(w, &pw, &ph);
    const double sc = widgets::window_dip_scale(w);
    const int ww = std::max(1, static_cast<int>(std::lround(pw / sc)));
    const int wh = std::max(1, static_cast<int>(std::lround(ph / sc)));
    const int fs = (flags & SDL_WINDOW_FULLSCREEN) ? 1 : 0;
    char buf[192];
    std::snprintf(buf, sizeof buf, "flags=0x%08X tops=%d client=%dx%d dpi=%.2f fs=%d",
                  static_cast<unsigned>(flags), n, ww, wh, ui_scale_factor(), fs);
    return buf;
}

}  // namespace plat
