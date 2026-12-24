// ChromeMetrics.height —— chrome（菜单条 / 状态栏 / 顶栏标签 / 弹层）的字号与行高 token。
//
// 为什么单独一个头：这些值以前散在各处当魔法数（菜单条 14、状态栏跟系统默认 9pt），
// 结果是同一个窗口里两套 chrome 字号——实测菜单条墨迹高 18 px、状态栏 13 px，
// 菜单带 31 px 而系统 SM_CYMENU 只有 20 px（比系统菜单大 42%）。
// 口径收在这里之后，「chrome 文字多大」只有一个答案。
//
// v4（设计系统 spec §13/§9）：顶栏高 28、下拉项高 30、弹层圆角 8 —— 顶栏与下拉
// 是两种容器（顶栏是 chrome 带，下拉是抬升面），行高不再共用同一个值。
#pragma once

namespace chrome_metrics {

// chrome 文案统一字号（DIP）。与状态栏默认字号（9 pt ≈ 12 DIP）同值，
// 于是菜单条与状态栏在同一个窗口里读起来是一套东西。
// spec §13：菜单栏 12/16 Regular。
inline constexpr int text_dip = 12;

// 菜单栏（顶栏）高（DIP）。spec §13：高 28，底 1 根 border。
inline constexpr int menu_row_dip = 28;

// 下拉/右键弹层的项高（DIP）。spec §9：项高 30。
inline constexpr int popup_row_dip = 30;

// 弹层圆角半径（DIP）。spec §9/§13：圆角 8。菜单栏下拉、右键菜单、悬停浮层
// 三处必须同值同边框：值只在这里定义一次，改一处等于三处一起改。
inline constexpr int popup_corner_dip = 8;

// 弹层的水平内边距与图标列（spec §9：容器水平内边距 12、图标列 16、图标与文字 8）。
inline constexpr int popup_pad_x_dip = 12;
inline constexpr int popup_icon_dip = 16;
inline constexpr int popup_icon_gap_dip = 8;
// 快捷键列固定宽 60、与名称最小间隔 24、字号 11（spec §9）。
inline constexpr int popup_shortcut_dip = 60;
inline constexpr int popup_shortcut_gap_dip = 24;
inline constexpr int popup_shortcut_text_dip = 12;
// 分隔线：高 1、左右内缩 12、上下各 6。
inline constexpr int popup_sep_pad_x_dip = 12;
inline constexpr int popup_sep_pad_y_dip = 6;
// 容器上下内边距（spec §9：上下内边距 6）。
inline constexpr int popup_pad_y_dip = 6;

} // namespace chrome_metrics
