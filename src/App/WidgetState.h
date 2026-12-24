// WidgetState.height —— 控件状态矩阵的原生端定义（规范 docs/design/ui-style.md §12.1）。
//
// 为什么需要它：hover / pressed / disabled / focus 此前由每个视图自己实现
//（TabStripView、HostWidgets.height 的列表、ScrollBar 各存一个 m_hover、各画各的），
// 同类控件在不同页面观感不一致；本文件把「态 → 颜色」收敛成唯一映射。
//
// 三条硬规则（与规范一致）：
//   ① 换色不换几何：任何态都不改边框宽度与内边距（基线里 hover 把边框 1px→2px，文字横移 1px）。
//   ② 焦点环画在盒子外：focus 只给出 ring 色，由调用方在盒外描一圈，不占布局。
//   ③ pressed 必须比 hover 更深一档，否则按下没有反馈。
//
// 「选中」不是状态：selected 与五态正交（selected + hover 同时成立是常态）。
#pragma once

#include "../Core/Theme.h"

namespace ui_state {

enum class WidgetState : unsigned char {
    normal,
    hover,
    pressed,
    focus,
    disabled,
};

// 控件角色决定「同一态下的具体取色」。新增角色必须先在这里登记，不允许视图自造颜色。
enum class WidgetRole : unsigned char {
    secondary,   // 描边胶囊（.sr-btn）
    primary,     // 墨色实心胶囊（.sr-btn-primary）
    text_action, // 文字动作 / 链接（.sr-link）
    field,       // 输入框（.sr-input）
    row,         // 列表行（.sr-row）
    tab,         // 标签页
};

struct WidgetStyle {
    ColorRGBA8 fill;
    ColorRGBA8 border;
    ColorRGBA8 text;
    ColorRGBA8 focus_ring;   // a == 0 表示该态不画焦点环
    bool draw_border = true; // 文字动作不带边框
};

// 纯函数：给定态、角色与主题，返回该态的四类颜色。不做 I/O、不读全局。
WidgetStyle style_for(WidgetState state, WidgetRole role, const theme::ThemeTokens& t,
                      bool selected = false);

} // namespace ui_state
