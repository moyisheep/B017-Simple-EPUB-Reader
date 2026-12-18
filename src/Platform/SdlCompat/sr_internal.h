// SdlCompat 内部共享声明（仅 SdlCompat*.cpp 使用）。
#pragma once
#ifndef SR_SDLCOMPAT_INTERNAL_H
#define SR_SDLCOMPAT_INTERNAL_H

#include "wx/compat.h"

struct SDL_Window;
union SDL_Event;

// ---- Core.cpp ----
void sr_core_wake();
void sr_drain_call_after();
void sr_timers_fire_due();
long long sr_next_timer_due_ms(); // -1 = 无定时器
unsigned long long sr_now_ms();
bool sr_take_quit_requested();
void sr_reset_quit_requested();
bool sr_wake_event(const SDL_Event& e); // 内部唤醒事件判定

// ---- Window.cpp ----
void sr_window_init();
void sr_window_shutdown();
void sr_window_handle_sdl_event(const SDL_Event& e);
void sr_flush_deferred_delete();
void sr_paint_dirty_toplevels();
bool sr_has_toplevel_frames();
void sr_schedule_deferred_delete(wxWindow* w);
wxWindow* sr_focus_window();
void sr_render_window_tree_to_canvas(wxWindow* win, class SrSoftCanvas* canvas,
                                     double scale, int w, int h);
SDL_Window* sr_sdl_window_of(wxWindow* w);
bool sr_dialog_pump_until(bool& done);
void sr_apply_titlebar_appearance(); // SDL3 标题栏深浅色（_WIN32 有效）
// 系统默认界面字体（Win：SPI_GETNONCLIENTMETRICS 的消息字体；其他平台：默认 GUI 字体）。
// 放在 SdlCompatCore.cpp 里实现以避免 windows.h 的 DrawText/GetCharWidth 宏污染本层。
wxFont sr_system_ui_font();

// ---- 坐标：wx 逻辑屏幕坐标（DIP） ↔ SDL 物理屏幕像素 ----
wxPoint sr_screen_physical_to_logical(const wxPoint& pp);
wxPoint sr_screen_logical_to_physical(const wxPoint& lp);

#endif // SR_SDLCOMPAT_INTERNAL_H
