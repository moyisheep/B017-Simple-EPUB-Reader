#pragma once
#include "WindowBase.h"

#include <functional>

LRESULT HomepageProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

void register_homepage_class();

// M4-B：双击主页打开文件对话框——HomePage 是 SimpleReader 层，不依赖 wx；
// 由 UI 壳（wx_shell）经回调注入（参考 TocPanel::SetOnNavigate 模式）。
using HomepageOpenCb = std::function<void()>;
void homepage_set_open_cb(HomepageOpenCb cb);
// B4：首页伪书迁入主视图后，双击打开回调由 ViewWindow 在首页状态下直接触发。
void homepage_invoke_open_cb();
