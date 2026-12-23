// SdlCompat 内部共享声明（仅 SdlCompat*.cpp 使用）。
#pragma once
#ifndef SR_SDLCOMPAT_INTERNAL_H
#define SR_SDLCOMPAT_INTERNAL_H

#include "wx/compat.h"

struct SDL_Window;
union SDL_Event;

namespace plat {
    // ---- Core.cpp ----
    void core_wake();
    void drain_call_after();
    void timers_fire_due();
    long long next_timer_due_ms(); // -1 = 无定时器
    unsigned long long monotonic_ms();
    bool take_quit_requested();
    void reset_quit_requested();
    bool wake_event(const SDL_Event& e); // 内部唤醒事件判定

    // ---- Window.cpp ----
    void window_init();
    void window_shutdown();
    void window_handle_sdl_event(const SDL_Event& e);
    void flush_deferred_delete();
    void paint_dirty_toplevels();
    bool has_toplevel_frames();
    void schedule_deferred_delete(wxWindow* w);
    wxWindow* focus_window();
    void render_tree_to_canvas(wxWindow* win, class SrSoftCanvas* canvas,
                                         double scale, int w, int h);
    SDL_Window* sdl_window_of(wxWindow* w);
    bool dialog_pump_until(bool& done);
    void apply_titlebar_appearance(); // SDL3 标题栏深浅色（_WIN32 有效）
    // 系统默认界面字体（Win：SPI_GETNONCLIENTMETRICS 的消息字体；其他平台：默认 GUI 字体）。
    // 放在 SdlCompatCore.cpp 里实现以避免 windows.h 的 DrawText/GetCharWidth 宏污染本层。
    wxFont system_ui_font();

    // ---- 像素格式转换（SdlCompatWindow.cpp）：RGB24 / RGBA32 → 32 位表面行 ----
    // bgra=false 时目标内存序为 R,G,B,X；true 时按 SDL 掩码判定为 B,G,R,X（小端 XRGB8888）。
    // 供落屏直写与回归测试共用同一实现（行尾/尾像素路径）。
    // 标量参考实现与 SIMD 实现分开导出：单测对拍两条路径必须逐字节一致，
    // 现场排查可用 SR_NO_SIMD=1 强制标量。
    void rgb24_to_x32_scalar(const unsigned char* src, int w, int h, int srcStride,
                             unsigned char* dst, int dstStride, bool bgra);
    void rgb24_to_x32_simd(const unsigned char* src, int w, int h, int srcStride,
                           unsigned char* dst, int dstStride, bool bgra);
    // AVX2 实现单独编译单元（RgbConvertAvx2.cpp，由 /arch:AVX2 编译）；
    // 调用前必须用 cpu_supports_avx2() 守卫，本函数自身不做探测。
    void rgb24_to_x32_avx2(const unsigned char* src, int w, int h, int srcStride,
                           unsigned char* dst, int dstStride, bool bgra);
    bool cpu_supports_avx2();
    // 编译开关与 CPU 能力同时成立才算 AVX2 生效（单测据此证明对拍非空断言）。
    bool rgb24_x32_avx2_active();
    void rgb24_to_x32(const unsigned char* src, int w, int h, int srcStride,
                         unsigned char* dst, int dstStride, bool bgra);
    void rgba32_to_x32(const unsigned char* src, int w, int h, int srcStride,
                          unsigned char* dst, int dstStride, bool bgra, bool keepAlpha);

    // 输入法候选窗跟随插入点：caretX/caretClientY/caretH 用控件客户区逻辑坐标。
    void update_ime_caret(wxWindow* w, int caretX, int caretClientY, int caretH);

    // 组字（预编辑）串写入目标控件的预编辑状态；空串表示取消组字。
    // start/length 为 SDL 给的 UTF-8 字节偏移与长度。SDL_EVENT_TEXT_EDITING 与本入口共用同一实现，
    // 测试钩子可直接调用做无输入法的可复现验证。
    void apply_text_editing(wxWindow* target, const char* utf8, int start, int length);

    // 测量缓存未命中累计次数（取走即清零）。只给测试用：证明 release_all() 换代后
    // 同一串必然重新走一遍字形加载，而不是命中旧键（F1）。
    long long take_measure_cache_misses();

    // ---- 坐标：wx 逻辑屏幕坐标（DIP） ↔ SDL 物理屏幕像素 ----
    wxPoint physical_to_logical(const wxPoint& pp);
    wxPoint logical_to_physical(const wxPoint& lp);
} // namespace plat

#endif // SR_SDLCOMPAT_INTERNAL_H
