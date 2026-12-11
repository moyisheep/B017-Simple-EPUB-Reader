// Panels.h — 宿主合成页（HTML）入口声明。
//
// 说明：定义在 Panels.cpp（ui_portable 命名空间）。这里只为「不想拉入整个
// HostInternal.h」的独立 TU（如设置窗口 SettingsWindow.cpp）提供轻量声明，
// 避免重头文件扩散编译依赖。
#pragma once

#include <string>

namespace ui_portable {

// 设置页（宿主合成页，HTML 渲染；左侧导航分页）。
std::string compose_settings_html(int page = 0);

} // namespace ui_portable