#pragma once

// ============================================================================
// C2 主题系统：token 化颜色（报告 05 设计）。
// 一份定义 → COLORREF（GDI/GDI+ 自绘窗口）与 D2D1_COLOR_F（正文渲染）双视图。
// 预设：light / sepia / dark / green / contrast；夜间模式（night_mode）保留为
// theme_id 的旧别名（== dark），旧代码路径零改动继续工作。
// ============================================================================

#ifdef _WIN32
#include <Windows.h>
#include <d2d1.h>
#else
// Linux/macOS：与 AppSettings.h（batch12）同款模式——GDI+/D2D1 用轻量替身
// 占位。替身定义**复用** AppSettings.h 既有实现（COLORREF=unsigned int、
// D2D1::ColorF、Gdiplus::Color），避免两份结构定义在同一 TU 冲突；
// 此处仅补 Theme.cpp 需要的 D2D1_COLOR_F 别名与 Win32 RGB 宏等价物。
// Windows 语义对照：COLORREF = 0x00BBGGRR（RGB 宏按同一位布局合成）。
#include "AppSettings.h"
using D2D1_COLOR_F = D2D1::ColorF;
#ifndef RGB
#define RGB(r, g, b) ((unsigned int)((unsigned char)(r) \
    | ((unsigned int)(unsigned char)(g) << 8) \
    | ((unsigned int)(unsigned char)(b) << 16)))
#endif
#endif

namespace theme {

// token 清单（详见 docs/analysis/05-ui-ux.md C 节）
struct ThemeTokens {
    COLORREF window_bg;        // 窗口/面板背景（TocPanel/StatsPanel/FontPanel/查找条）
    COLORREF text_primary;     // 主文字
    COLORREF text_secondary;   // 次要文字
    COLORREF accent;           // 强调色（替代 #eea566）
    COLORREF border;           // 边框
    COLORREF hover_bg;         // 悬停行
    COLORREF selection_bg;     // 选中行（目录）
    COLORREF scrollbar_track;  // 滚动条底
    COLORREF scrollbar_dot;    // 章节点
    COLORREF scrollbar_active; // 当前章节点
    D2D1_COLOR_F content_bg;   // 正文背景（D2D）
};

// 预设 ID（持久化到 settings.ini [theme] theme_id）
enum Preset : int {
    LIGHT = 0,
    SEPIA = 1,
    DARK  = 2,
    GREEN = 3,
    CONTRAST = 4,
};

// 当前主题（应用启动与切换时由 apply() 刷新）
const ThemeTokens& current();

// 当前主题 ID（AppSettings.theme_id 的镜像）
int id();

// 应用主题：设置 AppSettings::theme_id/night_mode/background_color 并刷新
// 正文与全部自绘窗口（InvalidateRect）。返回是否发生切换。
bool apply(int preset_id);

// 菜单名（显示→主题 子菜单文案键）
const wchar_t* preset_name_key(int preset_id);

} // namespace theme
