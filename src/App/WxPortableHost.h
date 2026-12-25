#pragma once
// ============================================================================
// wx 可移植宿主接口（双平台唯一中性宿主：Windows wxMSW / Linux wxGTK3 同源）。
//
// B6：本宿主提为双平台唯一 UI 壳；实现体见 wx_portable_host.cpp。
// 交互面：主页兜底 / 查找浮层 / 目录交互 / tooltip 弹层 / 图片窗 / 偏好与统计
// 对话框 / 测试钩子 / 截图通道。未落地旧功能在入口菜单标禁用态。
// ============================================================================

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../App/PaletteCatalog.h"

#include "../Widgets/Widgets.h"
#include "../Widgets/Menu.h"

namespace ui_portable {

// 由壳层菜单 / 快捷键调用的宿主命令面（实现体在 cpp 内匿名状态上操作）。

// 创建宿主根面板；返回值供壳层判空。
widgets::Widget* create_host(widgets::Widget* parent);

// 既有命令面（B2 起壳层/命令层调用）。路径为 UTF-8 窄串；wx 边缘调用方自行转换。
bool open_book(const std::string& path);
void layout_host();
void refresh_view();
void apply_theme_and_relayout();
// 主题切换统一提交口：壳层 wx 应用外观同步 + 宿主全量重绘（唯一入口）。
// 所有主题切换路径（菜单/夜间、偏好、自定义、跟随系统轮询）均应经此提交。
void commit_theme_change();
void toggle_toc(bool show);
// 目录联动刷新：首页/无书收起，有书按开关显隐（壳层开关命令回调走此入口）。
void refresh_toc_visibility();
void scroll_by(int dy);
// B 平滑滚动：滚轮入口。开关开启时启动/续接趋近动画，否则等价 scroll_by。
void smooth_scroll_wheel(int dy_px);
void page_delta(int delta);
void zoom_delta(float factor);
void sync_nav();
void zoom_reset();
void font_size_delta(int delta);

// 状态栏接入（v2：状态栏行为宿主根面板底部一行自建；壳层不再创建原生 wxStatusBar）。
void attach_status_bar();
void set_frame_rate_monitoring(bool enabled);
// 按主开关与字段勾选聚合结果显隐状态栏（全字段关闭时整行隐藏）。
void apply_status_visibility();
// 状态栏瞬时消息（加载/报错/导出回执等，UTF-8）。
void status_text(const std::string& utf8);

// 菜单栏接入（菜单显隐 / 勾选同步需要引用）。
void attach_menu_bar(widgets::MenuBar* mb);
// 菜单栏显隐落点（自绘顶栏：壳层注册；未注册时回退原生 wxMenuBar::Show）。
void attach_menu_visibility_sink(std::function<void(bool)> fn);
// 按 g_cfg.displayMenuBar 应用到菜单栏（设置页勾选 / 命令切换统一入口）。
void apply_menu_visibility(bool show);
// 全屏：平台层真切（失败回退去边框+最大化）。全屏期间 chrome（菜单栏/状态栏）
// 一律不显示，退出后按 g_cfg 里用户自己的设置复原——全屏是瞬时态，不写设置。
void toggle_fullscreen(widgets::Widget* frame);
// 当前是否处于全屏（供启动时恢复全屏后抑制 chrome）。
extern bool g_fullscreen_mode;
void set_fullscreen_mode(bool on);

// 文件打开对话框（UTF-8 路径直传 BookFactory）。
void open_file_dialog();

// 主页兜底（无书时渲染说明页；双击画布等价触发）。
void show_homepage();
// SIMP-72：启动即有目标（argv/拖放/恢复会话）时不画首页首帧——首帧画 window_bg +
// 一行「正在打开」；bookName 为已知书名（空 = 未知，如续读最近一本）。反臂开关
// SR_STARTUP_HOME_OLD=1 保留旧路径（首页首帧）。目标落空时调用 startup_open_cancel。
void startup_open_begin(const std::string& bookName);
void startup_open_cancel();
// 设置页（独立窗口，HtmlPanel 渲染 HTML）打开/关闭（sr://prefs、sr://prefs/close）。
void show_settings();
void close_settings();
// 设置项变更效果位（on_settings_* 返回值）：
//   0        仅落盘/轻量动作，主视图无需重排，最多重绘一帧
//   1        需要整章重排（字号/版宽/CSS 等影响排版的项）
//   2        主题已切换（关闭设置窗时统一提交）
constexpr int kSetEffectRelayout = 1;
constexpr int kSetEffectTheme = 2;
constexpr int kSetEffectRepaint = 4;   // 只重绘：设置只影响绘制（如中西文间隙）

// 设置项变更（只写回 g_cfg + 轻量即时动作，不重排主视图；返回效果位）。
int on_settings_control_change(const std::string& id, bool on);
// 设置页文本项变更（字号/行距）：解析后写回；返回 -1 未变/无效，否则效果位。
int on_settings_text_change(const std::string& id, const std::string& text);
// SIMP-29：本书使用自定义设置（全局默认 + 书内覆盖两层）。
// 无书时 reading_book_custom() 恒 false、set 调用留痕（stderr）后空转。
bool reading_book_custom();
void reading_set_book_custom(bool on);
// 设置窗口关闭时统一应用（一次重排；themeChanged 走完整主题提交）。
void apply_settings_pending(bool themeChanged);
// 阅读区可用宽（DIP，扣除目录栏）：设置页判断「版心放不下」用。
int settings_reading_avail_width();
// 设置页枚举项循环（主题模式/默认布局/版心模式/背景填充/界面缩放）；返回效果位。
int on_settings_cycle(const std::string& id);
// 下拉菜单直选：落到指定下标；返回效果位。
int on_settings_cycle_set(const std::string& id, int index);
// 中文字面档位：0=雅黑 / 1=思源宋体 / 2=跟随系统（空串 = 旧行为，交给西文族的通用族）。
int cjk_font_index(const std::string& family);
std::string cjk_font_name_of(int index);
// 设置页动作项：数据目录（含可写探测与记录文件迁移）与背景图。
std::string settings_effective_data_dir();
bool on_settings_data_dir(const std::string& dir8);
void on_settings_bg_image(const std::string& path8);
void on_settings_reset_keys();
void open_data_dir();
// SIMP-123：界面（UI）字体族。apply 把 g_cfg.ui_font_family 推给平台层并让所有
// 界面窗口按新字体重绘；reset 恢复自动（空串 = Windows 微软雅黑 UI）。
void apply_ui_font();
void on_settings_ui_font_reset();
// 设置页「UI 字体」行的当前值文案（显式选择 → 族名；自动 → 平台默认族名 + 默认标记）。
std::string settings_ui_font_label();
// 自定义主题编辑页（HTML；色板取色走原生对话框）。
void show_custom_theme_dialog();

// 查找条（#2 控件族随主画布迁移）：章节内文本命中，列表 + 上下跳转。
void open_find_bar();
// A1-1：全书搜索入口——打开查找浮层并切到"全书"跨章模式。
void open_find_full();
void close_find_bar();
void find_next(bool forward);

// A1-2：命令面板浮层（Ctrl+K）。打开/收起；执行器由壳层注册，选中项交回壳层派发。
void open_palette();
void close_palette();
void set_palette_executor(std::function<void(const palette::Entry&)> sink);

// 偏好设置对话框（TOML 持久化与全局 g_cfg 同源）。
void show_preferences_dialog(int initialPage = 0);

// F15：快捷键帮助对话框（accel_defs 默认表 + 用户覆盖；帮助菜单入口）。
void show_shortcut_help_dialog();

// 高级设置：用系统默认编辑器打开 setting.toml（不存在先落一份当前配置）。
void open_advanced_settings();

// B8：字体族选择对话框（wx 中性枚举系统字体族 + 实时预览；选中族写入
// g_cfg.font_name 并经既有排版通道重排，TOML 持久化）。
void show_font_dialog();
// SIMP-123：同一个字体选择对话框的「界面字体」目标（写 g_cfg.ui_font_family，
// 立即作用于除正文外的界面文字）。
void show_ui_font_dialog();

// 阅读统计对话框（#6/#7：汇总 + 近 7 日柱状图 + Top10 占比条，wxDC 双平台自绘）。
void show_stats_dialog(int initialPage = 0);

// 截图通道（#39：画布位图落盘到 SR_SETTINGS_DIR）。
void screenshot_to_file();

// 菜单栏显隐（沉浸模式等价物）。
void toggle_menubar();

// 当前是否有书（契约 is_book_loaded 的壳层便利入口）。
bool is_book_loaded();

// 快照标签数 / 当前激活下标（壳层标签循环命令用）。
int tab_count();
int tab_active();

// 主题变更回调：宿主内直接套用主题（偏好对话框）后通知壳层同步 wx 外观。
// SetAppearance 属 wx 应用级 API，调用点留在壳 TU；宿主只发中性通知。
void set_theme_changed_sink(std::function<void()> sink);

// R4：前台/失焦状态通知（壳层 wxEVT_ACTIVATE / ICONIZE 转发；宿主据此暂停计时）。
void notify_foreground(bool active);

// 测试钩子（#36）：轮询 SR_SETTINGS_DIR 下 sr_test_open/switch/snapshot 请求文件。
void poll_test_hooks();

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
// 测试钩子（仅取证构建）：按手势串派发一次菜单命令——查表与加速器表同源
// （accel::table + g_cfg.keys 覆盖），返回命中的菜单 ID；-1 = 该手势没有绑定。
// 用途：证明「菜单上写的快捷键真的会触发那件事」，而不只是回显一致。
int test_dispatch_gesture(const char* gesture);
#endif

// 可观测性批：有效数据目录（= 崩溃/日志落盘根）；当前书格式扩展名（无书 = none）。
std::string effective_data_dir();
std::string current_book_format();

} // namespace ui_portable
