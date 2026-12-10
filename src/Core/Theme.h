#pragma once

// ============================================================================
// C2 主题系统：token 化颜色（报告 05 设计）。
// 一份定义 → ColorRGBA8（UI 面板色）与 Color4F（正文渲染）双视图。
// 预设：light / sepia / dark / green / contrast；夜间模式（night_mode）保留为
// theme_id 的旧别名（== dark），旧代码路径零改动继续工作。
// ============================================================================

#include "../App/AppSettings.h"   // Color4F / ColorRGBA8（双平台同源）

namespace theme {

// token 清单（详见 docs/analysis/05-ui-ux.md C 节）
// B1：面板视图色收口为可移植 ColorRGBA8（A,R,G,B 序）；消费点在使用处转
// 中性 UI 类型，头文件不依赖任何平台头文件。
struct ThemeTokens {
    ColorRGBA8 window_bg;        // 窗口/面板背景（TocPanel/StatsPanel/FontPanel/查找条）
    ColorRGBA8 text_primary;     // 主文字
    ColorRGBA8 text_secondary;   // 次要文字
    ColorRGBA8 accent;           // 强调色（替代 #eea566）
    ColorRGBA8 border;           // 边框
    ColorRGBA8 hover_bg;         // 悬停行
    ColorRGBA8 selection_bg;     // 选中行（目录；运行期由 derive_surface_tokens 覆盖为 accent_soft）
    // 文档区滚动条为 wx 原生标准件，平台绘制、随 Appearance 亮暗适配，不占主题 token。
    // v2：查找浮层样式（右上角弹出；背景/常态描边/聚焦描边，聚焦取 accent 变体）。
    ColorRGBA8 find_popup_bg;
    ColorRGBA8 find_popup_border;
    ColorRGBA8 find_popup_focus;
    // v2：状态栏底色（第三层面板：介于窗口层与正文层之间）；文字两级沿用
    // text_primary（章节/主字段）与 text_secondary（右侧排版元信息）。
    ColorRGBA8 status_bg;
    Color4F content_bg;        // 正文背景（可移植渲染色）
    // UI 重设计批 1：派生面色（由 derive_surface_tokens 按 window_bg/accent/
    // text_primary 计算，五套预设与自定义主题口径一致，不需各自手写）。
    ColorRGBA8 accent_soft;    // 选中行淡底 = mix(window_bg, accent, 0.14)
    ColorRGBA8 track_bg;       // 进度轨/未选中指示 = mix(window_bg, text_primary, 0.10)
};

// 填充派生 token（accent_soft / track_bg）。预设与自定义主题统一走此函数，
// 保证「单一强调色 + 细轨」在各主题下的一致性。
void derive_surface_tokens(ThemeTokens& t);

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
// 正文与全部面板（触发重绘）。返回是否发生切换。
bool apply(int preset_id);

// F7：应用自定义主题 token（custom_theme 派生）。s_id 置 -1 表示当前为自定义；
// 同步 g_cfg.background_color 与 night_mode（按背景亮度推断，供渲染旧路径使用）。
bool apply_custom(const ThemeTokens& tokens);

// 菜单名（显示→主题 子菜单文案键）
const char* preset_name_key(int preset_id);

} // namespace theme
