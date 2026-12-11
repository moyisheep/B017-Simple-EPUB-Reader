// SettingsWindow.h — 设置页独立窗口（HtmlPanel 渲染 HTML + 表单交互）。
//
// 方案 A + HTML：设置页以独立 wxFrame + HtmlPanel 呈现，主题/风格与主页一致，
// 表单用 litehtml 真控件；点击经 HtmlPanel 表单回调写回 g_cfg 并刷新。
#pragma once

namespace settings_win {

// 打开（若已打开则前置）设置窗口；page 指定左侧导航初始页（0..5）。
void open(int page = 0);
// 关闭设置窗口。
void close();
// 是否已打开。
bool is_open();

} // namespace settings_win
