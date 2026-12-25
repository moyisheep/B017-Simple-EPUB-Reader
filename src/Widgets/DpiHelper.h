#pragma once
// DpiHelper.h —— DPI 缩放/行高/可见行数三件套的唯一实现。
//
// 重复模式（改前）：HostWidgets.h:263、SettingsWindow.cpp:311、StatsPanel.h:981、
// FontPicker.cpp:133 各自写了一份 DpiS()/RowH()/VisRows()。
#include "Widgets.h"
#include "../Platform/Platform.h"

namespace widgets {

// 控件几何/字号一律纯 DIP：Canvas 内部已把 DIP 映射到物理像素，
// 这里再乘 ui_scale_factor 会二次放大（1.25²）并让 DIP 命中测试错位。
inline double dpi_scale()
{
    return 1.0;
}

// 行高（基准 DIP 行高 × 缩放）
inline int dpi_row_height(int base_dip)
{
    return std::max(1, static_cast<int>(std::lround(base_dip * dpi_scale())));
}

// 客户区可见行数
inline int dpi_visible_rows(int client_h, int base_dip)
{
    return std::max(1, client_h / dpi_row_height(base_dip));
}

// 字号缩放
inline int dpi_font_size(int base_dip)
{
    return std::max(1, static_cast<int>(std::lround(base_dip * dpi_scale())));
}

// 边距缩放
inline int dpi_margin(int base_dip)
{
    return std::max(0, static_cast<int>(std::lround(base_dip * dpi_scale())));
}

} // namespace widgets
