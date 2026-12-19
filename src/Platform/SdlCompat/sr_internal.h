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

// ---- 像素格式转换（SdlCompatWindow.cpp）：RGB24 / RGBA32 → 32 位表面行 ----
// bgra=false 时目标内存序为 R,G,B,X；true 时按 SDL 掩码判定为 B,G,R,X（小端 XRGB8888）。
// 供落屏直写与回归测试共用同一实现（行尾/尾像素路径）。
void sr_rgb24_to_x32(const unsigned char* src, int w, int h, int srcStride,
                     unsigned char* dst, int dstStride, bool bgra);
void sr_rgba32_to_x32(const unsigned char* src, int w, int h, int srcStride,
                      unsigned char* dst, int dstStride, bool bgra, bool keepAlpha);

// 输入法候选窗跟随插入点：caretX/caretClientY/caretH 用控件客户区逻辑坐标。
void sr_update_ime_caret(wxWindow* w, int caretX, int caretClientY, int caretH);

// ---- 坐标：wx 逻辑屏幕坐标（DIP） ↔ SDL 物理屏幕像素 ----
wxPoint sr_screen_physical_to_logical(const wxPoint& pp);
wxPoint sr_screen_logical_to_physical(const wxPoint& lp);

#endif // SR_SDLCOMPAT_INTERNAL_H
