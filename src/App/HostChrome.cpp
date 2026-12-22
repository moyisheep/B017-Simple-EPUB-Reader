// HostChrome.cpp —— chrome 淡出驱动（见 ChromeFade.h）。
//
// 计时用平台精确定时器（与滚动动画同一套），只重绘三块 chrome 小窗，
// 不触发画布重绘；alpha 稳定到目标值后立刻停表，静止期零开销。
#include "ChromeFade.h"

#include "HostInternal.h"
#include "HostState.h"      // ui_portable::g_host（本文件直接读它，不依赖传递包含）
#include "StatusBarView.h"  // statusRow 的完整类型

#include "../Platform/Platform.h"

#include <wx/app.h>
#include <wx/textctrl.h>
#include <wx/window.h>

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace chrome {
namespace {

constexpr float kFaded = 0.08f;        // 淡到位后的不透明度（几乎不可见）
constexpr double kFadeOutMs = 120.0;   // 滚动开始 → 淡出完成
constexpr double kFadeInMs = 180.0;    // 停止滚动 → 回到不透明
constexpr double kRestoreDelayMs = 500.0;   // 最后一次滚动之后等多久开始浮现

float g_alpha = 1.0f;
double g_lastScrollMs = 0.0;
double g_lastTickMs = 0.0;
uintptr_t g_timer = 0;

double now_ms()
{
    using clock = std::chrono::steady_clock;
    static const clock::time_point t0 = clock::now();
    return std::chrono::duration<double, std::milli>(clock::now() - t0).count();
}

std::function<void()> g_menu_repaint;

void repaint_chrome()
{
    // tick() 跑在精确计时器的工作线程上，wx 的 Refresh 必须由 UI 线程发起，
    // 否则请求被静默丢弃：实测菜单栏在整段淡出里一帧都没重绘，只有每秒自己
    // 刷新的状态栏跟着变了色。所有重绘请求一律 CallAfter 投回 UI 线程。
    const auto request = [] {
        if (ui_portable::g_host.statusRow) ui_portable::g_host.statusRow->Refresh(false);
        if (ui_portable::g_host.vscroll) ui_portable::g_host.vscroll->Refresh(false);
        if (g_menu_repaint) g_menu_repaint();
    };
    if (wxTheApp) wxTheApp->CallAfter(request);
    else request();
}

void stop_timer()
{
    if (g_timer != 0) {
        plat::stop_precise_timer(g_timer);
        g_timer = 0;
    }
}

// 停表必须回到 UI 线程做。plat::stop_precise_timer 是 join 语义（等本次回调退出），
// 在回调线程里调它就是等自己：winmm 的多媒体定时器回调线程是进程级共享的，一旦自锁，
// 之后本进程所有 timeSetEvent（含平滑滚动的 4 ms 节拍）都不再触发 —— 表现是滚轮
// 停手约 0.7 s 后彻底不动，且没有任何错误信息。
void stop_timer_from_ui()
{
    if (!wxTheApp) {
        stop_timer();
        return;
    }
    wxTheApp->CallAfter([] {
        if (g_alpha >= 1.0f) stop_timer();
    });
}

void tick(void*)
{
    const double t = now_ms();
    const double dt = std::max(0.0, t - g_lastTickMs);
    g_lastTickMs = t;
    const float before = g_alpha;
    if (t - g_lastScrollMs < kRestoreDelayMs) {
        // 还在滚动：快速淡出到 kFaded。
        g_alpha = std::max(kFaded, g_alpha - static_cast<float>(dt / kFadeOutMs));
    } else {
        // 已停手：淡回不透明。
        g_alpha = std::min(1.0f, g_alpha + static_cast<float>(dt / kFadeInMs));
    }
    if (g_alpha != before) repaint_chrome();
    if (g_alpha >= 1.0f) {
        g_alpha = 1.0f;
        stop_timer_from_ui();   // 回调线程上不许自停（见该函数注释）
    }
}

void start_timer()
{
    if (g_timer != 0) return;
    g_lastTickMs = now_ms();
    g_timer = plat::start_precise_timer(16, true, &tick, nullptr);
}

} // namespace

float fade_alpha()
{
    return g_alpha;
}

wxColour fade(const ColorRGBA8& c)
{
    const float a = g_alpha;
    if (a >= 0.999f) return wxColour(c.r, c.g, c.b, c.a);
    const ColorRGBA8& bg = theme::current().window_bg;
    const auto mixc = [a](std::uint8_t x, std::uint8_t y) -> std::uint8_t {
        return static_cast<std::uint8_t>(y + (x - y) * a + 0.5f);
    };
    return wxColour(mixc(c.r, bg.r), mixc(c.g, bg.g), mixc(c.b, bg.b));
}

bool fade_allowed()
{
    if (!ui_portable::g_host.active) return false;
    if (ui_portable::g_host.active->selection.valid && !ui_portable::g_host.active->selection.empty()) return false;
    if (ui_portable::g_host.vscroll && ui_portable::g_host.vscroll->IsDragging()) return false;
    // 输入法组合必须在文本框内发生：焦点在文本框时不淡出（本后端不暴露
    // composition 事件，这是等价的代理判据）。
    wxWindow* focus = wxWindow::FindFocus();
    if (focus && dynamic_cast<wxTextCtrl*>(focus)) return false;
    return true;
}

void note_scroll()
{
    if (!fade_allowed()) {
        reset();
        return;
    }
    g_lastScrollMs = now_ms();
    if (g_alpha > kFaded) start_timer();
}

void set_menu_repaint(std::function<void()> fn)
{
    g_menu_repaint = std::move(fn);
}

void reset()
{
    stop_timer();
    if (g_alpha != 1.0f) {
        g_alpha = 1.0f;
        repaint_chrome();
    }
}

} // namespace chrome
