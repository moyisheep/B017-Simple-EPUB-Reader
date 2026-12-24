// GotoCommands.height —— Ctrl+G 快速跳转（章号 / 页码 / 百分比）的外壳接线。
//
// 解析在 goto_jump::（纯模型，可无头测试）；这里只做三件事：
//   1. 把输入解析结果摊成候选行交给 GotoBar；
//   2. 把选中的候选落成一次真实导航（章 → nav_go_anchor；页 → spine 或竖排列组；% → jump_to_ratio）；
//   3. 给测试钩子一个可断言的 ASCII 状态行（含「动作真的生效」的证据字段）。
#pragma once

#include <string>

class wxWindow;

void goto_open();    // Ctrl+G / 菜单「跳转…」
void goto_close();   // Esc / 跳转完成 / 失焦
bool goto_is_open();
bool goto_input_focused();   // 键盘焦点真的在输入框上（「焦点能进能出」的断言源）

// 测试钩子用：跳转条窗口本身（离屏采帧取证）。
widgets::Widget* goto_window();

// 测试钩子用：等价于用户键入 / 回车 / 上下键（走同一条刷新与导航路径）。
void goto_set_text(const std::string& utf8);
void goto_submit();
void goto_move(int delta);

// 一行 ASCII 诊断：open/input/cand/sel/spine/pg/total/vertpage/verttotal/ratio/scroll/doc_h/err
std::string goto_state_dump(const char* tag);
