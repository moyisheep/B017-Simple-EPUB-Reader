#pragma once
// SIMP-34 重构：HostInput.cpp 里被 HostContract.cpp 其它块用到的符号。
//
// 为什么单独一个头而不是写进 HostInternal.h：HostInternal.h 被 app_wx 几乎所有 TU
// 包含，往里面加 include（本头需要 KeyMap.h 的 keymap::Action / cmds::KeyGesture）
// 会把重编面扩大到全目标。拆分类重构的目标之一是**缩小耦合**，所以这里用专用小头，
// 只被 HostContract.cpp 包含。
//
// **只放声明**：定义都在 HostInput.cpp，块内文本除链接性外一字未改。

#include "Commands.h"
#include "KeyMap.h"

class wxKeyEvent;

namespace ui_portable {

bool repeat_owns_action(keymap::Action a);
void repeat_begin(keymap::Action a);
bool repeat_stop_if(keymap::Action a);
bool dispatch_reading_action(keymap::Action a);
cmds::KeyGesture reading_gesture(const wxKeyEvent& e);

} // namespace ui_portable
