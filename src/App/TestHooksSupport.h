// C1：从 HostContract.cpp 机械搬迁的测试钩子模块（纯搬迁，行为不变）。
#include "HostInternal.h"
#include "KeyMap.h"   // SIMP-34：键位表取证钩子按同一张表解析
#include "FlowPlan.h"
#include "HostImageUtil.h"
#include "Draw.h"          // draw::ToU8（IME 钩子回写文本值）
#include "../Book/TextUtil.h"
#include <atomic>   // 状态 dump 的采样序号（只增，让读端能判断是否读到旧文件）
#include "../Platform/Platform.h"   // plat::ui_scale_factor：子窗口采帧按设备像素分配位图
#include "FootnotePopup.h"
#include "ImageViewer.h"   // 插图查看器钩子：合成帧落 PNG / 状态取证
#include "AppTheme.h"
#include "GotoCommands.h"   // Ctrl+G 跳转条：真实输入/回车路径 + 状态断言
#include "SettingsWindow.h"
#include "StatsWindow.h"
#include "MenuBar.h"
#include "../Engine/FootnoteNotes.h"
#include "../Render/SdlBackend.h"   // render::run_text_bench：文本单价分解探针
#include "../Render/SdlFont.h"      // take_glyph_raster_stats：首绘长帧的栅格化分段
#include "PrelayoutTypes.h"        // g_prelaidRequested：在途预排版请求数（首绘归因）
#include "DiagChannel.h"    // SIMP-31：命名空间化诊断通道（与文件钩子并行）
#include "DiagCommands.h"

#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <functional>
#include <thread>
#include "../Widgets/Widgets.h"


// MenuBar.cpp 提供：当前弹层链根/最深层的控件（弹层不进顶层窗口表，
// 测试钩子无法枚举，只能直取）。
// **注意**：MenuBar.cpp 整体不在 ui_portable 命名空间里（文件内只有 uimenu 与匿名
// namespace），所以这个定义是全局符号 —— 声明必须留在全局作用域，否则链接期
// 会去找 ui_portable::uimenu_test_popup 而 LNK2019。
widgets::Widget* uimenu_test_popup(bool deepest);

// SIMP-34 重构：TestHooks.cpp 按区段拆分后，被多个 TU 共用的东西集中声明在这里。
// **只声明，不定义**：6 个采帧/统计助手仍定义在 TestHooks.cpp，定义体一字未改
// （原先在文件内匿名 namespace 里，拆开后需要外部链接供各区段 TU 使用）。

namespace testhooks {

// 合成 SDL 鼠标 / 键盘事件并投递给目标控件（坐标是控件内 DIP）。
void send_mouse(widgets::Widget* t, Uint32 type, int x, int y, bool leftDown = false, int clicks = 1);
void send_key(widgets::Widget* t, SDL_Keycode key, unsigned mods = 0);

} // namespace testhooks

namespace ui_portable {

bool normalize_shot_name(std::string& name);
bool ensure_shot_dir(const std::string& out, std::string& why);
bool shot_written(const std::string& out, std::string& why);
void seg_dump(std::ostream& os, const char* name, const SegStat& s);
void seg_dump_all(std::ostream& os);
bool capture_find_bar_png(const std::string& out);

// poll_test_hooks_body() 的四个连续区段（顺序即原 body 中的顺序）。
void poll_hooks_part1(const std::string& dir);
void poll_hooks_part2(const std::string& dir);
void poll_hooks_part3(const std::string& dir);
void poll_hooks_part4(const std::string& dir);
// SIMP-37 验收：平台级拖选/双击探针（真实 set_flags 链路）。
void poll_platform_sel_probes(const std::string& dir);

} // namespace ui_portable
