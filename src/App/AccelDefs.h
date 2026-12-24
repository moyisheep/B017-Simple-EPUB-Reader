#pragma once
// ============================================================================
// A4-9：可配置快捷键默认表（中性层，不含 wx 类型）。
//
// 动作名即 setting.toml [keys] 键；默认手势供编辑器回填与未覆盖项回退。
// 壳层（wx_main_portable.cpp）按本表构建加速器表；偏好对话框（宿主 TU）
// 仅读写 g_cfg.keys 手势串，冲突检测复用 cmds::parse_gestures。
// 范围限既有命令集，不登记未落地功能。
// SIMP-34：F11 从「菜单栏显隐」改绑「全屏」，菜单栏挪到 Ctrl+M；全屏的平台实现
// 归 SIMP-17（ShowFullScreen 目前是空桩），键位先落在 src/App/KeyMap.height 的阅读作用域。
// ============================================================================

#include <cstddef>
#include "../App/Commands.h"

namespace accel {

struct Def {
    const char* key;        // [keys] 动作名
    const char* def;        // 默认手势串（空 = 默认无快捷键）
    const char* labelKey;   // Lang 文案键（编辑器行标签）
    int         shellId;    // 壳层菜单 ID（IDM_PORT_*）；-1 = 走 cmd
    cmds::Cmd   cmd;        // 语义命令；shellId >= 0 时忽略
};

inline const Def* table()
{
    static const Def defs[] = {
        { "open",         "Ctrl+O",          "dlg.prefs.keys.open",         19001, cmds::Cmd::NightMode },
        { "home",         "F6",              "dlg.prefs.keys.home",         19002, cmds::Cmd::NightMode },
        { "exit",         "Ctrl+Q",          "dlg.prefs.keys.exit",         19003, cmds::Cmd::NightMode },
        { "find",         "Ctrl+F",          "dlg.prefs.keys.find",         19004, cmds::Cmd::NightMode },
        { "find_full",    "Ctrl+Shift+F",    "dlg.prefs.keys.find_full",    19015, cmds::Cmd::NightMode },
        { "tab_next",     "Ctrl+Tab",        "dlg.prefs.keys.tab_next",     19012, cmds::Cmd::NightMode },
        { "tab_prev",     "Ctrl+Shift+Tab",  "dlg.prefs.keys.tab_prev",     19013, cmds::Cmd::NightMode },
        { "tab_close",    "Ctrl+W",          "dlg.prefs.keys.tab_close",    19014, cmds::Cmd::NightMode },
        { "menubar",      "Ctrl+M",          "dlg.prefs.keys.menubar",       -1,   cmds::Cmd::ToggleMenuBar },
        { "reload",       "F5",              "dlg.prefs.keys.reload",        -1,   cmds::Cmd::Reload },
        { "font_bigger",  "Ctrl+=",          "dlg.prefs.keys.font_bigger",   -1,   cmds::Cmd::FontBigger },
        { "font_smaller", "Ctrl+-",          "dlg.prefs.keys.font_smaller",  -1,   cmds::Cmd::FontSmaller },
        { "palette",      "Ctrl+K",          "dlg.prefs.keys.palette",       19016, cmds::Cmd::NightMode },
        { "goto",         "Ctrl+G",          "dlg.prefs.keys.goto",          19021, cmds::Cmd::NightMode },
        { "prefs",        "Ctrl+,",          "dlg.prefs.keys.prefs",         19007, cmds::Cmd::NightMode },
        { "toc",          "Ctrl+B",          "dlg.prefs.keys.toc",           5121, cmds::Cmd::ToggleToc },
        { "statusbar",    "Ctrl+J",          "dlg.prefs.keys.statusbar",     5122, cmds::Cmd::ToggleStatusBar },
        { "image",        "Ctrl+I",          "dlg.prefs.keys.image",         19005, cmds::Cmd::NightMode },
        { "paged",        "Ctrl+P",          "dlg.prefs.keys.paged",          -1,   cmds::Cmd::ViewPaged },
        { "autoscroll_toggle", "F8",             "dlg.prefs.keys.autoscroll_toggle", -1, cmds::Cmd::AutoscrollToggle },
        { "autoscroll_faster", "Ctrl+Alt+Down",  "dlg.prefs.keys.autoscroll_faster", -1, cmds::Cmd::AutoscrollFaster },
        { "autoscroll_slower", "Ctrl+Alt+Up",    "dlg.prefs.keys.autoscroll_slower", -1, cmds::Cmd::AutoscrollSlower },
        // SIMP-9：正文链接返回上一位置（Alt+Left，与浏览器同手势）。
        { "nav_back",     "Alt+Left",        "dlg.prefs.keys.nav_back",      -1,   cmds::Cmd::NavBack },
    };
    return defs;
}

inline std::size_t count()
{
    // 与上表条目数保持一致。
    return 22;
}

} // namespace accel
