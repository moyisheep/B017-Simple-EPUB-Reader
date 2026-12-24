// Detail.h —— widgets 层内部接口（只给 src/Widgets 的 .cpp 用，App 层不要 include）。
//
// 为什么有它：窗口/抓帧/缩放/探针拆成多个 TU 后要共用同一份运行时状态，而
// Widget::Impl 是私有嵌套类型，外部 TU 拿不到。这里用一组访问器代替，
// 同时把原来散落的匿名 namespace + 文件级全局量收成 runtime() 一处持有。
#pragma once

#include "Widgets.h"

#include <SDL3/SDL.h>
#include <vector>

namespace widgets::detail {

struct Runtime {
    std::vector<Widget*> tops;
    Widget* focus = nullptr;
    Widget* capture = nullptr;
    Widget* hover = nullptr;
};

// 唯一实例（函数内静态，不再有文件级 g_* 全局量）。
Runtime& runtime();

// 几何 / 命中 / 事件投递
Rect abs_rect(Widget* w);
Widget* hit_test(Widget* root, int x, int y);
Widget* top_of(Widget* w);
bool deliver_event(Widget* target, const SDL_Event& e);

// 顶层窗口对象访问器
SDL_Window* window_of(Widget* w);
SDL_Surface* surface_of(Widget* w);
double scale_of(Widget* w);
void set_scale_of(Widget* w, double s);
void drop_canvas(Widget* w);
void mark_dirty_all(Widget* w);

// 主窗当前渲染倍率（无窗口返回 0）；把倍率应用到全部顶层并重画。
double primary_scale();
void rescale_tops(double scale);

// 抓顶层窗口表面的 RGBA32 像素（已锁表面并转换格式）。
bool grab_surface_rgba(SDL_Window* window, std::vector<unsigned char>& rgba, int* pw, int* ph);

// 主循环（Loop.cpp）用
void sdlui_paint_toplevels();
bool sdlui_dispatch_event(const SDL_Event& e);

}  // namespace widgets::detail
