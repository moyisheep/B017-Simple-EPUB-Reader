// AppTheme.cpp — 见 AppTheme.h。
//
// 把所有对全局配置镜像（g_cfg）的写入集中于此层；Core/Theme.cpp 因此不再依赖
// AppSettings 全局，实现 Core → App 的分层解耦。夜间标志口径与渲染旧路径一致：
// 按正文背景 content_bg 的相对亮度推断（深底 → 1）。
#include "AppTheme.h"

extern AppSettings g_cfg;   // 定义见 AppSettings.cpp

namespace app_theme {

namespace {

// 按正文背景相对亮度推断夜间标志（0.299R+0.587G+0.114B < 0.5 → 夜间）。
int night_of(const Color4F& bg)
{
    const float lum = 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b;
    return (lum < 0.5f) ? 1 : 0;
}

} // namespace

bool apply_preset(int preset_id)
{
    if (preset_id < theme::LIGHT || preset_id > theme::CONTRAST) return false;

    const bool changed = theme::apply(preset_id);   // Core：纯 token 刷新
    if (g_cfg.theme_id != preset_id) g_cfg.theme_id = preset_id;
    const auto& bg = theme::current().content_bg;
    g_cfg.night_mode = night_of(bg);
    g_cfg.background_color = bg;
    return changed;
}

bool apply_custom(const theme::ThemeTokens& tokens)
{
    theme::apply_custom(tokens);                    // Core：纯 token 刷新（s_id=-1）
    g_cfg.background_color = tokens.content_bg;
    g_cfg.night_mode = night_of(tokens.content_bg);
    return true;
}

} // namespace app_theme
