// ============================================================================
// ChromeFade —— 滚动时 chrome（菜单栏 / 状态栏 / 滚动条）淡出，停止后浮现
//
// 语义：滚动开始后 chrome 在 ~120ms 内淡到「几乎不可见」（alpha 0.08），最后一次
// 滚动后 500ms 再在 ~180ms 内淡回。只重绘 chrome 自身的三块小窗口，**不碰画布**
// ——滚动帧 p50 不能因为这条动画变大。
//
// 不淡出的三种情形：有活动选区（淡出会让选区边界消失，打断阅读）、焦点在文本框
//（输入法组合期就在文本框内，本后端不暴露 composition 事件，这是等价的代理判据）、
// 鼠标正按住滚动条拖动。
// ============================================================================
#pragma once

#include <wx/sr_base.h>   // wxColour 定义处（本兼容层没有 wx/colour.h）

#include <functional>

#include "../Core/Theme.h"

namespace chrome {

// 当前淡出系数：1 = 完全不透明，0 = 完全融入页面背景。
float fade_alpha();

// 把 chrome 颜色向「页面背景」混合 fade_alpha() 比例：fade_alpha()==1 时原样返回。
wxColour fade(const ColorRGBA8& c);

// 记一次滚动：开始淡出并重启 500ms 的浮现计时。
void note_scroll();

// 立刻恢复不透明并停掉计时（模式切换/主题切换/清空内容时调用）。
void reset();

// 是否允许淡出（选区 / 文本输入焦点 / 拖动滚动条时不允许）。
bool fade_allowed();

// 菜单栏由壳层持有（不在 g_host 里）：壳层注册一个只重绘自己的回调。
void set_menu_repaint(std::function<void()> fn);

} // namespace chrome
