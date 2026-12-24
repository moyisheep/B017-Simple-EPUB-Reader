// AppTheme.height — App 层主题适配器（分层解耦）。
//
// 背景（阶段 B）：Core/Theme 原实现直接 extern AppSettings g_cfg 并在 apply 内
// 回写 theme_id/night_mode/background_color，造成 Core → App 的运行时耦合（分层倒置），
// 也使主题核心难以无头测试。现把「纯 token 派生」留在 Core/Theme.cpp，「全局配置
// 镜像回写」收敛到本 App 层适配器，所有 App 调用点经由此处应用主题。
//
// 阶段 E：夜间标志（night_mode）不再由本层回写，其唯一真源为 theme::is_dark()
// （当前 token 的 content_bg 亮度派生）；本层只回写 theme_id / background_color 镜像。
#pragma once

#include "AppSettings.h"
#include "../Core/Theme.h"

namespace app_theme {

// 应用预设主题：刷新 Core token（纯）+ 回写 g_cfg.theme_id/background_color 镜像。
// 非法预设返回 false 且不改动任何状态。返回值是否发生切换（与旧 theme::apply 一致）。
bool apply_preset(int preset_id);

// 应用自定义主题 token：刷新 Core token（纯，s_id 置 -1）+ 回写
// g_cfg.background_color 镜像（theme_id 不变，保持旧语义）。
bool apply_custom(const theme::ThemeTokens& tokens);

} // namespace app_theme
