// CustomTheme.h — F7：用户自定义三色（背景/前景/强调）→ 完整 ThemeTokens 派生。
//
// 纯数据面，不依赖 wx / 平台头；hex 解析与颜色混合可无头测试。
// 持久化字段在 AppSettings（custom_bg/custom_fg/custom_accent，#rrggbb）。
#pragma once

#include "Theme.h"

#include <string>

namespace custom_theme {

using theme::ThemeTokens;   // theme.h 中定义于 theme 命名空间

// 解析 "#rrggbb" / "rrggbb" / "#rgb"（大小写不敏感）；成功写 8bit RGBA8（A=255）。
// 非法输入返回 false 且不修改 out。
bool parse_hex(const std::string& s, ColorRGBA8& out);

// 三个 hex 主色是否都合法（自定义主题启用前提）。
bool has_colors(const std::string& bg, const std::string& fg, const std::string& accent);

// 由背景/前景/强调三色派生全套 token：
//   主文字=前景；次要文字/边框/悬停/选中/弹窗/状态栏/正文底均按通道混合派生，
//   保证自定义色下 UI 各层仍有可区分的层次。
ThemeTokens build(const ColorRGBA8& bg, const ColorRGBA8& fg, const ColorRGBA8& accent);

// 由三色 hex 字符串构建；任一颜色非法返回 false（out 不被改写）。
// 保持纯字符串入参，避免 Core 反向依赖 AppSettings。
bool build_from_settings(const std::string& bg, const std::string& fg,
                         const std::string& accent, ThemeTokens& out);

} // namespace custom_theme
