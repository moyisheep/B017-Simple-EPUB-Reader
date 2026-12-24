// ============================================================================
// SIMP-34：单一来源键位表实现（零 wx 依赖，见 KeyMap.height 的分工说明）。
//
// 表里刻意不放的东西：accel::table() 已经绑过的全局手势（Ctrl+O/F/=/−/0、
// Ctrl+B/J/W/K/G/,、F5/F6/F8、Ctrl+Tab…）。同一个手势出现在两处会让一次按键
// 走两条路，症状是「按一下切换两下」——这类事故在本仓出现过，别再引入。
// ============================================================================

#include "KeyMap.h"

namespace keymap {

namespace {

cmds::KeyGesture g_(int key, bool ctrl = false, bool shift = false, bool alt = false)
{
    cmds::KeyGesture g;
    g.key = key;
    g.ctrl = ctrl;
    g.shift = shift;
    g.alt = alt;
    return g;
}

} // namespace

const std::vector<Binding>& table()
{
    // 逐条登记：手势 / 动作 / 命令 / 动作名。
    // 顺序不影响解析（解析是精确匹配），但读起来按「导航 → 定位 → 搜索 → 其它」排。
    static const std::vector<Binding> defs = {
        // — Esc：唯一入口。链的优先级写在 HostContract 的 esc 链里：
        //   弹层/菜单 → 选区 → 全屏 → 否则不做事（绝不退出应用）。
        { Scope::Reading, g_(cmds::Key_Escape), Action::Dismiss, false, cmds::Cmd::Reload, "dismiss" },

        // — 翻页：PgDn/PgUp 与 Space/Shift+Space 同义。
        { Scope::Reading, g_(cmds::Key_PageDown), Action::PageNext, false, cmds::Cmd::Reload, "page_next" },
        { Scope::Reading, g_(cmds::Key_PageUp),   Action::PagePrev, false, cmds::Cmd::Reload, "page_prev" },
        { Scope::Reading, g_(' '),                Action::PageNext, false, cmds::Cmd::Reload, "page_next" },
        { Scope::Reading, g_(' ', false, true),   Action::PagePrev, false, cmds::Cmd::Reload, "page_prev" },

        // — 滚行（竖排时方向语义在派发处按书写模式翻转）。
        { Scope::Reading, g_(cmds::Key_Down),  Action::LineDown,  false, cmds::Cmd::Reload, "line_down" },
        { Scope::Reading, g_(cmds::Key_Up),    Action::LineUp,    false, cmds::Cmd::Reload, "line_up" },
        { Scope::Reading, g_(cmds::Key_Left),  Action::LineLeft,  false, cmds::Cmd::Reload, "line_left" },
        { Scope::Reading, g_(cmds::Key_Right), Action::LineRight, false, cmds::Cmd::Reload, "line_right" },

        // — 文档首尾：Home/End 按模式（分页=章首/章末，连续=全书首/全书末）；
        //   Ctrl+Home/Ctrl+End 两模式都直达全书首/全书末（reading-view-plan §二.2）。
        { Scope::Reading, g_(cmds::Key_Home),               Action::DocTop,         false, cmds::Cmd::Reload, "doc_top" },
        { Scope::Reading, g_(cmds::Key_End),                Action::DocBottom,      false, cmds::Cmd::Reload, "doc_bottom" },
        { Scope::Reading, g_(cmds::Key_Home, true),         Action::DocTopGlobal,   false, cmds::Cmd::Reload, "doc_top_global" },
        { Scope::Reading, g_(cmds::Key_End, true),          Action::DocBottomGlobal, false, cmds::Cmd::Reload, "doc_bottom_global" },

        // — 行距三档循环：Ctrl+Shift+= / Ctrl+Shift+-（1.2 / 1.7 / 2.2）。
        { Scope::Reading, g_('=', true, true),  Action::LineSpacingNext, false, cmds::Cmd::Reload, "line_spacing_next" },
        { Scope::Reading, g_('+', true, true),  Action::LineSpacingNext, false, cmds::Cmd::Reload, "line_spacing_next" },
        { Scope::Reading, g_('-', true, true),  Action::LineSpacingPrev, false, cmds::Cmd::Reload, "line_spacing_prev" },
        { Scope::Reading, g_('_', true, true),  Action::LineSpacingPrev, false, cmds::Cmd::Reload, "line_spacing_prev" },

        // — 搜索跳转：F3/Shift+F3 与 n/N（无修饰）同义。
        { Scope::Reading, g_(cmds::Key_F3),              Action::FindNext, false, cmds::Cmd::Reload, "find_next" },
        { Scope::Reading, g_(cmds::Key_F3, false, true), Action::FindPrev, false, cmds::Cmd::Reload, "find_prev" },
        { Scope::Reading, g_('N'),                       Action::FindNext, false, cmds::Cmd::Reload, "find_next" },
        { Scope::Reading, g_('N', false, true),          Action::FindPrev, false, cmds::Cmd::Reload, "find_prev" },

        // — 复制当前选区。
        { Scope::Reading, g_('C', true),            Action::CopySelection, false, cmds::Cmd::Reload, "copy_selection" },
        { Scope::Reading, g_(cmds::Key_Insert, true), Action::CopySelection, false, cmds::Cmd::Reload, "copy_selection" },

        // — 全屏：F11（菜单栏显隐已从 F11 改绑 Ctrl+M，见 AccelDefs.height）。
        //   临时桥：平台实现归 SIMP-17，它的 cmds::Cmd::ToggleFullScreen 落地后这条
        //   改成 RunCommand（见 KeyMap.height 的说明）。
        { Scope::Reading, g_(cmds::Key_F11), Action::ToggleFullscreen, false, cmds::Cmd::Reload, "toggle_fullscreen" },

        // — 主题循环：Ctrl+T（设计系统 v2 裁决，右键菜单「切换主题」同一命令）。
        { Scope::Reading, g_('T', true), Action::RunCommand, true, cmds::Cmd::ThemeCycle, "theme_cycle" },

        // — 目录显隐：Tab（Ctrl+B 走 accel 表，两处落到同一条命令体）。
        //   菜单栏(Ctrl+M)与状态栏(Ctrl+J)只由 accel 表绑定，这里刻意不重复登记。
        { Scope::Reading, g_(cmds::Key_Tab), Action::RunCommand, true, cmds::Cmd::ToggleToc, "toggle_toc" },
    };
    return defs;
}

const Binding* resolve(Scope scope, const cmds::KeyGesture& g)
{
    const std::vector<Binding>& t = table();
    for (const Binding& b : t) {
        if (b.scope != scope) continue;
        if (b.gesture.key != g.key) continue;
        if (b.gesture.ctrl != g.ctrl) continue;
        if (b.gesture.shift != g.shift) continue;
        if (b.gesture.alt != g.alt) continue;
        return &b;
    }
    return nullptr;
}

const char* action_id(Action a)
{
    switch (a) {
    case Action::None:             return "none";
    case Action::Dismiss:          return "dismiss";
    case Action::PageNext:         return "page_next";
    case Action::PagePrev:         return "page_prev";
    case Action::LineUp:           return "line_up";
    case Action::LineDown:         return "line_down";
    case Action::LineLeft:         return "line_left";
    case Action::LineRight:        return "line_right";
    case Action::DocTop:           return "doc_top";
    case Action::DocBottom:        return "doc_bottom";
    case Action::DocTopGlobal:     return "doc_top_global";
    case Action::DocBottomGlobal:  return "doc_bottom_global";
    case Action::LineSpacingNext:  return "line_spacing_next";
    case Action::LineSpacingPrev:  return "line_spacing_prev";
    case Action::FindNext:         return "find_next";
    case Action::FindPrev:         return "find_prev";
    case Action::CopySelection:    return "copy_selection";
    case Action::ToggleFullscreen: return "toggle_fullscreen";
    case Action::RunCommand:       return "run_command";
    }
    return "unknown";
}

bool self_check(std::string* err)
{
    const std::vector<Binding>& t = table();
    auto fail = [&](const std::string& why) {
        if (err) *err = why;
        return false;
    };

    if (t.empty()) return fail("empty table");

    // ① 每个动作至少一条绑定（RunCommand 不算，它的语义由 cmd 决定）。
    static const Action kAll[] = {
        Action::Dismiss, Action::PageNext, Action::PagePrev,
        Action::LineUp, Action::LineDown, Action::LineLeft, Action::LineRight,
        Action::DocTop, Action::DocBottom, Action::DocTopGlobal, Action::DocBottomGlobal,
        Action::LineSpacingNext, Action::LineSpacingPrev,
        Action::FindNext, Action::FindPrev,
        Action::CopySelection, Action::ToggleFullscreen,
    };
    for (Action a : kAll) {
        bool found = false;
        for (const Binding& b : t) {
            if (b.action == a) { found = true; break; }
        }
        if (!found) return fail(std::string("action has no binding: ") + action_id(a));
    }

    // ② 同一作用域内不允许重复手势；④ RunCommand 必须带 cmd。
    for (std::size_t i = 0; i < t.size(); ++i) {
        const Binding& b = t[i];
        if (b.action == Action::None) return fail("binding with Action::None");
        if (b.action == Action::RunCommand && !b.has_cmd) {
            return fail(std::string("RunCommand binding without cmd: ") + b.id);
        }
        if (b.action != Action::RunCommand && b.has_cmd) {
            return fail(std::string("non-command binding carries cmd: ") + b.id);
        }
        for (std::size_t j = i + 1; j < t.size(); ++j) {
            const Binding& o = t[j];
            if (o.scope != b.scope) continue;
            if (o.gesture.key == b.gesture.key && o.gesture.ctrl == b.gesture.ctrl &&
                o.gesture.shift == b.gesture.shift && o.gesture.alt == b.gesture.alt) {
                return fail(std::string("duplicate gesture: ") + b.id + " / " + o.id);
            }
        }
    }

    // ③ 每条绑定都能被 resolve() 找回（防止表与解析器脱节）。
    for (const Binding& b : t) {
        const Binding* back = resolve(b.scope, b.gesture);
        if (!back) return fail(std::string("unresolvable binding: ") + b.id);
        if (back->action != b.action || back->id != b.id) {
            return fail(std::string("resolve() returned a different binding for: ") + b.id);
        }
    }
    return true;
}

} // namespace keymap
