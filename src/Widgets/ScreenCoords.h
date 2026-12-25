// ScreenCoords.h —— SDL 窗口/显示器（物理像素）与 App 布局（DIP）之间的唯一换算口。
//
// Windows 上 SDL3 的窗口尺寸、窗口位置、鼠标坐标、显示器边界全都是物理像素
// （125% 下 1024 DIP 的窗口必须是 1280 px）。App 的控件 rect / 布局 / 屏幕坐标
// 一律是 DIP，跨 SDL 边界时在这里折一次，不再散落到各调用点。
#pragma once

#include "Widgets.h"

#include <SDL3/SDL.h>

namespace widgets {

// 显示器与窗口的「物理像素 / DIP」倍率：显式界面缩放优先，否则取显示器缩放。
double display_dip_scale(SDL_DisplayID disp);
double window_dip_scale(SDL_Window* win);

// 窗口左上角的屏幕位置（DIP）。
Point window_position_dip(SDL_Window* win);
// 显示器可用区 / 全屏区（DIP）。
bool display_usable_bounds_dip(SDL_DisplayID disp, Rect* out);
bool display_bounds_dip(SDL_DisplayID disp, Rect* out);
// 全局鼠标位置（DIP，按该点所在显示器的倍率折算）。
Point global_mouse_dip();

}  // namespace widgets
