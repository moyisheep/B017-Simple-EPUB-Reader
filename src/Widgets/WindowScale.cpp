// WindowScale.cpp —— plat::ui_scale 家族（界面缩放倍率）。
//
// 口径：显式倍率（设置页「界面缩放」）优先；否则取主窗当前用的倍率
// （窗口表面像素 / 布局 DIP）；都没有窗口时退到主显示器 content scale。
#include "Detail.h"
#include "../Platform/Platform.h"

#include <SDL3/SDL.h>

#include <algorithm>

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
