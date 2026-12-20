// UiCss.h —— 共享 UI 样式片段（HTML 页面层）。
//
// 设计口径（UI 重设计批 1）：
//   · 三层背景：--sr-bg（窗口/面板）→ --sr-inset（分组/状态栏）→ --sr-card（正文/控件内）
//   · 两级文字：--sr-text / --sr-text2
//   · 单一强调色：--sr-accent 只用于进度、主按钮、选中态；派生色 --sr-accent-soft / --sr-track
//   · 细线分隔：1px var(--sr-border)；圆角统一 6px；禁渐变与阴影
//
// 本文件不引入任何颜色字面量：变量由 HtmlPanel::theme_css() 注入，
// 因此五套预设与自定义主题自动适配。纯标准库、零 wx 依赖。
#pragma once

#include <string>

#include "../Core/Theme.h"

namespace theme { struct ThemeTokens; }

namespace ui_css {

// 主题 CSS 变量的**唯一出口**（设计规范 docs/design/ui-style.md §4.3）。
// 任何 HTML 页面都不得自造 --sr-* 值；新增变量只改这里。
// 变量集合：--sr-bg/-card/-inset/-sunken/-hover/-accent/-accent-soft/-text/
// -text2/-text3/-rule/-rule-strong/-track/-danger/-warning/-success，
// 以及静态字体链 --sr-sans/-serif/-mono（不随主题变化）。
// 旧名 --sr-border 与 --sr-rule 同值保留（既有页面与 base.css 仍在用）；第二批统一切到
// --sr-rule 后删除 --sr-border，在那之前两个名字必须始终同值。
std::string theme_vars(const theme::ThemeTokens& t);

// 基础排版 + 通用类（.sr-page/.sr-h1/.sr-sub/.sr-label/.sr-hairline/.sr-card/
// .sr-inset/.sr-row/.sr-kv/.sr-num/.sr-muted/.sr-btn/.sr-btn-primary/.sr-track/
// .sr-bar/.sr-list/.sr-selected/.sr-section/.sr-stats）。
// HtmlPanel::theme_css() 会自动追加本片段，页面模板直接使用上述类名即可。
// 运行时优先读取 <exe>/ui/base.css（改样式免重编译）；缺失时回退内置副本。
std::string base();

// 两色线性混合：k=0 取 a、k=1 取 b，超出 [0,1] 自动夹紧（控件状态派生色用，§12.1）。
// 纯函数、无 I/O，便于单测；不从任何地方读主题，调用方显式传色。
ColorRGBA8 mix_rgb(const ColorRGBA8& a, const ColorRGBA8& b, float k);

} // namespace ui_css
