#pragma once

// ============================================================================
// E3 可移植命令层（03 报告"命令体下沉"）。
//
// 目标（用户拍板标准）：Windows 有的功能，Linux 及其他平台也要有。命令语义
// 只此一份：改状态 + 落盘 + 经 Ui 钩子通知壳；菜单勾选/窗口刷新/定时器等
// 平台件由壳（wx_shell）注册 Ui 回调实现。新平台壳只需：
//   1) 把自己的菜单事件映射到 cmds::Cmd 调 execute()；
//   2) 实现 Ui 回调（wx/GTK 等价物：Refresh/Layout/菜单勾选）。
// E4 快捷键层直接引用 Cmd（手势 → 命令），不经过菜单 ID。
//
// 可移植性：本头/实现不依赖 Win32 系统头（仅 AppSettings/Theme/HostContract/lang）。
// ============================================================================

#include <functional>
#include "AppSettings.h"

// Constants.height 亦声明同一全局；此处声明使本 TU 自包含（不拖 Windows.height）
extern AppSettings g_cfg;

namespace cmds {

// 语义命令（与菜单 ID 解耦；E4 键盘层引用此枚举做自定义快捷键）
enum class Cmd {
    // 主题/显示
    NightMode,
    ThemeLight, ThemeSepia, ThemeDark, ThemeGreen, ThemeContrast,
    ComicRtl, ComicFitWidth, ViewPaged,
    // 分页设计 A1：页布局四模式（0=单页 1=双页 Facing 2=书籍视图 3=漫画）
    LayoutSingle, LayoutFacing, LayoutBookView, LayoutComic,
    // 分页设计 B：连续/分页正交轴（与四模式自由组合）
    ViewContinuous,
    // 内容开关
    ToggleCss, ToggleGlobalCss, ToggleEpubFonts,
    ToggleHoverPreview, ToggleClickPreview, ToggleCustomFont, ToggleScrollAnimation,
    // 面板
    ToggleToc, ToggleScrollbar, ToggleStatusBar, ToggleMenuBar, ToggleFullScreen, ToggleFrameRate,
    // D7 排版
    LayoutParaSpace, LayoutIndent, LayoutJustify, LayoutOverride, LayoutOverrideFont,
    // 滚动/导航/刷新
    AutoscrollToggle, AutoscrollFaster, AutoscrollSlower, AutoscrollPause, NavBack, Reload,
    // 排版微调（RenderHost 命令面直通）
    FontBigger, FontSmaller, FontReset,
    LineHeightUp, LineHeightDown, LineHeightReset,
    // 排版预设（阅读 → 排版）：行距三档 + 页边距三档。三档「标准」= 旧默认值。
    LineSpacingCompact, LineSpacingNormal, LineSpacingLoose,
    PageMarginNarrow, PageMarginMedium, PageMarginWide,
    WidthBigger, WidthSmaller, WidthReset,
    ZoomBigger, ZoomSmaller, ZoomReset,
    // 背景预设
    BackgroundDefault, BackgroundBeige,
    // 全局
    LangAuto, LangZh, LangEn, ResetAll,
    // 设计系统 v2：Ctrl+T / 右键菜单「切换主题」循环 Paper → Sepia → Ink → Paper。
    // 追加在表尾（不改动既有枚举值：快捷键表/菜单按编号对照）。
    ThemeCycle,
};

// 壳侧回调：命令体改完状态/落盘后经 Ui 通知平台层刷新。壳启动时 set_ui 注册；
// 未注册的回调按空操作跳过（Linux 最小壳可渐进接入）。
struct Ui {
    // 主题/夜间切换收尾：统一委托宿主 ui_portable::commit_theme_change（壳层 wx
    // 外观同步 + 全量重绘 + 基帧失效 + 预排版作废 + 状态栏换肤），不再按
    // full_chrome 区分（旧 bool 参数无人使用，已删除）。
    std::function<void()> after_theme_change;
    std::function<void()>  doc_reload;         // g_vd->reload()
    // SIMP-29：排版字段改完后的收尾（落账 → 发布掩码 → 失效重排）。
    // 只调 doc_reload 会让阅读状态根滞后，缓存指纹仍是旧值。
    std::function<void()>  read_state_commit;
    std::function<void()>  doc_nav_back;       // g_vd->nav_back()（D4）
    std::function<void()>  refresh_doc_view;   // UpdateCache + 视图重绘
    std::function<void()>  layout_host;        // 面板显隐重排
    std::function<void(bool)> show_menubar;    // 菜单栏显隐
    std::function<void()>  toggle_fullscreen;  // 全屏开关（真全屏由平台层做，失败回退去边框+最大化）
    std::function<void(bool)> scroll_timer;    // 自动滚屏定时器 启/停
    std::function<void(bool)> framerate_timer; // 帧率定时器 启/停（停时清状态缓冲）
    std::function<void()>  rebuild_global_css; // g_globalCSS 按开关/排版参数重取
    std::function<void()>  font_cache_refresh; // 容器字体缓存重建（EPUB 字体开关）
    std::function<void()>  sync_menu_state;    // 菜单勾选全量同步
    std::function<void()>  rebuild_menus;      // 菜单重建（语言切换）
    std::function<void()>  homepage_rebuild;   // 主页配色/文案重建
    std::function<void(const char*)> status; // 状态栏瞬时消息（UTF-8）
    std::function<void()>  view_reset_zoom;    // 容器缩放因子复位（ResetAll）
    std::function<void(bool)> enable_choose_font; // 字体菜单项可用性
    // F8 自动滚屏「暂停但保留速度」：壳层驱动宿主 AutoScrollController 的
    // manualPaused（不写 g_cfg.autoscroll_px，恢复后原速度继续）。
    std::function<void()> autoscroll_pause_toggle;
};

void set_ui(Ui u);

// 执行命令。返回是否识别（壳对未移植命令自行处理）。
bool execute(Cmd c);

// 菜单勾选/置灰态全量同步。宿主侧状态变更（如标签切换/关闭）不经命令派发，
// 由可移植层主动请求壳层刷新；未注册回调按空操作跳过。
void sync_menu_state();

// ============================================================================
// E4 键盘层可移植件：中性键码 + 手势串解析。
// 各壳把原生键码翻译为中性码后走统一手势表（setting.toml [keys] 自定义）。
// ============================================================================
enum Key : int {
    Key_None = 0,
    Key_Backspace = 0x101, Key_Tab, Key_Return, Key_Escape,
    Key_Home, Key_End, Key_PageUp, Key_PageDown,
    Key_Left, Key_Right, Key_Up, Key_Down,
    Key_Insert, Key_Delete,
    Key_Add, Key_Subtract, Key_NumpadAdd, Key_NumpadSubtract,
    Key_F1 = 0x120, Key_F2, Key_F3, Key_F4, Key_F5, Key_F6,
    Key_F7, Key_F8, Key_F9, Key_F10, Key_F11, Key_F12,
    // 单字符键直接用 ASCII 码（'A'=65、'='=61、','=44、'W'=87、Space=32）
};

struct KeyGesture {
    bool ctrl = false, shift = false, alt = false;
    int  key = Key_None;
};

// 解析手势串："F5"、"Ctrl+="、"Alt+Left"；多手势以 ';' 分隔（"Ctrl+=;Ctrl+Add"）。
// 非法项跳过并记录到 err（可空）；全部非法返回 false、out 为空。
bool parse_gestures(const std::string& s, std::vector<KeyGesture>& out,
                    std::string* err = nullptr);

// 序列化回手势串（编辑器/回显用）；手势顺序 Ctrl+Shift+Alt+键名。
std::string gestures_to_string(const std::vector<KeyGesture>& gs);

} // namespace cmds
