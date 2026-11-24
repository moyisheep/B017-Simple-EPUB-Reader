#pragma once
// ============================================================================
// wx 可移植宿主接口（Linux 壳 / wxGTK 专属实现，__WXMSW__ 下不编入）。
//
// B5：在 B2/B3/B4 既有命令面 + 标签快照存储之上，补齐 Linux 宿主主体交互：
//   主页兜底 / 查找条 / 目录交互 / tooltip 弹层 / 图片窗 / 偏好与统计对话框 /
//   书签命令 / 测试钩子 / 截图通道。实现体见 wx_portable_host.cpp。
// ============================================================================

#if !defined(__WXMSW__)

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class wxWindow;
class wxStatusBar;
class wxMenuBar;

namespace ui_portable {

// 由壳层菜单 / 快捷键调用的宿主命令面（实现体在 cpp 内匿名状态上操作）。

// 创建宿主根面板；返回值供壳层判空。
wxWindow* create_host(wxWindow* parent);

// 既有命令面（B2 起壳层/命令层调用）。
bool open_book(const std::wstring& path);
void layout_host();
void refresh_view();
void apply_theme_and_relayout();
void toggle_toc(bool show);
void scroll_by(int dy);
void page_delta(int delta);
void zoom_delta(float factor);
void zoom_reset();
void font_size_delta(int delta);

// 状态栏接入（B3：帧级 wxStatusBar 由壳层创建后挂入）。
void attach_status_bar(wxStatusBar* sb);

// 菜单栏接入（菜单显隐 / 勾选同步需要引用）。
void attach_menu_bar(wxMenuBar* mb);

// 文件打开对话框（宽路径直传 BookFactory）。
void open_file_dialog();

// 主页兜底（无书时渲染说明页；双击画布等价触发）。
void show_homepage();

// 查找条（#2 控件族随主画布迁移）：章节内文本命中，列表 + 上下跳转。
void open_find_bar();
void close_find_bar();
void find_next(bool forward);

// 偏好设置对话框（#39：Linux 对等接线；TOML 持久化与 Win 壳同源 g_cfg）。
void show_preferences_dialog();

// 阅读统计对话框（#6 框架：只读记录汇总；图表渲染顺延 B6）。
void show_stats_dialog();

// 书签：当前章+偏移落记录；列表标签；按列表下标跳回。
void add_bookmark();
std::vector<std::string> bookmark_labels();
bool jump_bookmark(int index);

// 图片窗（#10：章节已解码图片的 wxDialog + wxBitmap 缩放拖拽）。
void show_image_dialog();

// 截图通道（#39：画布位图落盘到 SR_SETTINGS_DIR）。
void screenshot_to_file();

// 菜单栏显隐（沉浸模式等价物）。
void toggle_menubar();

// 当前是否有书（契约 is_book_loaded 的壳层便利入口）。
bool is_book_loaded();

// 快照标签数 / 当前激活下标（壳层标签循环命令用）。
int tab_count();
int tab_active();

// 书签变更回调：宿主增删书签后通知壳层重建书签菜单。
void set_bookmarks_changed_sink(std::function<void()> sink);

// 测试钩子（#36）：轮询 SR_SETTINGS_DIR 下 sr_test_open/switch/snapshot 请求文件。
void poll_test_hooks();

} // namespace ui_portable

#endif // !__WXMSW__
