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

namespace ui_css {

// 基础排版 + 通用类（.sr-page/.sr-h1/.sr-sub/.sr-label/.sr-hairline/.sr-card/
// .sr-inset/.sr-row/.sr-kv/.sr-num/.sr-muted/.sr-btn/.sr-btn-primary/.sr-track/
// .sr-bar/.sr-list/.sr-selected/.sr-section/.sr-stats）。
// HtmlPanel::theme_css() 会自动追加本片段，页面模板直接使用上述类名即可。
// 运行时优先读取 <exe>/ui/base.css（改样式免重编译）；缺失时回退内置副本。
std::string base();

// 页面级样式：运行时读取 <exe>/ui/<name>.css；缺失返回空串。
// 改 settings/stats 的排版只需编辑 assets/ui 下的文件并重新部署。
std::string page(const std::string& name);

} // namespace ui_css
