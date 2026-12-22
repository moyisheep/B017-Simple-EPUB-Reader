// ChromeMetrics.h —— chrome（菜单条 / 状态栏 / 顶栏标签）的字号与行高 token。
//
// 为什么单独一个头：这些值以前散在各处当魔法数（菜单条 14、状态栏跟系统默认 9pt），
// 结果是同一个窗口里两套 chrome 字号——实测菜单条墨迹高 18 px、状态栏 13 px，
// 菜单带 31 px 而系统 SM_CYMENU 只有 20 px（比系统菜单大 42%）。
// 口径收在这里之后，「chrome 文字多大」只有一个答案。
#pragma once

namespace chrome_metrics {

// chrome 文案统一字号（DIP）。与状态栏默认字号（9 pt ≈ 12 DIP）同值，
// 于是菜单条与状态栏在同一个窗口里读起来是一套东西。
inline constexpr int text_dip = 12;

// 菜单条行高（DIP）：字号收到 12 后，行高连带收窄到 22，贴近系统菜单带（20–24 px 量级），
// 不再按 14 字号撑到 24 以上。
inline constexpr int menu_row_dip = 22;

// 弹层圆角半径（DIP）。菜单栏下拉、右键菜单、悬停浮层三处必须同值同边框：
// 值只在这里定义一次，改一处等于三处一起改（否则三处会各写一个 6 然后慢慢漂）。
inline constexpr int popup_corner_dip = 6;

} // namespace chrome_metrics
