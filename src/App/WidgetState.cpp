// WidgetState.cpp —— 控件状态 → 颜色映射实现（见 WidgetState.height 与规范 §12.1）。
#include "WidgetState.h"

#include "../Core/Theme.h"   // theme::mix_rgb：派生色唯一来源
#include "DesignMetrics.h"

namespace ui_state {

namespace {

const ColorRGBA8 kNoRing{ 0, 0, 0, 0 };

} // namespace

WidgetStyle style_for(WidgetState state, WidgetRole role, const theme::ThemeTokens& t,
                      bool selected)
{
    WidgetStyle s;
    s.fill = t.window_bg;
    s.border = t.border_control;
    s.text = t.text_secondary;
    s.focus_ring = kNoRing;
    s.draw_border = true;

    const ColorRGBA8 press = theme::mix_rgb(t.window_bg, t.text_primary, 0.06f);
    const ColorRGBA8 disabled_text = theme::mix_rgb(t.text_muted, t.window_bg, design_metrics::kDisabledMix);

    switch (role) {
    case WidgetRole::primary:
        s.fill = t.accent;
        s.border = t.accent;
        s.text = t.window_bg;
        break;
    case WidgetRole::text_action:
        s.fill = t.window_bg;
        s.border = t.border_control;
        s.text = t.text_secondary;
        s.draw_border = false;
        break;
    case WidgetRole::field:
    case WidgetRole::row:
        s.text = t.text_primary;
        break;
    case WidgetRole::tab:
        s.fill = t.window_bg;
        s.border = t.border;
        s.text = selected ? t.text_primary : t.text_secondary;
        break;
    case WidgetRole::secondary:
    default:
        break;
    }

    switch (state) {
    case WidgetState::hover:
        if (role == WidgetRole::primary) {
            s.fill = t.text_primary;
            s.border = t.text_primary;
            s.text = t.window_bg;
        } else {
            s.fill = t.hover_bg;
            s.border = t.text_muted;
            s.text = t.text_primary;
        }
        break;
    case WidgetState::pressed:
        if (role == WidgetRole::primary) {
            s.fill = t.text_secondary;
            s.border = t.text_secondary;
            s.text = t.window_bg;
        } else {
            s.fill = press;
            s.border = t.text_muted;
            s.text = t.text_primary;
        }
        break;
    case WidgetState::focus:
        // 焦点只加环，不动其余颜色（换色不换几何，也不换观感层级）。
        s.focus_ring = t.focus_ring;
        s.focus_ring.a = 255;
        break;
    case WidgetState::disabled:
        s.fill = (role == WidgetRole::primary) ? t.status_bg : t.window_bg;
        s.border = (role == WidgetRole::primary) ? t.border : t.border;
        s.text = disabled_text;
        break;
    case WidgetState::normal:
    default:
        break;
    }

    if (selected && state != WidgetState::disabled) {
        if (role == WidgetRole::tab) s.text = t.text_primary;
    }
    return s;
}

} // namespace ui_state
