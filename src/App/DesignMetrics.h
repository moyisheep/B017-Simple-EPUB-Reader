// DesignMetrics.height —— 界面设计度量的单一来源（字号阶梯 / 圆角刻度 / 焦点环线宽 / 禁用混合比）。
//
// 为什么单独一个头：字号与圆角常量此前散落在 ~90 个 draw::Font(pt) 与 ~95 个
// Round(..., S(n)) 调用点，同一角色在不同页面各写各的（实测原生字号 17 种、
// 半径 16 种）。2026-12-24 圆桌 Q1/Q2 裁定的刻度收在这里，调用点只引用常量：
// 改一处等于全部一起改。
//
// 口径：字号是 DIP（本仓 GetDPI 恒 96，DIP ≡ CSS px），字体走 draw::FontPx(int)
// 直接设像素大小，不再经 pt×96/72 换算（9.5pt=12.67px 这类余数正是散落的来源）。
#pragma once

namespace design_metrics {

// ---- 字号阶梯（8 档）------------------------------------------------------
// 2026-12-24 Q1 裁定：{10, 12, 13, 14, 16, 20, 24, 30}
inline constexpr int kFontMicro   = 10;  // 角标 / 快捷键
inline constexpr int kFontMeta    = 12;  // 说明 / 元信息 / 状态栏
inline constexpr int kFontBody    = 13;  // 目录行 / 输入 / 正文按钮
inline constexpr int kFontControl = 14;  // 按钮 / 标签页 / 菜单项
inline constexpr int kFontSection = 16;  // 分区标题 / 表头 / 卷头
inline constexpr int kFontTitle   = 20;  // 页面标题
inline constexpr int kFontDisplay = 24;  // 空态标题 / KPI 数值
inline constexpr int kFontHero    = 30;  // 宽窗书名

// ---- 圆角刻度 -------------------------------------------------------------
// Q2 收敛：{0, 3, 4, 6, 8, 12, 胶囊(h÷2)}
inline constexpr int kRadiusNone = 0;
inline constexpr int kRadius3 = 3;    // 当前行底块
inline constexpr int kRadius4 = 4;    // 小控件 / 悬停高亮
inline constexpr int kRadius6 = 6;    // 输入框 / 复选 / 提示带
inline constexpr int kRadius8 = 8;    // 浮层 / 小卡片
inline constexpr int kRadius12 = 12;  // 卡片

// ---- 焦点环 / 禁用态 -------------------------------------------------------
inline constexpr double kFocusRingWidth = 2.0;   // DIP，唯一线宽
inline constexpr float kDisabledMix = 0.40f;     // mix(text_muted, window_bg, 0.40)

} // namespace design_metrics
