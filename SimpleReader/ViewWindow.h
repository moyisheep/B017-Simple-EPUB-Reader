#pragma once

#include "WindowBase.h"

// F2.2：搜索跳转高亮矩形补绘定时器 ID（RenderHost.cpp 与 ViewWindow.cpp 共用；
// present 尾部才计算 m_sel_rects，当帧已换页，需下一帧补绘）
constexpr UINT_PTR SR_FIND_HL_TIMER = 0x5A5B;

LRESULT ViewWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

// F2.2：查找条开关（wx 壳层 Ctrl+F 入口——焦点在 wx 窗口时 CHAR_HOOK 调用）
void view_toggle_find_bar();

// ui-spec §2.1：主题切换后强制刷新查找条 popup（背景/边框/自绘控件走 token）
void view_invalidate_find_bar();

void redraw_func(const litehtml::position& redraw_boxes);

void register_view_class();
