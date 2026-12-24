#pragma once
// ============================================================================
// SIMP-34：单一来源键位表（动作枚举 + 绑定 + 作用域），零 wx 依赖。
//
// 为什么有这张表：阅读画布的按键原先散在事件处理器里写成一串 if (key == ...)，
// 加一个键要改三处、判断 Esc 该做什么只能在代码里从头读一遍。现在键位只在
// keymap::table() 里出现一次，事件处理器只做「手势 → 动作 → 派发」。
//
// 与既有 accel::table() 的分工（两套不是两个真源，是两个作用域）：
//   accel::Def  = 用户可在设置里重绑的壳层手势（对应 cmds::Cmd 菜单命令）；
//   keymap      = 阅读作用域内的固定手势（翻页/滚行/Esc 链/全屏/Tab 目录/
//                 F3 与 n 的搜索跳转/复制）。
// keymap 里凡是「壳层已有命令」的动作（目录、菜单栏、状态栏）一律以 RunCommand
// 形式落到 cmds::execute()，不另写一份实现——本表**不携带任何实现**，只做
// 「键 → 动作」映射，将来要合并成一张物理表时只是搬数据。
// 唯一的例外是 ToggleFullscreen：平台层能力由 SIMP-17 负责，它那笔
// cmds::Cmd::ToggleFullScreen 落进集成后，这条改成 RunCommand 即可（届时删掉
// HostContract 里的临时桥，不要在两边各留一份切全屏的实现）。
// 只有阅读导航（翻页/滚行/文档首尾）是画布独占语义，命令面板里也不列出。
//
// 解析顺序（**以本文件为准**；人翻的副本在 docs/keymap-resolution.md，
// 但 docs/ 与 scripts/ 按发布策略不入版本库，clone 下来只有本头文件）：
//   1) 一次按键先问 keymap 阅读作用域；
//   2) 命中即吞（win 层不再传递），除非绑定显式声明 pass_through（今天没有）；
//   3) 未命中才轮到 accel 加速器表（进而 cmds::execute）；
//   4) 两张表都不认领 → e.Skip()，交给焦点控件（输入框/对话框）。
// 硬约束：两张表的键组合**交集必须为空**，由 tests/unit/test_keymap.cpp 的
// 「accel 与 keymap 无重复绑定」用例守（冲突会打印键组合与两边动作 id）。
// 交叉重叠刻意避免：accel 里已绑的全局手势不再在 keymap 重复登记（否则一次按键
// 会走两条路），唯一例外是本来就要换绑的 F11 —— 它已从 accel 的 menubar 挪到
// keymap 的全屏，menubar 改绑 Ctrl+M。
// ============================================================================

#include <cstddef>
#include <string>
#include <vector>

#include "Commands.h"

namespace keymap {

// 作用域：同一个手势在不同作用域可以是不同动作。今天只有阅读画布一层
// （弹层/菜单在自己的窗口类里吃键），留枚举是为了让「哪个作用域」永远显式。
enum class Scope {
    Reading = 0,
};

// 动作：阅读画布上可能发生的语义动作。RunCommand 表示「转交 cmds::execute()」。
enum class Action {
    None = 0,
    Dismiss,          // Esc：走优先级链（见 esc 链文档）
    PageNext,
    PagePrev,
    LineUp,
    LineDown,
    LineLeft,
    LineRight,
    DocTop,
    DocBottom,
    DocTopGlobal,      // Ctrl+Home：全书首（两模式都生效）
    DocBottomGlobal,   // Ctrl+End：全书末（两模式都生效）
    LineSpacingNext,   // Ctrl+Shift+=：行距三档 +1
    LineSpacingPrev,   // Ctrl+Shift+-：行距三档 -1
    FindNext,
    FindPrev,
    CopySelection,
    ToggleFullscreen,   // F11。**临时桥**：等 SIMP-17 的 cmds::Cmd::ToggleFullScreen
                        // （其 3296d278）落进集成后，这条改成 RunCommand 指向该命令。
    RunCommand,
};

struct Binding {
    Scope scope = Scope::Reading;
    cmds::KeyGesture gesture;
    Action action = Action::None;
    bool has_cmd = false;
    cmds::Cmd cmd = cmds::Cmd::Reload;   // has_cmd 为 false 时无意义
    const char* id = "";                 // 动作名（自检/日志用）
};

// 唯一的键位表。
const std::vector<Binding>& table();

// 手势 → 绑定；无匹配返回 nullptr。
const Binding* resolve(Scope scope, const cmds::KeyGesture& g);

// 动作 → 稳定名字（日志与测试断言用）。
const char* action_id(Action a);

// 自检：① 每个动作至少一条绑定 ② 同一作用域内无重复手势
// ③ 每条绑定都能被 resolve() 找回 ④ RunCommand 类绑定必须带 cmd。
// 通过返回 true；失败时把原因写进 err（可空）。
bool self_check(std::string* err);

} // namespace keymap
