// WindowScale.cpp —— plat::ui_scale 家族（界面缩放倍率）。
//
// 口径：显式倍率（设置页「界面缩放」）优先；否则取主窗当前用的倍率
// （窗口表面像素 / 布局 DIP）；都没有窗口时退到主显示器 content scale。
#include "Detail.h"
#include "../Platform/Platform.h"

#include <SDL3/SDL.h>

#include <algorithm>

#ifdef _WIN32
// DPI 感知：Windows 默认对未声明 DPI-aware 的进程虚报 100%。
// 必须在 SDL_Init / 第一个窗口创建之前调用——SDL 一旦查询过显示器就会缓存结果。
// 用静态初始化器保证在本 TU 的任何代码执行之前运行。
#include <windows.h>
static const bool s_dpi_aware = []() {
    // Per-Monitor V2 (Windows 10 1703+)
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (!u32) return false;
    typedef BOOL (WINAPI *SetCtxFn)(HANDLE);
    auto fn = reinterpret_cast<SetCtxFn>(
        GetProcAddress(u32, "SetProcessDpiAwarenessContext"));
    if (fn) {
        HANDLE ctx = reinterpret_cast<HANDLE>(INT_PTR(-4));   // PER_MONITOR_AWARE_V2
        if (fn(ctx)) return true;
    }
    // 回退：System DPI Aware（Windows 8.1+）
    HMODULE sh = GetModuleHandleW(L"shcore.dll");
    if (sh) {
        typedef HRESULT (WINAPI *SetAwarenessFn)(int);
        auto afn = reinterpret_cast<SetAwarenessFn>(
            GetProcAddress(sh, "SetProcessDpiAwareness"));
        if (afn) { afn(2); return true; }
    }
    SetProcessDPIAware();
    return true;
}();
static void ensure_dpi_awareness() { (void)s_dpi_aware; }
#else
static void ensure_dpi_awareness() {}
#endif

namespace plat {

// 显式倍率（0 = 跟随窗口/系统）。函数内静态量，不落成文件级 g_* 全局。
static double& explicit_scale()
{
    static double value = 0.0;
    return value;
}

double ui_scale() { return explicit_scale(); }

void set_ui_scale(double scale) { explicit_scale() = scale > 0.0 ? scale : 0.0; }

double ui_scale_factor()
{
    if (explicit_scale() > 0.0) return explicit_scale();
    ensure_dpi_awareness();
    const double win = widgets::detail::primary_scale();
    if (win > 0.0) return win;
    const SDL_DisplayID d = SDL_GetPrimaryDisplay();
    float s = d ? SDL_GetDisplayContentScale(d) : 0.0f;
    if (s <= 0.0f) s = 1.0f;
    return static_cast<double>(s);
}

void apply_ui_scale(double scale)
{
    set_ui_scale(scale);
    widgets::detail::rescale_tops(ui_scale_factor());
}

}  // namespace plat
