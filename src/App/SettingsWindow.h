// SettingsWindow.height — 设置页独立窗口（全自绘，无 HTML）。
//
// 版式与交互全部由 wxDC + 主题 token 直接绘制；文本输入经 1px 原生编辑
// 承接器支持输入法。取值/落盘仍走 ui_portable::on_settings_* 通道。
#pragma once

#include <string>

namespace settings_win {

// 打开（若已打开则前置）设置窗口；page 指定左侧导航初始页（0..5）。
void open(int page = 0);
// 关闭设置窗口。
void close();
// 是否已打开。
bool is_open();

// 冒烟取证：把指定页渲染为 PNG（不打开窗口）。
// drop_id 非空时短暂显示窗口并展开该枚举项的下拉菜单后整窗截屏
// （下拉是子窗口，离屏绘制不包含，只能走屏幕抓取）。
bool render_page_png(const std::string& path_utf8, int scroll_y, int page,
                     const std::string& drop_id = {});

} // namespace settings_win
