// Loop.cpp —— SDL3 原生 UI 层：应用主循环 / 事件 / 定时器 / 剪贴板。
#include "Widgets.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace widgets {

// 实现在 Window.cpp（同一命名空间 widgets，外部链接）。
bool sdlui_dispatch_event(const SDL_Event& e);
void sdlui_paint_toplevels();

std::wstring to_wide(const char* s, size_t n)
{
    std::wstring out;
    if (!s) return out;
    out.reserve(n);
    size_t i = 0;
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        unsigned int cp = 0;
        size_t extra = 0;
        if (c < 0x80) cp = c;
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { ++i; continue; }
        if (i + extra >= n) break;
        bool ok = true;
        for (size_t k = 1; k <= extra; ++k) {
            unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) { ++i; continue; }
        i += extra + 1;
        if (cp <= 0xFFFF) out.push_back(static_cast<wchar_t>(cp));
        else if (cp <= 0x10FFFF) {
            if constexpr (sizeof(wchar_t) == 2) {
                cp -= 0x10000;
                out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
                out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
            } else out.push_back(static_cast<wchar_t>(cp));
        }
    }
    return out;
}

std::wstring to_wide(const std::string& s) { return to_wide(s.c_str(), s.size()); }

std::string to_utf8(const wchar_t* s, size_t n)
{
    std::string out;
    if (!s) return out;
    for (size_t i = 0; i < n; ++i) {
        unsigned int cp = static_cast<unsigned int>(s[i]);
        if (sizeof(wchar_t) == 2 && cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
            unsigned int lo = static_cast<unsigned int>(s[++i]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        }
        if (cp < 0x80) out.push_back(static_cast<char>(cp));
        else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string to_utf8(const std::wstring& s) { return to_utf8(s.c_str(), s.size()); }

// ---- Event 便捷读取 ----
Point Event::position() const
{
    switch (e_->type) {
    case SDL_EVENT_MOUSE_MOTION: return Point(e_->motion.x, e_->motion.y);
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: return Point(e_->button.x, e_->button.y);
    case SDL_EVENT_MOUSE_WHEEL: return Point(e_->wheel.mouse_x, e_->wheel.mouse_y);
    default: return Point();
    }
}

bool Event::left_down() const
{
    if (e_->type == SDL_EVENT_MOUSE_BUTTON_DOWN) return e_->button.button == SDL_BUTTON_LEFT;
    if (e_->type == SDL_EVENT_MOUSE_BUTTON_UP) return false;
    if (e_->type == SDL_EVENT_MOUSE_MOTION) return (e_->motion.state & SDL_BUTTON_LMASK) != 0;
    return false;
}

bool Event::right_down() const
{
    if (e_->type == SDL_EVENT_MOUSE_BUTTON_DOWN) return e_->button.button == SDL_BUTTON_RIGHT;
    if (e_->type == SDL_EVENT_MOUSE_BUTTON_UP) return false;
    if (e_->type == SDL_EVENT_MOUSE_MOTION) return (e_->motion.state & SDL_BUTTON_RMASK) != 0;
    return false;
}

// ---- App ----
namespace {

std::mutex g_post_mtx;
std::deque<std::function<void()>> g_post;
std::atomic<bool> g_quit{false};

Uint32 g_wake_event = 0;
Uint32 g_timer_event = 0;

void drain_post()
{
    std::deque<std::function<void()>> local;
    {
        std::lock_guard<std::mutex> lk(g_post_mtx);
        local.swap(g_post);
    }
    for (auto& fn : local) {
        if (fn) fn();
    }
}

}  // namespace

App& App::instance()
{
    static App app;
    return app;
}

void App::quit() { g_quit.store(true); }

void App::post(std::function<void()> fn)
{
    std::lock_guard<std::mutex> lk(g_post_mtx);
    g_post.push_back(std::move(fn));
}

bool App::clipboard_text(std::wstring& out)
{
    char* txt = SDL_GetClipboardText();
    if (!txt) return false;
    out = to_wide(txt);
    SDL_free(txt);
    return true;
}

bool App::set_clipboard_text(const std::wstring& text)
{
    return SDL_SetClipboardText(to_utf8(text).c_str());
}

void App::yield()
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT) { g_quit.store(true); continue; }
        if (e.type == SDL_EVENT_USER && e.user.code == 0x5352) {
            auto* t = static_cast<Timer*>(e.user.data1);
            if (t) t->fire();
            continue;
        }
        sdlui_dispatch_event(e);
    }
    drain_post();
    sdlui_paint_toplevels();
}

// 一帧：泵事件 → 回投 posted → 画面脏的顶层窗口。
namespace {
void pump_event(const SDL_Event& e)
{
    if (e.type == SDL_EVENT_QUIT) { g_quit.store(true); return; }
    if (e.type == SDL_EVENT_USER && e.user.code == 0x5352) {
        auto* t = static_cast<Timer*>(e.user.data1);
        if (t) t->fire();
        return;
    }
    sdlui_dispatch_event(e);
}

void pump_once(int wait_ms)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) pump_event(e);
    drain_post();
    sdlui_paint_toplevels();
    if (wait_ms > 0 && SDL_WaitEventTimeout(&e, wait_ms)) {
        pump_event(e);
        while (SDL_PollEvent(&e)) pump_event(e);
        drain_post();
        sdlui_paint_toplevels();
    }
}
}  // namespace

int App::run()
{
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) return 1;
    g_quit.store(false);
    while (!g_quit.load()) pump_once(16);
    SDL_Quit();
    return 0;
}

// ---- Timer（SDL_AddTimer + 事件回投）----
struct TimerBridge {
    static Uint32 SDLCALL on_timer(void* param, SDL_TimerID id, Uint32 interval)
    {
        auto* t = static_cast<Timer*>(param);
        if (!t) return 0;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_USER;
        e.user.code = 0x5352;  // 'SR'
        e.user.data1 = t;
        SDL_PushEvent(&e);
        return interval;
    }
};

Timer::Timer(Widget* owner, int id) : owner_(owner), id_(id) {}

Timer::~Timer() { stop(); }

void Timer::start(int ms, bool one_shot)
{
    stop();
    if (ms <= 0) return;
    one_shot_ = one_shot;
    const Uint32 interval = static_cast<Uint32>(ms);
    tid_ = SDL_AddTimer(interval, [](void* p, SDL_TimerID, Uint32 iv) -> Uint32 {
        auto* t = static_cast<Timer*>(p);
        if (!t) return 0;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_USER;
        e.user.code = 0x5352;
        e.user.data1 = t;
        SDL_PushEvent(&e);
        return t->one_shot_ ? 0 : iv;
    }, this);
    running_ = tid_ != 0;
}

// 事件回投到 UI 线程后由主循环调用：派发 on_tick（单次定时器随即标记停止）。
void Timer::fire()
{
    if (!running_) return;
    if (one_shot_) { running_ = false; tid_ = 0; }
    if (on_tick) on_tick(id_);
}

void Timer::stop()
{
    if (tid_) {
        SDL_RemoveTimer(tid_);
        tid_ = 0;
    }
    running_ = false;
}

}  // namespace widgets
