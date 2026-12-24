// wx_main_portable.cpp — 双平台唯一 wx 入口（Windows wxMSW / Linux wxGTK3 同源）
//
// B6：wx_portable_host 提为双平台唯一宿主后，本 TU 取代旧 Win32 壳入口
// （wx_main.cpp，已归档退役）与旧 Linux 壳入口（wx_main_linux.cpp，已归档）。
// 不依赖旧窗口句柄通道 / D2D / GDI+：宿主内部经 IRenderTarget/IMetrics 中性
// 边界使用 Skia/Software 光栅后端完成章节排版与上屏。
//
// 未在中性宿主落地的旧 Win 功能在对应菜单以禁用态（置灰 + 批次标注）呈现，
// 不做静默丢失；补齐批次见 docs/wx-crossplatform-plan.md §2.7 功能核对表。

#include "WxPortableHost.h"
#include "HostInternal.h"   // E1 阅读体验：reading_toggle_*/reading_features_sync/autoscroll_sync/g_host（只读声明）
#include <chrono>           // 最近书目缓存：steady_clock 计时
#include "AccelDefs.h"      // A4-9：可配置快捷键默认表
#include "GotoCommands.h"   // Ctrl+G：快速跳转条（外壳接线）
#include "UiMenuBar.h"      // 静墨：自绘菜单栏 + 主题化弹层
#include "UiKit.h"          // 统一应用图标

#include "../App/AppSettings.h"
#include "../Core/SystemAppearance.h"
#include "../Book/ReadingRecorder.h"
#include "../App/Commands.h"       // B2：命令语义层（菜单事件 → cmds::execute）
#include "../App/PaletteCatalog.h" // A1-2：命令面板中性目录模型
#include "../App/HostContract.h"   // B2：中性宿主契约（命令面 host::*）
#include "../Core/Theme.h"
#include "../Core/CustomTheme.h"   // F7：启动首帧前派生自定义三色 token
#include "AppTheme.h"              // 阶段B：主题应用（Core token + 配置镜像回写）
#include "../Core/Lang.h"
#include "../Platform/Platform.h"      // B7：exe_dir / 平台边界
#include "../Platform/DebugLog.h"      // N1：SetAppearance 非 Ok 结果排障轨迹（SR_DEBUG 门控）
#include "../Core/Breadcrumbs.h"  // 可观测性批：环形面包屑
#include "../Core/ObsLog.h"       // 可观测性批：分级日志 + 守卫
#include "../Core/LocaleFallback.h" // 启动期 locale 回退（中性纯函数）
#include "../Platform/CrashHandler.h"    // 可观测性批：崩溃保全中性接口
#include "../Render/FontConfig.h"        // 启动期按 setting.toml [fonts] 生成 fontconfig 配置

#include <wx/wx.h>
#include <cmath>   // 排版预设档位比对（std::fabs）
#include <wx/cmdline.h>
#include <wx/filedlg.h>
#include <wx/intl.h>
#include <wx/image.h>
#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>   // 运行期深色标题栏/菜单（DWM + uxtheme）
#endif

#include <algorithm>
#include <cstdlib>
#include <clocale>
#include <exception>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <iterator>

AppSettings g_cfg;
std::unique_ptr<ReadingRecorder> g_recorder;

// B3 壳侧中性槽（未注册前为空操作；状态栏瞬时文案经宿主 status_text 落自建状态栏行）
std::function<void()> g_menu_sync_sink = nullptr;
std::function<void(const std::string& text)> g_status_text_sink = nullptr;
std::function<void(int kind, bool on)> g_timer_sink = nullptr;

// 可观测性批：wx 断言重定向——记分级日志 + 面包屑并计数，Release 下不弹框 / 不 abort。
static int g_wxAssertCount = 0;
static void wx_assert_handler(const wxString& file, int line, const wxString& /*func*/,
                                 const wxString& cond, const wxString& msg)
{
    ++g_wxAssertCount;
    std::string s = "wx assert: " + cond.ToStdString();
    if (!msg.empty()) s += " (" + msg.ToStdString() + ")";
    if (!file.empty()) s += " @ " + file.ToStdString() + ":" + std::to_string(line);
    obs::log(1, s);
    obs::crumb("wxassert", cond.ToStdString());
}

// 主循环异常：把环形面包屑（最近 64 条动作）打到 stderr 并追加到 logs/，
// 偶发异常不能只靠复现——有了操作序列至少能重放。
static void wx_main_loop_exception_handler()
{
    const std::vector<std::string> tail = obs::crumb_snapshot();
    std::fprintf(stderr, "SimpleReader: crumb tail (%d)\n", static_cast<int>(tail.size()));
    for (const std::string& c : tail) std::fprintf(stderr, "  %s\n", c.c_str());
    std::fflush(stderr);
    std::ofstream f(ui_portable::effective_data_dir() + "logs/main_loop_exception.log",
                    std::ios::app);
    if (!f) return;
    f << "=== main loop exception ===" << std::endl;
    for (const std::string& c : tail) f << c << std::endl;
}

namespace {

// 壳层本地命令 ID（与退役旧壳 Win32 ID 段隔离）。
enum {
    IDM_PORT_OPEN = 19001,
    IDM_PORT_HOME,
    IDM_PORT_EXIT,
    IDM_PORT_FIND,
    // 19005 已退役：图片窗清单（点正文插图直接打开查看器，见 ImageViewer.cpp）
    IDM_PORT_SHOT = 19006,
    IDM_PORT_PREFS,
    IDM_PORT_STATS,
    // B8：字体族选择对话框（启用项；ID 落在 DISABLED_BASE 之下，不走禁用占位段）。
    IDM_PORT_FONT = 19011,
    IDM_PORT_STATUS_FIELDS = 19022,   // 视图 ▸ 状态栏字段…（键盘可达的字段显隐菜单）
    IDM_PORT_TAB_NEXT = 19012,
    IDM_PORT_TAB_PREV,
    IDM_PORT_TAB_CLOSE,
    IDM_PORT_FIND_FULL = 19015,
    IDM_PORT_PALETTE = 19016,  // A1-2：命令面板（Ctrl+K，可配置加速器）
    IDM_PORT_GOTO = 19021,     // Ctrl+G：快速跳转（章号 / 页码 / 百分比）
    IDM_PORT_BOOKINFO = 19017, // HtmlWindow 展示页：书籍特性（工具菜单）
    IDM_PORT_ADVANCED = 19018, // 高级设置：用系统默认编辑器打开 setting.toml
    IDM_PORT_TABS_TOGGLE = 19019, // S-2：多标签页总开关（标签菜单勾选项，默认关）
    IDM_PORT_KEYHELP = 19020,     // 帮助菜单：快捷键帮助对话框（原仅偏好设置可达）
    // 自绘菜单栏：Alt+助记键打开第 i 个顶级菜单（BASE+i），F10 聚焦顶栏。
    IDM_UI_MENU_BASE = 19030,
    IDM_UI_MENU_FOCUS = 19045,
    // 最近书目动态子菜单 ID 段（19500–19599，避开 IDM_PORT_* 与 5xxx 命令段）。
    IDM_RECENT_BASE = 19500,
    IDM_RECENT_MAX  = 19599,
    // ---- 阅读/设置菜单已落地项（独立 ID 段，不再与「禁用占位」混编）----
    // 这些 ID 均有真实 AppendCheckItem/Append 与命令处理器，事件守卫不再拦截。
    IDM_PORT_AUTOSCROLL = 19110,
    IDM_PORT_PAGEMODE,
    IDM_PORT_COMIC_RTL,
    IDM_PORT_COMIC_FIT,
    IDM_PORT_ABOUT,
    IDM_PORT_AUTOSCROLL_PAUSE,   // F8：暂停但保留速度（运行态，不写 g_cfg.autoscroll_px）
};

// B2：视图菜单条目 → cmds::Cmd 映射表。ID 仅作壳层映射键，命令语义以枚举为
// 唯一源（R7）；B5 补主题/语言/面板开关映射。
struct CmdEntry { int id; cmds::Cmd cmd; };
static const CmdEntry kCmdEntries[] = {
    { 5001, cmds::Cmd::FontBigger },
    { 5002, cmds::Cmd::FontSmaller },
    { 5003, cmds::Cmd::FontReset },
    { 5004, cmds::Cmd::LineHeightUp },
    { 5005, cmds::Cmd::LineHeightDown },
    { 5006, cmds::Cmd::LineHeightReset },
    { 5007, cmds::Cmd::WidthBigger },
    { 5008, cmds::Cmd::WidthSmaller },
    { 5009, cmds::Cmd::WidthReset },
    { 5010, cmds::Cmd::ZoomBigger },
    { 5011, cmds::Cmd::ZoomSmaller },
    { 5012, cmds::Cmd::ZoomReset },
    { 5013, cmds::Cmd::Reload },
    { 5014, cmds::Cmd::NightMode },
    { 5015, cmds::Cmd::NavBack },   // SIMP-9：正文链接返回上一位置
    // B5：主题预设子菜单
    { 5101, cmds::Cmd::ThemeLight },
    { 5102, cmds::Cmd::ThemeSepia },
    { 5103, cmds::Cmd::ThemeDark },
    { 5104, cmds::Cmd::ThemeGreen },
    { 5105, cmds::Cmd::ThemeContrast },
    // B5：语言子菜单
    { 5111, cmds::Cmd::LangAuto },
    { 5112, cmds::Cmd::LangZh },
    { 5113, cmds::Cmd::LangEn },
    // B5：面板开关
    { 5121, cmds::Cmd::ToggleToc },
    { 5122, cmds::Cmd::ToggleStatusBar },
    { 5123, cmds::Cmd::ToggleMenuBar },
    { 5164, cmds::Cmd::ToggleFullScreen },   // 全屏（5151-5163 归 SIMP-11，本项取 5164）
    { 5124, cmds::Cmd::ToggleScrollbar },
    { IDM_PORT_PAGEMODE, cmds::Cmd::ViewPaged },
    // 分页设计 A1：页布局单选组（单页/双页 Facing/书籍视图/漫画）。
    { 5131, cmds::Cmd::LayoutSingle },
    { 5132, cmds::Cmd::LayoutFacing },
    { 5133, cmds::Cmd::LayoutBookView },
    { 5134, cmds::Cmd::LayoutComic },
    // 分页设计 B：连续显示（与四模式单选组正交的独立勾选）。
    { 5135, cmds::Cmd::ViewContinuous },
    // E1 阅读体验批：F8 自动滚屏 / F8 暂停 / 漫画 RTL·适宽（命令体写 g_cfg 并持久化）。
    { IDM_PORT_AUTOSCROLL, cmds::Cmd::AutoscrollToggle },
    { IDM_PORT_AUTOSCROLL_PAUSE, cmds::Cmd::AutoscrollPause },
    { IDM_PORT_COMIC_RTL, cmds::Cmd::ComicRtl },
    { IDM_PORT_COMIC_FIT, cmds::Cmd::ComicFitWidth },
    // D7 排版：段距 / 首行缩进 / 两端对齐 / 字号覆盖 / 字体覆盖（阅读 →「排版」二级子菜单）。
    // 5141-5145 为本次新增菜单 ID；既有 5001-5135 / IDM_PORT_* 均未改动。
    // 5146 仅保留命令兼容（View 菜单项已移除，帧率/渲染速度改由状态栏右键开关）。
    { 5146, cmds::Cmd::ToggleFrameRate },
    // 阅读菜单滚动组：平滑滚动开关 / 自动滚屏加减速。
    { 5147, cmds::Cmd::ToggleScrollAnimation },
    { 5148, cmds::Cmd::AutoscrollFaster },
    { 5149, cmds::Cmd::AutoscrollSlower },
    { 5141, cmds::Cmd::LayoutParaSpace },
    { 5142, cmds::Cmd::LayoutIndent },
    { 5143, cmds::Cmd::LayoutJustify },
    { 5144, cmds::Cmd::LayoutOverride },
    { 5145, cmds::Cmd::LayoutOverrideFont },
    // 排版预设：行距三档 / 页边距三档（5151-5153、5161-5163 为本次新增）。
    { 5151, cmds::Cmd::LineSpacingCompact },
    { 5152, cmds::Cmd::LineSpacingNormal },
    { 5153, cmds::Cmd::LineSpacingLoose },
    { 5161, cmds::Cmd::PageMarginNarrow },
    { 5162, cmds::Cmd::PageMarginMedium },
    { 5163, cmds::Cmd::PageMarginWide },
};

// 语言包文案 → wx 宽串（菜单标签共用；tr 未命中返回 key 本身）。
wxString tr_wx(const char* key)
{
    return wxString::FromUTF8(lang::tr(key));
}

// N1：主题预设 → wx 应用外观映射。按正文背景相对亮度判定明暗，覆盖五套预设与
// 自定义主题（自定义 id 为 -1，旧实现按 id 判断会恒判为 Light）。
wxApp::Appearance appearance_for_theme()
{
    const auto& bg = theme::current().content_bg;
    const float lum = 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b;
    return lum < 0.5f ? wxApp::Appearance::Dark : wxApp::Appearance::Light;
}

#ifdef __WXMSW__
// 运行期切换标题栏/菜单深色：wxApp::SetAppearance 在首个顶层窗口创建后返回
// CannotChange（MSW 限制），必须走 Win32 侧两条独立通道：
//   1) DWM 沉浸式深色标题栏（DWMWA_USE_IMMERSIVE_DARK_MODE）；
//   2) uxtheme 未公开序号：SetPreferredAppMode(135) / FlushMenuThemes(105)
//      + SetWindowTheme("DarkMode_Explorer")，让菜单栏/滚动条跟随。
// 全部动态取址，不新增链接依赖；调用失败静默（旧系统无该能力）。
void apply_msw_dark_mode(bool dark)
{
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    using FlushMenuThemesFn = void(WINAPI*)(void);
    using SetWindowThemeFn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
    using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);

    static HMODULE ux = ::LoadLibraryW(L"uxtheme.dll");
    static HMODULE dwm = ::LoadLibraryW(L"dwmapi.dll");
    static auto setPreferred = ux ? reinterpret_cast<SetPreferredAppModeFn>(
        ::GetProcAddress(ux, MAKEINTRESOURCEA(135))) : nullptr;
    static auto flushThemes = ux ? reinterpret_cast<FlushMenuThemesFn>(
        ::GetProcAddress(ux, MAKEINTRESOURCEA(105))) : nullptr;
    static auto setWindowTheme = ux ? reinterpret_cast<SetWindowThemeFn>(
        ::GetProcAddress(ux, "SetWindowTheme")) : nullptr;
    static auto dwmSetAttr = dwm ? reinterpret_cast<DwmSetWindowAttributeFn>(
        ::GetProcAddress(dwm, "DwmSetWindowAttribute")) : nullptr;

    if (setPreferred) setPreferred(dark ? 2 : 3);   // 2=ForceDark 3=ForceLight
    if (flushThemes) flushThemes();

    const BOOL on = dark ? TRUE : FALSE;
    for (auto* node = wxTopLevelWindows.GetFirst(); node; node = node->GetNext()) {
        wxWindow* w = node->GetData();
        if (!w) continue;
        HWND hwnd = static_cast<HWND>(w->GetHandle());
        if (!hwnd) continue;
        if (dwmSetAttr && FAILED(dwmSetAttr(hwnd, 20, &on, sizeof(on))))
            dwmSetAttr(hwnd, 19, &on, sizeof(on));   // Win10 1809-1903 用 19
        if (setWindowTheme) {
            setWindowTheme(hwnd, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
            if (auto* fr = dynamic_cast<wxFrame*>(w)) {
                if (wxMenuBar* mb = fr->GetMenuBar()) {
                    if (HWND mh = static_cast<HWND>(mb->GetHandle()))
                        setWindowTheme(mh, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
                }
            }
        }
        // 标题栏由 DWM 绘制，需触发非客户区重绘才不会停留在旧配色。
        ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                       SWP_FRAMECHANGED);
        ::RedrawWindow(hwnd, nullptr, nullptr,
                       RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW);
    }
}
#endif

// 按当前主题同步 wx 应用外观：启动期走 SetAppearance；运行期 MSW 返回
// CannotChange 时由 apply_msw_dark_mode 兜底切换标题栏/菜单。
void sync_wx_appearance()
{
    if (!wxTheApp) return;
    const bool dark = appearance_for_theme() == wxApp::Appearance::Dark;
    const auto result = wxTheApp->SetAppearance(dark ? wxApp::Appearance::Dark
                                                     : wxApp::Appearance::Light);
    if (result != wxApp::AppearanceResult::Ok)
        plat::debug_log("N1 SetAppearance non-Ok result=" + std::to_string(static_cast<int>(result)));
#ifdef __WXMSW__
    apply_msw_dark_mode(dark);
#endif
}

// ---- A4-9：可配置快捷键（默认表 + g_cfg.keys 覆盖） ----

// 语义命令 → 壳层菜单 ID（kCmdEntries 映射表反查）。
static int cmd_menu_id(cmds::Cmd cmd)
{
    for (const auto& ent : kCmdEntries)
        if (ent.cmd == cmd) return ent.id;
    return -1;
}

// 中性手势键码 → wx 加速器键码（wx 边界翻译留在壳 TU）。
static int accel_wx_keycode(const cmds::KeyGesture& g)
{
    using namespace cmds;
    switch (g.key) {
    case Key_F1: return WXK_F1;   case Key_F2: return WXK_F2;
    case Key_F3: return WXK_F3;   case Key_F4: return WXK_F4;
    case Key_F5: return WXK_F5;   case Key_F6: return WXK_F6;
    case Key_F7: return WXK_F7;   case Key_F8: return WXK_F8;
    case Key_F9: return WXK_F9;   case Key_F10: return WXK_F10;
    case Key_F11: return WXK_F11; case Key_F12: return WXK_F12;
    case Key_Left: return WXK_LEFT;  case Key_Right: return WXK_RIGHT;
    case Key_Up:   return WXK_UP;    case Key_Down:  return WXK_DOWN;
    case Key_Return: return WXK_RETURN; case Key_Escape: return WXK_ESCAPE;
    case Key_Tab: return WXK_TAB;
    case Key_Home: return WXK_HOME;    case Key_End: return WXK_END;
    case Key_PageUp: return WXK_PAGEUP; case Key_PageDown: return WXK_PAGEDOWN;
    case Key_Insert: return WXK_INSERT; case Key_Delete: return WXK_DELETE;
    default: return g.key;
    }
}

static std::string resolved_gesture(const accel::Def& d)
{
    auto it = g_cfg.keys.find(d.key);
    return (it != g_cfg.keys.end()) ? it->second : std::string(d.def);
}

// 顶栏获得焦点时功能键不经加速器翻译（部分平台/控件不参与 PreProcessMessage），
// 由顶栏把按键交回此处，按同一份手势表匹配后合成菜单命令事件。
static bool dispatch_gesture_key(wxKeyEvent& ke, wxEvtHandler* target)
{
    for (std::size_t i = 0; i < accel::count(); ++i) {
        const auto& d = accel::table()[i];
        const std::string gesture = resolved_gesture(d);
        if (gesture.empty()) continue;
        std::vector<cmds::KeyGesture> gs;
        if (!cmds::parse_gestures(gesture, gs)) continue;
        for (const auto& g : gs) {
            if (accel_wx_keycode(g) != ke.GetKeyCode()) continue;
            if (g.ctrl != ke.ControlDown() || g.shift != ke.ShiftDown() || g.alt != ke.AltDown())
                continue;
            const int id = d.shellId >= 0 ? d.shellId : cmd_menu_id(d.cmd);
            if (id < 0) return false;
            wxCommandEvent ev(wxEVT_MENU, id);
            ev.SetEventObject(target);
            return target->ProcessEventLocally(ev);
        }
    }
    return false;
}

// 按默认表 + g_cfg.keys 覆盖构建帧加速器表；空串 = 禁用该项。
wxAcceleratorTable build_accel_table(wxMenuBar* bar)
{
    std::vector<wxAcceleratorEntry> entries;
    for (std::size_t i = 0; i < accel::count(); ++i) {
        const auto& d = accel::table()[i];
        const std::string gesture = resolved_gesture(d);
        if (gesture.empty()) continue;
        std::vector<cmds::KeyGesture> gs;
        if (!cmds::parse_gestures(gesture, gs)) continue;
        for (const auto& g : gs) {
            int flags = 0;
            if (g.ctrl)  flags |= wxACCEL_CTRL;
            if (g.shift) flags |= wxACCEL_SHIFT;
            if (g.alt)   flags |= wxACCEL_ALT;
            const int id = d.shellId >= 0 ? d.shellId : cmd_menu_id(d.cmd);
            if (id < 0) continue;
            entries.emplace_back(flags, accel_wx_keycode(g), id);
        }
    }
    // 自绘顶栏：Alt+助记键打开对应顶级菜单；F10 聚焦顶栏（键盘可达性对齐原生）。
    if (bar) {
        for (std::size_t i = 0; i < bar->GetMenuCount(); ++i) {
            const wxChar mn = uimenu::mnemonic_of(bar->GetMenuLabel(i));
            if (mn) entries.emplace_back(wxACCEL_ALT, static_cast<int>(mn),
                                         IDM_UI_MENU_BASE + static_cast<int>(i));
        }
        entries.emplace_back(wxACCEL_NORMAL, WXK_F10, IDM_UI_MENU_FOCUS);
    }
    return wxAcceleratorTable(static_cast<int>(entries.size()), entries.data());
}

// 菜单标签回显当前生效手势（与加速器表同源）。
static void sync_accel_labels(wxMenuBar* bar)
{
    if (!bar) return;
    for (std::size_t i = 0; i < accel::count(); ++i) {
        const auto& d = accel::table()[i];
        const int id = d.shellId >= 0 ? d.shellId : cmd_menu_id(d.cmd);
        wxMenuItem* item = bar->FindItem(id);
        if (!item) continue;
        wxString base = item->GetItemLabel();
        const int tab = base.find(wxT('\t'));
        if (tab != wxString::npos) base = base.Left(tab);
        const std::string gesture = resolved_gesture(d);
        item->SetItemLabel(gesture.empty() ? base : base + wxT("\t") +
            wxString::FromUTF8(gesture));
    }
}

class SimpleReaderPortableApp final : public wxApp {
public:
    // ---- 命令行：基类 wxApp::OnInit() 的 wxCmdLineParser 默认不声明任何
    //      位置参数，带书路径启动会报 "Unexpected parameter"。此处注册
    //      可选（可重复）的文件参数，让 argv 带书路径合法通过解析。----
    void OnInitCmdLine(wxCmdLineParser& parser) override {
        wxApp::OnInitCmdLine(parser);
        parser.AddParam(L"book-file", wxCMD_LINE_VAL_STRING,
                        wxCMD_LINE_PARAM_OPTIONAL | wxCMD_LINE_PARAM_MULTIPLE);
    }

    bool OnCmdLineParsed(wxCmdLineParser& parser) override {
        if (!wxApp::OnCmdLineParsed(parser)) return false;
        for (unsigned i = 0; i < parser.GetParamCount(); ++i)
            m_bookArgs.push_back(parser.GetParam(i));
        return true;
    }

    // P0 诊断（首页空闲反复弹 "Unhandled exception"）：wx 默认 OnExceptionInMainLoop
    // 只弹通用 Abort/Retry/Ignore 框，不含异常类型/消息。这里先把 current_exception 的
    // what() 追加到 exe 同目录 uncaught_exception.log，再走基类保持原交互（不吞异常）。
    // 定位根因后可保留为诊断日志。
    bool OnExceptionInMainLoop() override {
        if (std::exception_ptr ep = std::current_exception()) {
            try {
                std::rethrow_exception(ep);
            } catch (const std::exception& e) {
                try {
                    std::ofstream f(plat::exe_dir() + "uncaught_exception.log", std::ios::app);
                    if (f) f << "OnExceptionInMainLoop std::exception: " << e.what() << "\n";
                } catch (...) {}
            } catch (...) {
                try {
                    std::ofstream f(plat::exe_dir() + "uncaught_exception.log", std::ios::app);
                    if (f) f << "OnExceptionInMainLoop non-std exception\n";
                } catch (...) {}
            }
        }
        return wxApp::OnExceptionInMainLoop();
    }

    bool OnInit() override {
        if (!wxApp::OnInit()) return false;   // 基类内完成命令行解析
        // 平滑滚动节拍 ~125Hz（8ms）需 1ms 系统定时器粒度，否则 WM_TIMER 被限到 ~15.6ms。
        plat::begin_high_res_timer();

        // 注册全部内置图像处理器：PNG 供截图/离屏取证，ICO 供应用图标
        // （wxBITMAP_TYPE_ICO==3，未注册时 wxIconBundle 弹 "No image handler" 警告）。
        wxInitAllImageHandlers();

#if defined(__WXGTK__)
        // Linux：环境 locale 未生成时 setlocale(LC_ALL,"") 返回 NULL，wxLocale::Init
        // 内部据此弹阻塞式模态警告框挡住整个 GUI。先在标准库层回退到首个可用 locale，
        // 并回写 LC_ALL，使后续 wx/glib 取到一致环境；Windows 路径不受影响。
        if (!srlocale::default_locale_available()) {
            const std::string fb = srlocale::pick_fallback({"C.UTF-8", "C.utf8", "C"});
            if (!fb.empty()) {
                std::setlocale(LC_ALL, fb.c_str());
                setenv("LC_ALL", fb.c_str(), 1);
            }
        }
#endif

        // B7：启动期本地化（跟随系统语言 + UTF-8 locale）；wxLocale 对象随 App 存活。
        m_locale = std::make_unique<wxLocale>();
        {
            // 初始化失败只记面包屑/分级日志，不弹模态阻断启动。wxLogNull 压制 wx 内部
            // 默认的 wxLogError 模态报告；失败仍继续以回退 locale 运行。
            wxLogNull suppress;
            if (!m_locale->Init(wxLANGUAGE_DEFAULT)) {
                obs::crumb("locale", "wxLocale::Init failed, continue without locale");
                obs::log(1, "wxLocale::Init(wxLANGUAGE_DEFAULT) failed; running without locale");
            }
        }

        // 全局设置 + 多语言（与退役旧壳启动序一致：先读配置，再主题/语言）。
        g_cfg.load_global();
        // SIMP-29：建立阅读状态根基线。必须在任何绘制/排版之前发布一次，
        // 否则热路径（绘制笔位/指纹）读到的是默认值而不是磁盘配置。
        ui_portable::reading_state_publish();
        // 界面缩放（DPI 倍率）：必须在第一个顶层窗口创建前生效，否则建窗时按系统
        // 缩放算物理像素、首帧再按设置值重算会白闪一次。
        plat::set_ui_scale(g_cfg.ui_scale >= 100 ? g_cfg.ui_scale / 100.0 : 0.0);
        // 字体查找目录来自 setting.toml [fonts]：先落 fontconfig 配置，再让首个
        // metrics/target 初始化 fontconfig（原随包部署的 fonts.conf 已并入配置）。
        render::configure_fontconfig(g_cfg.font_dirs, g_cfg.font_cache_dir);
        // 修复历史坏配置：自定义模式但三色缺失/无效时该模式不可用；旧回退分支
        // 会静默套用某个预设（曾把外观切到高对比度/夜间）。归位浅色手动预设，
        // 下次保存即自愈。
        if (g_cfg.theme_mode == 2) {
            theme::ThemeTokens probe;
            if (!custom_theme::build_from_settings(g_cfg.custom_bg, g_cfg.custom_fg, g_cfg.custom_accent, probe)) {
                g_cfg.theme_mode = 0;
                g_cfg.theme_id = theme::LIGHT;
            }
        }
        // 设计系统 v2（2026-12-23 裁决）：默认跟随 Windows 深浅色 ——
        // 亮色 → Paper（LIGHT），暗色 → Ink（DARK）；Sepia 不参与自动跟随。
        // 模式 0（手动）仍用持久化 theme_id，模式 2（自定义）下面单独派生。
        if (g_cfg.theme_mode == 1) {
            g_cfg.theme_id = system_appearance::is_dark() ? theme::DARK : theme::LIGHT;
        }
        app_theme::apply_preset(g_cfg.theme_id);
        // F7：自定义模式在首帧绘制前先派生三色 token，避免首页/书内缓冲先按预设
        // 合成、待 recordTimer 兜底才套自定义导致首帧为旧预设。
        if (g_cfg.theme_mode == 2) {
            theme::ThemeTokens customTokens;
            if (custom_theme::build_from_settings(g_cfg.custom_bg, g_cfg.custom_fg, g_cfg.custom_accent, customTokens))
                app_theme::apply_custom(customTokens);
        }
        // 夜间图片调暗：首帧绘制前把增益推给渲染层（此后主题/档位变更由
        // apply_theme_and_relayout 与设置页循环各自推送）。
        ui_portable::apply_image_dim();
        if (g_cfg.ui_lang == 1) lang::set_preferred(lang::kZhCN);
        else if (g_cfg.ui_lang == 2) lang::set_preferred(lang::kEnUS);
        lang::init();

        // N1：建窗前按持久化主题设定 wx 应用外观（MSW 须在首个顶层窗口创建前
        // 设定初始外观；运行期切换见 after_theme_change / 偏好对话框回调）。
        sync_wx_appearance();

        auto* frame = new wxFrame(nullptr, wxID_ANY, wxT("SimpleReader"),
                                  wxDefaultPosition, wxSize(1024, 768));

        // B7：窗口位置/尺寸/最大化状态记忆（g_cfg.win_*；未记录时走默认 1024x768）。
        if (g_cfg.win_w > 0 && g_cfg.win_h > 0) {
            frame->SetSize(g_cfg.win_x, g_cfg.win_y, g_cfg.win_w, g_cfg.win_h);
            if (g_cfg.win_maximized) frame->Maximize(true);
        }
        // 全屏记忆：SDL 兼容层的 ShowFullScreen 目前是空桩（恒 false），
        // 这里仍然尝试应用；被拒时留痕而不是静默忽略。
        bool fullscreen_applied = true;
        if (g_cfg.win_fullscreen) {
            if (frame->ShowFullScreen(true, 0)) {
                // 恢复成功：chrome 随之抑制（平台层可能已回退成「去边框+最大化」，
                // IsFullScreen() 在该标记下同样为真）。
                ui_portable::set_fullscreen_mode(true);
            } else {
                fullscreen_applied = false;
                obs::crumb("window", "fullscreen restore refused by platform");
                obs::crumb("window", "fullscreen preference kept (will retry next launch)");
                obs::log(1, "fullscreen restore refused: platform cannot switch");
            }
        }
        uikit::ApplyAppIcon(frame);
        {
            const auto& tk = theme::current();
            frame->SetBackgroundColour(wxColor(tk.window_bg.r, tk.window_bg.g, tk.window_bg.b));
        }

        // 退出前：先按契约释放宿主引擎/目标/指标并停定时器，再回写窗口记忆与全局设置。
        frame->Bind(wxEVT_CLOSE_WINDOW, [this, frame, fullscreen_applied](wxCloseEvent& e) {
            // 先取 live 位置落盘再拆宿主：destroy_host 之后已经没有可读的位置了，
            // 之前只靠 1 Hz 记录器，实测关窗瞬间位置比库里快照晚约 10 px。
            ui_portable::record_flush_now();
            host::destroy_host();
            // 平台应用不了全屏时（ShowFullScreen 仍是桩）保留用户设置，
            // 否则每次关窗都把自己的偏好擦成 0——「全屏记忆」变成自毁。
            if (fullscreen_applied) g_cfg.win_fullscreen = frame->IsFullScreen();
            if (frame->IsMaximized()) {
                g_cfg.save_window_rect(-1, -1, -1, -1, true);
            } else {
                const wxRect r = frame->GetRect();
                g_cfg.save_window_rect(r.GetX(), r.GetY(), r.GetWidth(), r.GetHeight(), false);
            }
            g_cfg.save_global();
            e.Skip();
        });

        // R4：前台/失焦与最小化状态转发宿主；失焦/最小化超 60s 暂停阅读计时。
        frame->Bind(wxEVT_ACTIVATE, [](wxActivateEvent& e) {
            if (!e.GetActive()) ui_portable::record_flush_now();   // 失焦即落盘
            ui_portable::notify_foreground(e.GetActive());
            e.Skip();
        });
        frame->Bind(wxEVT_ICONIZE, [frame](wxIconizeEvent& e) {
            ui_portable::notify_foreground(!frame->IsIconized());
            e.Skip();
        });

        // ---- 菜单栏装配（文件/视图/设置/标签四组；文案全部 lang::tr()，
        //      切换语言后经 rebuild_menu_bar 用同一构建函数重建） ----
        m_bar = build_menu_bar();
        // 静墨：原生菜单栏不挂到 frame（MSW 上 wxMenuBar::Show 不控 HMENU，
        // 挂接后必现双菜单带）；仅作纯数据模型，外观一律由 UiMenuBar 绘制。
        RefreshMenuChecks();
        RebuildRecentMenu();
        // A4-9：可配置快捷键——加速器表与菜单标签同源构建（g_cfg.keys 覆盖默认）。
        frame->SetAcceleratorTable(build_accel_table(m_bar));
        sync_accel_labels(m_bar);

        // v2 状态栏由宿主根面板底部一行自建（章节主字段 + 右侧排版元信息），
        // 壳层不再创建原生 wxStatusBar；瞬时消息槽位经宿主 status_text 落章节位。
        g_status_text_sink = [](const std::string& text) {
            ui_portable::status_text(text);
        };

        if (!ui_portable::create_host(frame)) {
            delete frame;
            return false;
        }

        // 自绘顶栏插到根面板之上（frame sizer 由 create_host 建立）。
        m_uiBar = new UiMenuBar(frame);
        if (wxSizer* fs = frame->GetSizer()) fs->Insert(0, m_uiBar, 0, wxEXPAND);
        m_uiBar->SetModel(m_bar);
        ui_portable::g_host.uiBar = m_uiBar;   // 取证用（见 HostState.h）
        m_uiBar->SetGlobalKeySink([frame](wxKeyEvent& ke) {
            return dispatch_gesture_key(ke, frame->GetEventHandler());
        });
        m_uiBar->OnBeforeOpen = [this](wxMenu* menu) {
            RefreshMenuChecks();
            if (m_recentMenu && menu == m_recentMenu) RebuildRecentMenu();
        };
        m_uiBar->Show(g_cfg.displayMenuBar);
        ui_portable::attach_menu_visibility_sink([this, frame](bool on) {
            if (!m_uiBar) return;
            m_uiBar->Show(on);
            frame->Layout();
        });
        frame->Layout();
        // 显示前先完成首排（画布尺寸已由 sizer 确定时）：避免 Show 瞬间先画一帧
        // 未布局窄版首页再切到正确全宽（冷启动闪错内容根因之一）。
        if (ui_portable::g_host.canvas) {
            const wxSize cs = ui_portable::g_host.canvas->GetClientSize();
            if (cs.GetWidth() >= 200 && cs.GetHeight() >= 150)
                ui_portable::layout_host();
        }

        // 可观测性批：wx 断言重定向（记日志/面包屑，不弹框不 abort）；日志目录挂到有效
        // 数据目录下；崩溃保全安装（dmp/meta 落 crashes/，动态快照经 provider 采集）。
        wxSetAssertHandler(&wx_assert_handler);
        // chrome 淡出：菜单栏在壳层手里，注册一个只重绘它自己的回调（不整窗重绘）。
        wxSetMainLoopExceptionHandler(&wx_main_loop_exception_handler);
        obs::set_log_dir(ui_portable::effective_data_dir() + "logs/");
        obs::crumb("app", "startup");
#ifndef SR_ENABLE_TEST_HOOKS
        // 运行期要测试钩子、但本二进制没编钩子能力：落一个显式标记，把「钩子静默
        // 不生效」从看不见的假绿变成可检出的错误（钩子关闭的构建里没有任何钩子
        // 文件会被消费，测试侧只会看到「应用没反应」）。
        // 条件严格：只有设了 SR_ENABLE_TEST_HOOKS 且不为 0 才写；正常启动不落文件。
        {
            const std::string hookEnv = plat::get_env("SR_ENABLE_TEST_HOOKS");
            if (!hookEnv.empty() && hookEnv != "0") {
                const std::string mf =
                    plat::config_dir() + "sr_test_hooks_missing.txt";
                if (FILE* hf = plat::fopen_utf8(mf, "wb")) {
                    std::fprintf(hf,
                                 "binary_has_hooks=0 runtime_SR_ENABLE_TEST_HOOKS=%s\n",
                                 hookEnv.c_str());
                    std::fclose(hf);
                }
            }
        }
#endif
        plat::install_crash_handler([frame]() {
            plat::CrashMeta m;
            m.book_format = ui_portable::current_book_format();
            m.theme = std::to_string(g_cfg.theme_id);
            if (frame) {
                const wxRect r = frame->GetRect();
                m.resolution = std::to_string(r.GetWidth()) + "x" + std::to_string(r.GetHeight());
                const wxSize dpi = frame->GetDPI();
                m.dpi = std::to_string(dpi.y);
            }
            m.settings_dir = plat::config_dir();
            m.breadcrumbs = obs::crumb_snapshot();
            return m;
        }, ui_portable::effective_data_dir() + "crashes/");

        ui_portable::attach_status_bar();
        ui_portable::attach_menu_bar(m_bar);
        // N1：宿主内直接套用主题（偏好对话框）后，回壳层同步 wx 外观。
        ui_portable::set_theme_changed_sink([this] {
            sync_wx_appearance();
            if (m_uiBar) m_uiBar->ApplyTheme();
        });

        // B2：命令层 Ui 钩子注册。已接线槽位转 portable host；未实现回调按
        // 空操作跳过（沿用 Commands.h 既有约定）。
        // SIMP-20 提醒：位置初始化在类型兼容时会静默串位，这里改成具名赋值。
        cmds::Ui ui;
        ui.after_theme_change = [] { ui_portable::commit_theme_change(); };
        ui.doc_reload = [] { host::reload(); };
        // SIMP-29：排版字段改完后的收尾（落账 → 发布掩码 → 失效重排）。
        ui.read_state_commit = [] { ui_portable::reading_state_commit_and_redraw(); };
        // SIMP-9：返回栈已落地，Alt+Left 从空桩接成真动作（弹栈并恢复跳转前的位置）。
        ui.doc_nav_back = [] { ui_portable::nav_history_back(); };
        ui.refresh_doc_view = [] { ui_portable::refresh_view(); };
        ui.layout_host = [] { ui_portable::layout_host(); };
        ui.show_menubar = [this, frame](bool show) {
            if (m_uiBar) m_uiBar->Show(show);
            frame->Layout();
        };
        ui.toggle_fullscreen = [frame] { ui_portable::toggle_fullscreen(frame); };
        ui.scroll_timer = [](bool) { };
        ui.framerate_timer = [](bool on) { ui_portable::set_frame_rate_monitoring(on); };
        ui.rebuild_global_css = [] { ui_portable::prelayout_clear_unadopted(); };
        ui.font_cache_refresh = [] { };
        ui.sync_menu_state = [this] { RefreshMenuChecks(); };
        ui.rebuild_menus = [this, frame] { rebuild_menu_bar(frame); };
        ui.homepage_rebuild = [] {
            // 语言切换的公共尾会调用本槽；若正在读书则不得回退主页，
            // 否则切语言会丢失当前书与阅读位置。
            if (!ui_portable::g_host.active->book || ui_portable::g_host.active->homeActive)
                ui_portable::show_homepage();
        };
        ui.status = [](const char* text) {
            ui_portable::status_text(text ? std::string(text) : std::string());
        };
        ui.view_reset_zoom = [] { host::zoom_reset(); };
        ui.enable_choose_font = [](bool) { };
        ui.autoscroll_pause_toggle = [] {
            if (g_cfg.autoscroll_px <= 0) return;   // 滚屏未开启时暂停无意义
            if (ui_portable::g_host.active->autoScroll.manual_paused())
                ui_portable::g_host.active->autoScroll.resume();
            else
                ui_portable::g_host.active->autoScroll.pause();
            ui_portable::autoscroll_sync();
        };
        cmds::set_ui(std::move(ui));

        BindMenuHandlers(*frame);

        // A1-2：命令面板执行器——选中目录项交回壳层，走与菜单/加速器同一派发路径。
        ui_portable::set_palette_executor([this, frame](const palette::Entry& e) {
            RunPaletteEntry(*frame, e);
        });

        // SIMP-72：启动即有目标（命令行书 / 恢复标签会话 / 续读最近一本）时不画首页
        // 首帧：先置「打开中」骨架态，首帧画 window_bg + 一行正在打开。无目标仍走首页。
        if (!m_bookArgs.empty()) {
            ui_portable::startup_open_begin(ui_portable::fs_filename_u8(
                std::string(m_bookArgs.front().utf8_str())));
        } else if (g_cfg.enable_tabs && g_cfg.restore_last_tabs && !g_cfg.tabs.empty()) {
            std::string firstPath;
            for (const auto& ts : g_cfg.tabs)
                if (!ts.book_path.empty()) { firstPath = ts.book_path; break; }
            if (!firstPath.empty())
                ui_portable::startup_open_begin(ui_portable::fs_filename_u8(firstPath));
        } else if (g_cfg.remember_last_file) {
            ui_portable::startup_open_begin(std::string());
        }

        frame->Show(true);
        sync_wx_appearance();   // 顶层窗口已存在：补一次 DWM/标题栏深色
        // 若显示前因尺寸未定跳过首排，这里按真实画布尺寸补排（已排则命中排版缓存）。
        ui_portable::layout_host();

        // SIMP-72 取证旋钮：SR_START_DELAY_MS 把开书定时器推迟（60–10000 ms，默认 60），
        // 用于在「打开中」骨架驻留期间抓像素；生产不设即原值。
        int startDelayMs = 60;
        if (const char* d = std::getenv("SR_START_DELAY_MS")) {
            const int v = std::atoi(d);
            if (v >= 60 && v <= 10000) startDelayMs = v;
        }

        // ---- 命令行带书启动（相对/绝对路径均可，交 BookFactory 处理）。
        //      单次 wxTimer 推迟到事件循环首帧绘制完成之后。----
        if (!m_bookArgs.empty()) {
            m_openTimer.SetOwner(this);
            m_openTimer.StartOnce(startDelayMs);
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
                for (const wxString& path : m_bookArgs) {
                    const std::string path8(path.utf8_str());
                    if (!ui_portable::open_book(path8))
                        wxLogError("%s", wxString::FromUTF8(
                            std::string(lang::tr_or("msg.open_failed_detail", "无法打开书籍文件：")) + path8));
                }
            });
        } else if (g_cfg.enable_tabs && g_cfg.restore_last_tabs && !g_cfg.tabs.empty()) {
            // B3：恢复上次退出时保留的标签会话（[session] restore_last_tabs + [tabs]）。
            // 仅重建标签并打开首本，其余标签按需切换；各书位置由 recorder 记录恢复。
            m_openTimer.SetOwner(this);
            m_openTimer.StartOnce(startDelayMs);
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
                std::vector<std::string> paths;
                for (const auto& ts : g_cfg.tabs)
                    if (!ts.book_path.empty()) paths.push_back(ts.book_path);
                if (!paths.empty()) host::tabs_rebuild(paths);
            });
        } else if (g_cfg.remember_last_file) {
            // 启动恢复：无命令行书参数且 [general] remember_last_file 开启时，
            // 自动续读最近一本（stats 按 lastOpenUs 倒序首项），阅读位置由 recorder
            // 既有开书回放链路恢复；文件缺失/损坏时逐个尝试其后各本，全部失败
            // 静默停留首页（不弹错误框）。开关关闭时仅跳过自动续读，MRU 菜单保留。
            m_openTimer.SetOwner(this);
            m_openTimer.StartOnce(startDelayMs);
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
                ui_portable::StatsData sd;
                ui_portable::stats_load(sd);
                std::vector<ui_portable::BookStat> books = sd.books;
                std::sort(books.begin(), books.end(),
                          [](const ui_portable::BookStat& a, const ui_portable::BookStat& b) {
                              return a.lastOpenUs > b.lastOpenUs;
                          });
                bool opened = false;
                for (const auto& b : books) {
                    if (b.path.empty()) continue;
                    if (ui_portable::open_book(b.path)) { opened = true; break; }
                }
                // SIMP-72：续读目标落空（统计库无书可开）⇒ 清骨架态回落正常首页。
                if (!opened) ui_portable::startup_open_cancel();
            });
        }

        return true;
    }

    int OnExit() override {
        plat::end_high_res_timer();
        return wxApp::OnExit();
    }

private:
    static wxString view_label(cmds::Cmd cmd)
    {
        switch (cmd) {
        case cmds::Cmd::FontBigger:     return tr_wx("menu.cmd.font_bigger");
        case cmds::Cmd::FontSmaller:    return tr_wx("menu.cmd.font_smaller");
        case cmds::Cmd::FontReset:      return tr_wx("menu.cmd.font_reset");
        case cmds::Cmd::LineHeightUp:   return tr_wx("menu.cmd.line_up");
        case cmds::Cmd::LineHeightDown: return tr_wx("menu.cmd.line_down");
        case cmds::Cmd::LineHeightReset: return tr_wx("menu.cmd.line_reset");
        case cmds::Cmd::WidthBigger:    return tr_wx("menu.cmd.width_up");
        case cmds::Cmd::WidthSmaller:   return tr_wx("menu.cmd.width_down");
        case cmds::Cmd::WidthReset:     return tr_wx("menu.cmd.width_reset");
        case cmds::Cmd::ZoomBigger:     return tr_wx("menu.cmd.zoom_up");
        case cmds::Cmd::ZoomSmaller:    return tr_wx("menu.cmd.zoom_down");
        case cmds::Cmd::ZoomReset:      return tr_wx("menu.cmd.zoom_reset");
        case cmds::Cmd::Reload:         return tr_wx("menu.cmd.reload");
        case cmds::Cmd::NavBack:        return tr_wx("menu.cmd.nav_back");
        default:                        return wxEmptyString;
        }
    }

    // 菜单栏构建（初始装配与语言切换重建共用同一函数；文案全部 lang::tr()）。
    // IA（4 顶级，spec §13）：文件 / 阅读 / 视图 / 帮助。
    // 原「工具」「设置」不再单独成列：检索与阅读行为并进「阅读」，排版与显示开关并进
    // 「视图」，程序级设置（偏好/语言/高级）归「文件」。**命令一条不丢**——改前 6 个
    // 顶层里的每条 ID 在新结构里都还在（改前/改后的 sr_test_menutree 逐条对照）。
    wxMenuBar* build_menu_bar()
    {
        // 文件：文档进出（打开 / 最近 / 关闭 / 主页 / 书籍信息）→ 程序级设置（偏好 /
        // 语言 / 高级）→ 输出（截图）→ 退出。
        auto* menuFile = new wxMenu();
        menuFile->Append(IDM_PORT_OPEN, tr_wx("menu.file.open"));
        m_recentMenu = new wxMenu();
        menuFile->AppendSubMenu(m_recentMenu, tr_wx("home.section.recent"));
        // §13 的「关闭」= 关闭当前书（与 Ctrl+W 同一命令，原在「视图 ▸ 标签」组里）。
        menuFile->Append(IDM_PORT_TAB_CLOSE, tr_wx("menu.tab.close"));
        menuFile->AppendSeparator();
        menuFile->Append(IDM_PORT_HOME, tr_wx("menu.file.home"));
        menuFile->Append(IDM_PORT_BOOKINFO, tr_wx("menu.tools.bookinfo"));
        menuFile->AppendSeparator();
        menuFile->Append(IDM_PORT_PREFS, tr_wx("menu.settings.preferences"));
        // 语言同样互斥：单选项 + 勾选态按 g_cfg.ui_lang（0/1/2）同步。
        auto* menuLang = new wxMenu();
        menuLang->AppendRadioItem(5111, tr_wx("menu.settings.lang_auto"));
        menuLang->AppendRadioItem(5112, tr_wx("menu.settings.lang_zh"));
        menuLang->AppendRadioItem(5113, tr_wx("menu.settings.lang_en"));
        menuFile->AppendSubMenu(menuLang, tr_wx("menu.settings.language"));
        menuFile->Append(IDM_PORT_ADVANCED, tr_wx("menu.settings.advanced"));
        menuFile->AppendSeparator();
        menuFile->Append(IDM_PORT_SHOT, tr_wx("menu.view.shot"));
        menuFile->AppendSeparator();
        menuFile->Append(IDM_PORT_EXIT, tr_wx("menu.file.exit"));

        // 阅读：目录 → 检索与导航 → 滚屏行为 → 统计（原「工具」整组并入这里）。
        auto* menuReading = new wxMenu();
        menuReading->AppendCheckItem(5121, tr_wx("menu.view.toc"));
        menuReading->AppendSeparator();
        menuReading->Append(IDM_PORT_FIND, tr_wx("menu.find"));
        menuReading->Append(IDM_PORT_FIND_FULL, tr_wx("menu.find_full"));
        menuReading->Append(IDM_PORT_GOTO, tr_wx("menu.tools.goto"));
        menuReading->Append(IDM_PORT_PALETTE, tr_wx("menu.tools.palette"));
        // SIMP-9：正文链接返回上一位置（与 Alt+Left 同一命令；脚注弹窗预览不压栈）。
        menuReading->Append(5015, view_label(cmds::Cmd::NavBack));
        menuReading->AppendSeparator();
        menuReading->AppendCheckItem(IDM_PORT_AUTOSCROLL, tr_wx("menu.autoscroll"));
        menuReading->AppendCheckItem(IDM_PORT_AUTOSCROLL_PAUSE, tr_wx("menu.autoscroll_pause"));
        menuReading->Append(5148, tr_wx("menu.autoscroll_faster"));
        menuReading->Append(5149, tr_wx("menu.autoscroll_slower"));
        // 平滑滚动属于显示行为，与滚屏同为「阅读时的动效」，不再单独成组。
        menuReading->AppendCheckItem(5147, tr_wx("menu.reading.smooth_scroll"));
        menuReading->AppendSeparator();
        menuReading->Append(IDM_PORT_STATS, tr_wx("menu.settings.stats"));

        // 视图：排版（调整 / 排版 / 布局）→ 重排 → 主题与字体 → 显示开关 → 全屏。
        auto* menuView = new wxMenu();
        // 排版调整：显式白名单 12 项（按字号 / 行距 / 宽度 / 缩放分组）。
        auto* menuAdjust = new wxMenu();
        static const CmdEntry kAdjustEntries[] = {
            { 5001, cmds::Cmd::FontBigger },       { 5002, cmds::Cmd::FontSmaller },
            { 5003, cmds::Cmd::FontReset },
            { 5004, cmds::Cmd::LineHeightUp },     { 5005, cmds::Cmd::LineHeightDown },
            { 5006, cmds::Cmd::LineHeightReset },
            { 5007, cmds::Cmd::WidthBigger },      { 5008, cmds::Cmd::WidthSmaller },
            { 5009, cmds::Cmd::WidthReset },
            { 5010, cmds::Cmd::ZoomBigger },       { 5011, cmds::Cmd::ZoomSmaller },
            { 5012, cmds::Cmd::ZoomReset },
        };
        for (size_t i = 0; i < sizeof(kAdjustEntries) / sizeof(kAdjustEntries[0]); ++i) {
            if (i > 0 && i % 3 == 0) menuAdjust->AppendSeparator();
            menuAdjust->Append(kAdjustEntries[i].id, view_label(kAdjustEntries[i].cmd));
            if (kAdjustEntries[i].cmd == cmds::Cmd::LineHeightReset) {
                // 行距档位紧跟连续调节：加/减/复位与紧凑/标准/宽松是同一件事的两种操作
                // 方式，放同一个子菜单里才不会「点了档位再按加号，两个入口各说一套」。
                // 下面紧跟的 Separator 会断开 radio 组，不会和宽度组串成一串。
                menuAdjust->AppendRadioItem(5151, tr_wx("layout.line_compact"));
                menuAdjust->AppendRadioItem(5152, tr_wx("layout.line_normal"));
                menuAdjust->AppendRadioItem(5153, tr_wx("layout.line_loose"));
            }
        }
        menuView->AppendSubMenu(menuAdjust, tr_wx("menu.reading.adjust"));
        // D7 排版二级子菜单：段距 / 首行缩进 / 两端对齐 / 字号覆盖 / 字体覆盖。
        auto* menuTypeset = new wxMenu();
        menuTypeset->AppendCheckItem(5141, tr_wx("layout.para_space"));
        menuTypeset->AppendCheckItem(5142, tr_wx("layout.indent"));
        menuTypeset->AppendCheckItem(5143, tr_wx("layout.justify"));
        menuTypeset->AppendCheckItem(5144, tr_wx("layout.override_size"));
        menuTypeset->AppendCheckItem(5145, tr_wx("layout.override_font"));
        // 页边距三档（单选组）：「中」= 16px = 旧硬编码值，与改前完全一致。
        // 行距三档不在这里——它跟「行距 +/−/复位」放在「排版调整」里。
        menuTypeset->AppendSeparator();
        menuTypeset->AppendRadioItem(5161, tr_wx("layout.margin_narrow"));
        menuTypeset->AppendRadioItem(5162, tr_wx("layout.margin_medium"));
        menuTypeset->AppendRadioItem(5163, tr_wx("layout.margin_wide"));
        menuView->AppendSubMenu(menuTypeset, tr_wx("menu.reading.typeset"));
        // 页面布局：四单选（互斥）→ 竖排 / FXL 双页 / 连续 → 分页 / 漫画。
        auto* menuLayout = new wxMenu();
        menuLayout->AppendRadioItem(5131, tr_wx("menu.reading.layout_single"));
        menuLayout->AppendRadioItem(5132, tr_wx("menu.reading.layout_facing"));
        menuLayout->AppendRadioItem(5133, tr_wx("menu.reading.layout_book"));
        menuLayout->AppendRadioItem(5134, tr_wx("menu.reading.layout_comic"));
        menuLayout->AppendSeparator();
        menuLayout->AppendCheckItem(5126, tr_wx("menu.reading.vertical"));
        menuLayout->AppendCheckItem(5127, tr_wx("menu.reading.fxl_dual"));
        menuLayout->AppendCheckItem(5135, tr_wx("menu.reading.continuous"));
        menuLayout->AppendSeparator();
        menuLayout->AppendCheckItem(IDM_PORT_PAGEMODE, tr_wx("dlg.prefs.paged_mode"));
        menuLayout->AppendCheckItem(IDM_PORT_COMIC_RTL, tr_wx("menu.comic_rtl"));
        menuLayout->AppendCheckItem(IDM_PORT_COMIC_FIT, tr_wx("menu.comic_fit_width"));
        menuView->AppendSubMenu(menuLayout, tr_wx("menu.reading.layout"));
        // 重排（F5）：阅读中最常按的动作，与排版同组、一级可见。
        menuView->Append(5013, view_label(cmds::Cmd::Reload));
        menuView->AppendSeparator();
        // 主题是互斥状态：单选项 + 勾选态由 RefreshMenuChecks 按 theme::id() 同步。
        auto* menuTheme = new wxMenu();
        menuTheme->AppendRadioItem(5101, tr_wx("theme.light"));
        menuTheme->AppendRadioItem(5102, tr_wx("theme.sepia"));
        menuTheme->AppendRadioItem(5103, tr_wx("theme.dark"));
        menuTheme->AppendRadioItem(5104, tr_wx("theme.green"));
        menuTheme->AppendRadioItem(5105, tr_wx("theme.contrast"));
        menuView->AppendSubMenu(menuTheme, tr_wx("menu.view.theme"));
        menuView->Append(IDM_PORT_FONT, tr_wx("menu.settings.choose_font"));
        menuView->AppendSeparator();
        menuView->AppendCheckItem(5122, tr_wx("menu.view.statusbar"));
        menuView->Append(IDM_PORT_STATUS_FIELDS,
                         wxString::FromUTF8(lang::tr_or("menu.view.status_fields",
                                                        "状态栏字段…")));
        menuView->AppendCheckItem(5124, tr_wx("menu.view.scrollbar"));
        // 标签页：关闭项已归「文件 ▸ 关闭」，这里只留切换与总开关（不在两处重复）。
        auto* menuTabs = new wxMenu();
        menuTabs->Append(IDM_PORT_TAB_NEXT, tr_wx("menu.tab.next"));
        menuTabs->Append(IDM_PORT_TAB_PREV, tr_wx("menu.tab.prev"));
        menuTabs->AppendSeparator();
        menuTabs->AppendCheckItem(IDM_PORT_TABS_TOGGLE, tr_wx("menu.tab.enable"));
        menuView->AppendSubMenu(menuTabs, tr_wx("menu.top.tabs"));
        menuView->AppendCheckItem(5123, tr_wx("menu.view.menubar"));
        // 全屏：瞬时态而非勾选设置（退出即按用户原有面板设置复原），故用普通项。
        menuView->Append(5164, tr_wx("menu.view.fullscreen"));

        // 帮助：快捷键帮助 → 关于。
        auto* menuHelp = new wxMenu();
        menuHelp->Append(IDM_PORT_KEYHELP, tr_wx("menu.help.shortcuts"));
        menuHelp->AppendSeparator();
        menuHelp->Append(IDM_PORT_ABOUT, tr_wx("menu.file.about"));

        auto* bar = new wxMenuBar();
        bar->Append(menuFile, tr_wx("menu.top.file"));
        bar->Append(menuReading, tr_wx("menu.top.reading"));
        bar->Append(menuView, tr_wx("menu.top.view"));
        bar->Append(menuHelp, tr_wx("menu.top.help"));
        return bar;
    }

    // 语言切换后重建整个菜单栏（cmds::Ui.rebuild_menus 槽位）。SetMenuBar 换挂时
    // 旧菜单栏由 wxFrame 释放；菜单事件绑定在 frame 上（BindMenuHandlers），重建后
    // 无需重绑。重建后依次：宿主 menubar 指针换新 → 恢复菜单栏显隐 → 按持久化
    // 配置恢复各勾选态（面板四开关/滚屏/漫画/E1 三模式）→ 重建最近书目 →
    // 加速器表与菜单快捷键标签回显 → 触发一次重绘。
    void rebuild_menu_bar(wxFrame* frame)
    {
        // 旧的 wxMenu 树即将被替换：先收掉可能展开的弹层，避免悬挂模型指针。
        uimenu::close_all();
        if (m_uiBar) m_uiBar->CloseMenu();
        // 原生栏从未挂到 frame（只作数据模型），旧模型归本壳自己释放。
        frame->SetMenuBar(nullptr);
        delete m_bar;
        m_bar = build_menu_bar();
        ui_portable::attach_menu_bar(m_bar);
        RefreshMenuChecks();
        RebuildRecentMenu();
        frame->SetAcceleratorTable(build_accel_table(m_bar));
        sync_accel_labels(m_bar);
        if (m_uiBar) {
            m_uiBar->SetModel(m_bar);
            m_uiBar->SetGlobalKeySink([frame](wxKeyEvent& ke) {
                return dispatch_gesture_key(ke, frame->GetEventHandler());
            });
            m_uiBar->Show(g_cfg.displayMenuBar);
            m_uiBar->ApplyTheme();
            frame->Layout();
        }
        frame->Refresh();
    }

    // v2：面板开关勾选态与 g_cfg 同步（目录/状态栏/滚动条/菜单栏）。
    void RefreshMenuChecks()
    {
        if (!m_bar) return;
        auto check = [&](int id, bool on) {
            if (wxMenuItem* it = m_bar->FindItem(id)) it->Check(on);
        };
        auto enable = [&](int id, bool on) {
            if (wxMenuItem* it = m_bar->FindItem(id)) it->Enable(on);
        };
        check(5121, g_cfg.displayTOC);
        check(5122, g_cfg.displayStatusBar);
        check(5123, g_cfg.displayMenuBar);
        check(5124, g_cfg.displayScrollBar);
        check(IDM_PORT_PAGEMODE, g_cfg.page_mode == 1);
        // 旧「分页模式」勾选与 5135 同轴：竖排书禁用（同上）。
        enable(IDM_PORT_PAGEMODE, !ui_portable::reading_vertical_active());
        // 平滑滚动 + 自动滚屏组（滚屏未开启时暂停 / 加减速置灰）。
        check(5147, g_cfg.enableScrollAnimation);
        check(IDM_PORT_AUTOSCROLL, g_cfg.autoscroll_px > 0);
        check(IDM_PORT_AUTOSCROLL_PAUSE, ui_portable::g_host.active->autoScroll.manual_paused());
        enable(IDM_PORT_AUTOSCROLL_PAUSE, g_cfg.autoscroll_px > 0);
        enable(5148, g_cfg.autoscroll_px > 0);
        enable(5149, g_cfg.autoscroll_px > 0);
        check(IDM_PORT_COMIC_RTL, g_cfg.comic_rtl);
        check(IDM_PORT_COMIC_FIT, g_cfg.comic_fit_width);
        // D7 排版二级子菜单：段距 / 缩进 / 两端对齐 / 字号覆盖 / 字体覆盖。
        check(5141, g_cfg.paragraph_spacing_px > 0);
        check(5142, g_cfg.first_line_indent_em > 0);
        check(5143, g_cfg.text_align_justify);
        check(5144, g_cfg.body_font_override);
        check(5145, g_cfg.body_font_family_override);
        // 排版预设：按当前值反推档位；值不在档位上时全不勾（不谎报当前档）。
        check(5151, std::fabs(g_cfg.line_height - 1.50f) < 0.005f);
        check(5152, std::fabs(g_cfg.line_height - 1.70f) < 0.005f);
        check(5153, std::fabs(g_cfg.line_height - 1.875f) < 0.005f);
        check(5161, g_cfg.body_margin_px == 8);
        check(5162, g_cfg.body_margin_px == 16);
        check(5163, g_cfg.body_margin_px == 28);
        // E1 阅读视图三模式 + A4 页布局单选组：优先取当前标签的内存态（按书分节、关标签
        // 才落盘），否则读磁盘持久态（启动期宿主未建）。旧实现只读磁盘，点击后勾选态
        // 常常不跟着变。漫画 RTL·适宽仅在漫画模式可用（其余置灰）。
        const reading::ReadingViewPrefs vp = ui_portable::g_host.active->viewPrefsLoaded
            ? ui_portable::g_host.active->viewPrefs
            : reading::ReadingViewPrefs::load();
        const int layoutMode = std::clamp(vp.layout_mode, 0, 3);
        // 方案 A：流式书连续模式恒单栏——双页单选既无效也不代表当前呈现，
        // 勾选态回落到「单页」并置灰；分页模式下双页照常可用。
        const bool flowCont = ui_portable::reading_flow_continuous_active();
        check(5131, flowCont || layoutMode == 0);
        check(5132, !flowCont && layoutMode == 1);
        check(5133, !flowCont && layoutMode == 2);
        check(5134, !flowCont && layoutMode == 3);
        check(5126, vp.vertical);
        check(5127, vp.fxl_dual);
        check(5135, vp.continuous);   // 分页设计 B：连续/分页正交轴
        // 竖排流式书走独立横滚渲染（paint_vertical_reading），连续轴无意义：
        // 菜单置灰表示明确不支持（方案 A 收尾，文档见 handoff §15）。
        enable(5135, !ui_portable::reading_vertical_active());
        enable(5132, !flowCont);
        enable(5133, !flowCont);
        enable(5134, !flowCont);
        enable(IDM_PORT_COMIC_RTL, layoutMode == 3);
        enable(IDM_PORT_COMIC_FIT, layoutMode == 3);
        // S-2：多标签页总开关——关闭时标签栏隐藏、标签切换项置灰（关闭标签仍可用：
        // 单标签视图下等价于「关闭当前书回首页」）。
        check(IDM_PORT_TABS_TOGGLE, g_cfg.enable_tabs);
        enable(IDM_PORT_TAB_NEXT, g_cfg.enable_tabs);
        enable(IDM_PORT_TAB_PREV, g_cfg.enable_tabs);
        // 主题（5101..）与语言（5111..）单选组：按当前生效值回填，否则用户看不出
        // 现在是哪一套主题 / 哪一种语言（改前这两组是普通项，永远没有勾）。
        // 单选组必须先全清再置一：wx 的 Check() 不会像用户点击那样自动取消同组
        // 其他项，只置一会在切换两次之后出现两个勾。
        for (int i = 0; i < 5; ++i) check(5101 + i, 5101 + i == 5101 + theme::id());
        for (int i = 0; i < 3; ++i) check(5111 + i, 5111 + i == 5111 + g_cfg.ui_lang);
        // 「书籍特性」只在有书时可用——与画布右键的 inBook 判据保持一致；无书
        // 打开只会得到一张空白展示页。
        enable(IDM_PORT_BOOKINFO,
               ui_portable::g_host.active && ui_portable::g_host.active->book &&
               !ui_portable::g_host.active->homeActive);
    }

    // 最近书目缓存：TTL 30 秒。stats_load 会同步读盘（stats_model::load），
    // 原来每展开一次菜单就打一次盘。
    static constexpr int kRecentCacheTtlMs = 30000;

    void WarmRecentCache()
    {
        ui_portable::StatsData sd;
        ui_portable::stats_load(sd);
        m_recentCache.books = sd.books;
        m_recentCache.todayNum = sd.todayNum;
        m_recentCache.stamp = std::chrono::steady_clock::now();
        m_recentCache.valid = true;
    }

    bool RecentCacheStale() const
    {
        if (!m_recentCache.valid) return true;
        const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - m_recentCache.stamp).count();
        return age > kRecentCacheTtlMs;
    }

    // 重建"最近书目"子菜单。**只读缓存，不读盘**：缓存永远是「上一次成功读取的
    // 快照」，过期就在后台刷一次，菜单这次仍用旧快照——宁可列表旧 30 秒，也不
    // 让展开菜单这一帧被磁盘 IO 拖住。缓存从未建立（启动首帧）才同步读一次。
    void RebuildRecentMenu()
    {
        if (!m_recentMenu) return;
        const bool coldStart = !m_recentCache.valid;
        if (coldStart) WarmRecentCache();

        // wxMenu 无 DeleteAllItems：逐条销毁既有条目后重建。
        wxMenuItemList& items = m_recentMenu->GetMenuItems();
        while (!items.IsEmpty()) {
            wxMenuItem* item = items.GetFirst()->GetData();
            m_recentMenu->Destroy(item);
        }
        m_recentPaths.clear();

        std::vector<ui_portable::BookStat> books = m_recentCache.books;
        const int todayNum = m_recentCache.todayNum;
        std::sort(books.begin(), books.end(),
                  [](const ui_portable::BookStat& a, const ui_portable::BookStat& b) {
                      return a.lastOpenUs > b.lastOpenUs;
                  });

        const size_t limit = 10;
        for (const auto& b : books) {
            if (m_recentPaths.size() >= limit) break;
            if (b.path.empty()) continue;

            // 菜单是原生 wx 控件：home_meta_line 带 HTML 实体，不适合直接用；
            // 这里取原始格式化结果拼纯文本，& 转义为 wx 助记符字面量 &&。
            std::string meta;
            const std::string rel = ui_portable::stats_fmt_relative(b.lastOpenUs, todayNum);
            const std::string dur = ui_portable::stats_fmt_duration(b.totalSec);
            if (!b.author.empty()) meta = b.author;
            if (!rel.empty()) meta += (meta.empty() ? "" : " · ") + rel;
            if (!dur.empty() && dur != std::string(lang::tr("stats.dur.zero")))
                meta += (meta.empty() ? "" : " · ") + dur;

            auto wx_text = [](const std::string& s) {
                std::string out;
                out.reserve(s.size());
                for (char c : s) { out += c; if (c == '&') out += '&'; }
                return wxString::FromUTF8(out.c_str());
            };
            wxString label = wx_text(b.title);
            if (!meta.empty()) label += wxString::FromUTF8("  · ") + wx_text(meta);

            m_recentMenu->Append(IDM_RECENT_BASE + static_cast<int>(m_recentPaths.size()), label);
            m_recentPaths.push_back(b.path);
        }
        if (m_recentPaths.empty()) {
            wxMenuItem* empty = m_recentMenu->Append(
                wxID_ANY,
                wxString::FromUTF8(std::string(lang::tr_or("home.recent.empty", "（暂无最近书目）")).c_str()));
            if (empty) empty->Enable(false);
        }

        // 过期就排一次后台刷新：CallAfter 在本帧事件之后执行，不阻塞任何一帧。
        // 刷新只更缓存、不重建正在展开的子菜单（重建会销毁条目，弹层仍持有旧指针）。
        if (!coldStart && RecentCacheStale()) {
            CallAfter([this] {
                if (RecentCacheStale()) WarmRecentCache();
            });
        }
    }

    void BindMenuHandlers(wxFrame& frame)
    {
        frame.Bind(wxEVT_MENU, [this, &frame](wxCommandEvent& e) {
            const int id = e.GetId();

            // 自绘顶栏：Alt+助记键打开顶级菜单 / F10 聚焦顶栏。
            if (id == IDM_UI_MENU_FOCUS) {
                if (m_uiBar && m_uiBar->IsShown()) m_uiBar->FocusBar();
                return;
            }
            if (id >= IDM_UI_MENU_BASE && id < IDM_UI_MENU_FOCUS) {
                if (m_uiBar && m_uiBar->IsShown())
                    m_uiBar->ToggleMenu(id - IDM_UI_MENU_BASE);
                return;
            }

            // 最近书目动态条目：ID → 路径表直开（菜单打开时重建，见 RebuildRecentMenu）。
            if (id >= IDM_RECENT_BASE && id <= IDM_RECENT_MAX) {
                const size_t idx = static_cast<size_t>(id - IDM_RECENT_BASE);
                if (idx < m_recentPaths.size()) ui_portable::open_book(m_recentPaths[idx]);
                return;
            }

            switch (id) {
            case IDM_PORT_OPEN:   ui_portable::open_file_dialog(); return;
            case IDM_PORT_HOME:   ui_portable::show_homepage();    return;
            case IDM_PORT_EXIT:   frame.Close(true);               return;
            case IDM_PORT_FIND:   ui_portable::open_find_bar();    return;
            case IDM_PORT_FIND_FULL: ui_portable::open_find_full(); return;
            case IDM_PORT_PALETTE:   ui_portable::open_palette();    return;
            case IDM_PORT_GOTO:      goto_open();                    return;
            case IDM_PORT_SHOT:   ui_portable::screenshot_to_file(); return;
            case IDM_PORT_PREFS:  ui_portable::show_preferences_dialog(); return;
            case IDM_PORT_ADVANCED: ui_portable::open_advanced_settings(); return;
            case IDM_PORT_FONT:   ui_portable::show_font_dialog(); return;
            case IDM_PORT_STATUS_FIELDS: ui_portable::show_status_fields_menu(); return;
            case IDM_PORT_STATS:  ui_portable::show_stats_dialog(); return;
            case IDM_PORT_ABOUT:  ui_portable::show_about_page();   return;
            case IDM_PORT_KEYHELP: ui_portable::show_shortcut_help_dialog(); return;
            case IDM_PORT_BOOKINFO: ui_portable::show_book_info_page(); return;
            case IDM_PORT_TAB_NEXT: CycleTab(+1);                 return;
            case IDM_PORT_TAB_PREV: CycleTab(-1);                 return;
            case IDM_PORT_TAB_CLOSE: CloseTab();                  return;
            case IDM_PORT_TABS_TOGGLE: ToggleMultiTabs();          return;
            // E1 阅读视图：竖排 / FXL 联动开关宿主切换并存 setting.toml + 重绘；
            // 页布局单选组 5131-5134 走 kCmdEntries Layout* 命令链路。
            case 5126:
                ui_portable::reading_toggle_vertical();
                ui_portable::reading_features_sync();
                ui_portable::refresh_view();
                RefreshMenuChecks();
                return;
            case 5127:
                ui_portable::reading_toggle_fxl_dual();
                ui_portable::reading_features_sync();
                ui_portable::refresh_view();
                RefreshMenuChecks();
                return;
            default: break;
            }

            // cmds::Cmd 映射表
            for (const auto& ent : kCmdEntries) {
                if (ent.id == id) {
                    cmds::execute(ent.cmd);
                    // 面板开关：命令体翻转 g_cfg 后，壳层对等显隐。
                    if (ent.cmd == cmds::Cmd::ToggleToc || ent.cmd == cmds::Cmd::ToggleScrollbar)
                        ui_portable::refresh_toc_visibility();
                    else if (ent.cmd == cmds::Cmd::ToggleStatusBar) {
                        ui_portable::apply_status_visibility();
                    }
                    else if (ent.cmd == cmds::Cmd::AutoscrollToggle ||
                             ent.cmd == cmds::Cmd::AutoscrollPause ||
                             ent.cmd == cmds::Cmd::AutoscrollFaster ||
                             ent.cmd == cmds::Cmd::AutoscrollSlower)
                        ui_portable::reading_features_sync();
                    else if (ent.cmd == cmds::Cmd::ComicRtl ||
                             ent.cmd == cmds::Cmd::ComicFitWidth)
                        ui_portable::refresh_view();
                    else if (ent.cmd == cmds::Cmd::LayoutSingle ||
                             ent.cmd == cmds::Cmd::LayoutFacing ||
                             ent.cmd == cmds::Cmd::LayoutBookView ||
                             ent.cmd == cmds::Cmd::LayoutComic)
                        ui_portable::refresh_view();   // A4：宿主 setter 已重排，补一帧落屏
                    RefreshMenuChecks();
                    return;
                }
            }
        });

        // 子菜单展开前重建最近书目（数据随阅读会话变化，避免陈旧条目）。
        frame.Bind(wxEVT_MENU_OPEN, [this](wxMenuEvent& e) {
            if (m_recentMenu && e.GetMenu() == m_recentMenu) RebuildRecentMenu();
            e.Skip();
        });
    }

    // A1-2：命令面板选中项派发——壳层命令走既有 ui_portable 入口；语义命令对齐
    // kCmdEntries 派发与面板刷新收尾，与菜单/加速器路径同口径。
    void RunPaletteEntry(wxFrame& frame, const palette::Entry& e)
    {
        if (e.kind == palette::Kind::Shell) {
            switch (e.shellId) {
            case IDM_PORT_OPEN:      ui_portable::open_file_dialog();    return;
            case IDM_PORT_HOME:      ui_portable::show_homepage();        return;
            case IDM_PORT_EXIT:      frame.Close(true);                   return;
            case IDM_PORT_FIND:      ui_portable::open_find_bar();        return;
            case IDM_PORT_FIND_FULL: ui_portable::open_find_full();       return;
            case IDM_PORT_SHOT:      ui_portable::screenshot_to_file();   return;
            case IDM_PORT_PREFS:     ui_portable::show_preferences_dialog(); return;
            case IDM_PORT_FONT:      ui_portable::show_font_dialog();      return;
            case IDM_PORT_STATUS_FIELDS: ui_portable::show_status_fields_menu(); return;
            case IDM_PORT_STATS:     ui_portable::show_stats_dialog();     return;
            case IDM_PORT_ABOUT:     ui_portable::show_about_page();       return;
            case IDM_PORT_KEYHELP:   ui_portable::show_shortcut_help_dialog(); return;
            case IDM_PORT_BOOKINFO:  ui_portable::show_book_info_page();   return;
            case IDM_PORT_TAB_NEXT:  CycleTab(+1);                        return;
            case IDM_PORT_TAB_PREV:  CycleTab(-1);                        return;
            case IDM_PORT_TAB_CLOSE:  CloseTab();                          return;
            default: return;
            }
        }
        for (const auto& ent : kCmdEntries) {
            if (ent.cmd == e.cmd) {
                cmds::execute(ent.cmd);
                if (ent.cmd == cmds::Cmd::ToggleToc || ent.cmd == cmds::Cmd::ToggleScrollbar)
                    ui_portable::refresh_toc_visibility();
                else if (ent.cmd == cmds::Cmd::ToggleStatusBar)
                    ui_portable::apply_status_visibility();
                else if (ent.cmd == cmds::Cmd::AutoscrollToggle ||
                         ent.cmd == cmds::Cmd::AutoscrollPause ||
                         ent.cmd == cmds::Cmd::AutoscrollFaster ||
                         ent.cmd == cmds::Cmd::AutoscrollSlower)
                    ui_portable::reading_features_sync();
                else if (ent.cmd == cmds::Cmd::ComicRtl ||
                         ent.cmd == cmds::Cmd::ComicFitWidth)
                    ui_portable::refresh_view();
                else if (ent.cmd == cmds::Cmd::LayoutSingle ||
                         ent.cmd == cmds::Cmd::LayoutFacing ||
                         ent.cmd == cmds::Cmd::LayoutBookView ||
                         ent.cmd == cmds::Cmd::LayoutComic)
                    ui_portable::refresh_view();   // A4：页布局单选组同链路收尾
                RefreshMenuChecks();
                return;
            }
        }
    }

    void CycleTab(int dir)
    {
        const int n = ui_portable::tab_count();
        if (n <= 1) return;
        const int cur = ui_portable::tab_active();
        const int next = (cur + dir + n) % n;
        host::tabs_switch(next);
    }

    void CloseTab()
    {
        const int n = ui_portable::tab_count();
        if (n <= 0) return;
        // 关闭当前标签；活动标签被关时由 tabs_close 负责切到邻居或回首页。
        host::tabs_close(ui_portable::tab_active());
    }

    // S-2：多标签页总开关切换（标签菜单勾选项）。宿主侧收敛/展开标签视图，
    // 随后落盘 setting.toml 并刷新菜单勾选态。
    void ToggleMultiTabs()
    {
        const bool on = !g_cfg.enable_tabs;
        host::tabs_set_mode(on);
        g_cfg.save_global();
        RefreshMenuChecks();
    }

    std::vector<wxString> m_bookArgs;   // argv 位置参数收集（带书启动）
    wxTimer m_openTimer;                // 单次定时：首帧绘制后执行 argv 带书
    wxMenuBar* m_bar = nullptr;
    UiMenuBar* m_uiBar = nullptr;       // 自绘顶栏（原生 m_bar 仅作数据源）
    wxMenu* m_recentMenu = nullptr;     // 文件菜单"最近书目"动态子菜单
    // 「最近书目」缓存：展开「文件 → 最近阅读」原来每次都 stats_load() 同步读盘。
    // 现在打开菜单只读缓存；缓存过期在后台刷（CallAfter 一次，不阻塞那一帧）。
    struct RecentCache {
        bool valid = false;
        std::chrono::steady_clock::time_point stamp{};
        std::vector<ui_portable::BookStat> books;
        int todayNum = 0;
    };
    RecentCache m_recentCache;
    std::vector<std::string> m_recentPaths;  // 动态 ID → 书籍路径（与子菜单条目同序）
    std::unique_ptr<wxLocale> m_locale; // B7：启动期本地化对象（随 App 存活）
};

} // namespace

wxIMPLEMENT_APP(SimpleReaderPortableApp);

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
namespace ui_portable {

// 测试钩子（仅取证构建）：把一个手势串走「accel::table → 菜单 ID → 菜单事件」
// 这条真实链路派发一次。加速器表本身就是从同一张表构建的，所以它证明了
// 「按这个键会到这条命令」，剩下的只有平台按键分发（不在我们能验的范围）。
int test_dispatch_gesture(const char* gesture)
{
    std::vector<cmds::KeyGesture> want;
    if (!gesture || !cmds::parse_gestures(std::string(gesture), want) || want.empty())
        return -1;
    for (std::size_t i = 0; i < accel::count(); ++i) {
        const accel::Def& d = accel::table()[i];
        std::vector<cmds::KeyGesture> gs;
        if (!cmds::parse_gestures(resolved_gesture(d), gs)) continue;
        bool match = false;
        for (const cmds::KeyGesture& g : gs)
            for (const cmds::KeyGesture& w : want)
                if (g.key == w.key && g.ctrl == w.ctrl && g.shift == w.shift && g.alt == w.alt)
                    match = true;
        if (!match) continue;
        const int id = d.shellId >= 0 ? d.shellId : cmd_menu_id(d.cmd);
        if (id < 0) return -1;
        if (wxWindow* top = wxGetTopLevelParent(g_host.statusRow)) {
            wxCommandEvent ev(wxEVT_MENU, id);
            ev.SetEventObject(top);
            top->GetEventHandler()->ProcessEventLocally(ev);
        }
        return id;
    }
    return -1;
}

} // namespace ui_portable
#endif  // SR_ENABLE_TEST_HOOKS
