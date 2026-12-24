// AppTheme.cpp — 见 AppTheme.height。
//
// 把所有对全局配置镜像（g_cfg）的写入集中于此层；Core/Theme.cpp 因此不再依赖
// AppSettings 全局，实现 Core → App 的分层解耦。夜间标志不再回写：其唯一真源为
// theme::is_dark()（由当前 token 的 content_bg 亮度派生）。
#include "AppTheme.h"

extern AppSettings g_cfg;   // 定义见 AppSettings.cpp

namespace app_theme {

bool apply_preset(int preset_id)
{
    if (preset_id < theme::LIGHT || preset_id > theme::CONTRAST) return false;

    const bool changed = theme::apply(preset_id);   // Core：纯 token 刷新
    if (g_cfg.theme_id != preset_id) g_cfg.theme_id = preset_id;
    g_cfg.background_color = theme::current().content_bg;   // 渲染旧路径背景镜像
    return changed;
}

bool apply_custom(const theme::ThemeTokens& tokens)
{
    theme::apply_custom(tokens);                    // Core：纯 token 刷新（s_id=-1）
    g_cfg.background_color = tokens.content_bg;
    return true;
}

} // namespace app_theme
