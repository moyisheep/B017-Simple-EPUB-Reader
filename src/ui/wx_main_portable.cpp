// wx_main_portable.cpp — 双平台唯一 wx 入口（Windows wxMSW / Linux wxGTK3 同源）
//
// B6：wx_portable_host 提为双平台唯一宿主后，本 TU 取代旧 Win32 壳入口
// （wx_main.cpp，已归档退役）与旧 Linux 壳入口（wx_main_linux.cpp，已归档）。
// 不依赖旧窗口句柄通道 / D2D / GDI+：宿主内部经 IRenderTarget/IMetrics 中性
// 边界使用 Skia/Software 光栅后端完成章节排版与上屏。
//
// 未在中性宿主落地的旧 Win 功能在对应菜单以禁用态（置灰 + 批次标注）呈现，
// 不做静默丢失；补齐批次见 docs/wx-crossplatform-plan.md §2.7 功能核对表。

#include "wx_portable_host.h"

#include "AppSettings.h"
#include "ReadingRecorder.h"
#include "Commands.h"       // B2：命令语义层（菜单事件 → cmds::execute）
#include "HostContract.h"   // B2：中性宿主契约（命令面 host::*）
#include "Theme.h"
#include "Lang.h"
#include "Platform.h"      // B7：exe_dir / 平台边界
#include "DebugLog.h"      // N1：SetAppearance 非 Ok 结果排障轨迹（SR_DEBUG 门控）

#include <wx/wx.h>
#include <wx/cmdline.h>
#include <wx/filedlg.h>
#include <wx/statusbr.h>
#include <wx/intl.h>
#include <wx/image.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include <iterator>

AppSettings g_cfg;
std::unique_ptr<ReadingRecorder> g_recorder;

// B3 壳侧中性槽（未注册前为空操作；状态栏对等文案接到帧级 wxStatusBar）
std::function<void()> g_menu_sync_sink = nullptr;
std::function<void(const std::string& text)> g_status_text_sink = nullptr;
std::function<void(int kind, bool on)> g_timer_sink = nullptr;

namespace {

// 壳层本地命令 ID（与退役旧壳 Win32 ID 段隔离）。
enum {
    IDM_PORT_OPEN = 19001,
    IDM_PORT_HOME,
    IDM_PORT_EXIT,
    IDM_PORT_FIND,
    IDM_PORT_IMAGE,
    IDM_PORT_SHOT,
    IDM_PORT_PREFS,
    IDM_PORT_STATS,
    IDM_PORT_BM_ADD = 19009,
    IDM_PORT_BM_MANAGER,      // v2：书签管理对话框 19010
    // B8：字体族选择对话框（启用项；ID 落在 DISABLED_BASE 之下，不走禁用占位段）。
    IDM_PORT_FONT = 19011,
    IDM_PORT_TAB_NEXT = 19012,
    IDM_PORT_TAB_PREV,
    IDM_PORT_TAB_CLOSE,
    IDM_PORT_BM_FIRST = 19020, // 动态书签条目自该下标起（< DISABLED_BASE）
    // ---- 禁用态占位（未落地旧功能；补齐批次见计划文档 §2.7） ----
    IDM_PORT_DISABLED_BASE = 19100,
    IDM_PORT_AUTOSCROLL = IDM_PORT_DISABLED_BASE,
    IDM_PORT_PAGEMODE,
    IDM_PORT_COMIC_RTL,
    IDM_PORT_COMIC_FIT,
    IDM_PORT_GLOBALCSS,
    IDM_PORT_PREVIEW,
    IDM_PORT_TYPOGRAPHY,
    IDM_PORT_ABOUT,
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
    { 5124, cmds::Cmd::ToggleScrollbar },
};

// 文件过滤器（BookFactory 支持的扩展名清单，与退役旧壳打开对话框同款）
const char* const kOpenFilter =
    "支持的格式 (*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;"
    "*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr)"
    "|*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;"
    "*.md;*.chm;*.cbz;*.cbr"
    "|所有文件 (*.*)|*.*";

// 追加禁用态菜单项（未落地功能占位；不接命令处理器）。
void AppendDisabled(wxMenu* menu, int id, const wxString& label)
{
    wxMenuItem* item = menu->Append(id, label);
    if (item) item->Enable(false);
}

// N1：主题预设 → wx 应用外观映射。深底浅字预设（夜间 / 高对比）→ Dark；
// 其余（白天/棕褐/豆沙绿）→ Light。正文与面板颜色仍走现有 Theme token 体系，
// 此处只驱动 wx 自带控件（标题栏 / 菜单栏 / 状态栏 / 对话框 / 目录树等）的明暗。
// 纯 wx API（wxApp::SetAppearance），不含任何平台特定调用。
wxApp::Appearance appearance_for_theme()
{
    const int preset = theme::id();
    return (preset == theme::DARK || preset == theme::CONTRAST)
        ? wxApp::Appearance::Dark
        : wxApp::Appearance::Light;
}

// 按当前主题同步 wx 应用外观。非 Ok 结果（如 MSW 已有顶层窗口后运行期切换返回
// CannotChange）仅留 SR_DEBUG 轨迹，不抛错、不回退到平台 API。
void sync_wx_appearance()
{
    if (!wxTheApp) return;
    const auto result = wxTheApp->SetAppearance(appearance_for_theme());
    if (result != wxApp::AppearanceResult::Ok)
        sr_dbg("N1 SetAppearance non-Ok result=" + std::to_string(static_cast<int>(result)));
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

    bool OnInit() override {
        if (!wxApp::OnInit()) return false;   // 基类内完成命令行解析

        // B7：启动期本地化（跟随系统语言 + UTF-8 locale）；wxLocale 对象随 App 存活。
        m_locale = std::make_unique<wxLocale>();
        m_locale->Init(wxLANGUAGE_DEFAULT);

        // 全局设置 + 多语言（与退役旧壳启动序一致：先读配置，再主题/语言）。
        g_cfg.load_global();
        theme::apply(g_cfg.theme_id);
        if (g_cfg.ui_lang == 1) lang::set_preferred("zh-CN");
        else if (g_cfg.ui_lang == 2) lang::set_preferred("en-US");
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
        apply_app_icon(frame);

        // 退出前：先按契约释放宿主引擎/目标/指标并停定时器，再回写窗口记忆与全局设置。
        frame->Bind(wxEVT_CLOSE_WINDOW, [this, frame](wxCloseEvent& e) {
            host::destroy_host();
            if (frame->IsMaximized()) {
                g_cfg.save_window_rect(-1, -1, -1, -1, true);
            } else {
                const wxRect r = frame->GetRect();
                g_cfg.save_window_rect(r.GetX(), r.GetY(), r.GetWidth(), r.GetHeight(), false);
            }
            g_cfg.save_global();
            e.Skip();
        });

        // ---- 菜单栏装配（文件/视图/书签/设置/标签五组；v2 常用前置、低频子菜单收纳） ----
        auto* menuFile = new wxMenu();
        menuFile->Append(IDM_PORT_OPEN, L"打开(&O)...\tCtrl+O");
        menuFile->Append(IDM_PORT_HOME, L"回到主页\tF6");
        menuFile->AppendSeparator();
        AppendDisabled(menuFile, IDM_PORT_ABOUT, L"关于 SimpleReader(&A)");
        menuFile->AppendSeparator();
        menuFile->Append(IDM_PORT_EXIT, L"退出(&X)\tCtrl+Q");

        auto* menuView = new wxMenu();
        menuView->Append(IDM_PORT_FIND, L"查找(&F)\tCtrl+F");
        menuView->Append(IDM_PORT_IMAGE, L"图片窗(&I)");
        menuView->Append(IDM_PORT_SHOT, L"截图(&S)");
        menuView->AppendSeparator();
        // 面板开关（勾选态随 g_cfg 同步）。
        menuView->AppendCheckItem(5121, L"目录(&T)");
        menuView->AppendCheckItem(5122, L"状态栏(&S)");
        menuView->AppendCheckItem(5124, L"滚动条");
        menuView->AppendCheckItem(5123, L"菜单栏(&M)\tF11");
        menuView->AppendSeparator();
        // 排版调节平铺（不嵌套，两击内可达）。
        for (const auto& e : kCmdEntries) {
            if (e.cmd >= cmds::Cmd::FontBigger && e.cmd <= cmds::Cmd::Reload)
                menuView->Append(e.id, view_label(e.cmd));
        }
        menuView->AppendSeparator();
        auto* menuTheme = new wxMenu();
        menuTheme->Append(5101, L"白天");
        menuTheme->Append(5102, L"棕褐");
        menuTheme->Append(5103, L"夜间");
        menuTheme->Append(5104, L"豆沙绿");
        menuTheme->Append(5105, L"高对比");
        menuView->AppendSubMenu(menuTheme, L"主题");
        auto* menuLang = new wxMenu();
        menuLang->Append(5111, L"跟随系统");
        menuLang->Append(5112, L"简体中文");
        menuLang->Append(5113, L"English");
        menuView->AppendSubMenu(menuLang, L"语言");
        // 未落地旧功能：禁用态占位（补齐批次见计划文档 §2.7）。
        menuView->AppendSeparator();
        AppendDisabled(menuView, IDM_PORT_AUTOSCROLL, L"自动滚屏（未实现·B7）");
        AppendDisabled(menuView, IDM_PORT_PAGEMODE,   L"分页模式（未实现·B7）");
        AppendDisabled(menuView, IDM_PORT_COMIC_RTL,  L"漫画右开（未实现·B8）");
        AppendDisabled(menuView, IDM_PORT_COMIC_FIT,  L"漫画适宽（未实现·B8）");

        m_menuBookmarks = new wxMenu();
        RebuildBookmarkMenu();

        auto* menuSettings = new wxMenu();
        menuSettings->Append(IDM_PORT_PREFS, L"偏好设置(&P)...");
        menuSettings->Append(IDM_PORT_STATS, L"阅读统计(&S)...");
        menuSettings->AppendSeparator();
        menuSettings->Append(IDM_PORT_FONT,
            wxString::FromUTF8(std::string(lang::tr("menu.settings.choose_font")).c_str()));
        AppendDisabled(menuSettings, IDM_PORT_GLOBALCSS,   L"全局 CSS / 书目 CSS 开关（未实现·B7）");
        AppendDisabled(menuSettings, IDM_PORT_PREVIEW,       L"悬停 / 点击预览（未实现·B7）");
        AppendDisabled(menuSettings, IDM_PORT_TYPOGRAPHY,    L"排版参数…（未实现·B7）");

        auto* menuTabs = new wxMenu();
        menuTabs->Append(IDM_PORT_TAB_NEXT, L"下一标签\tCtrl+Tab");
        menuTabs->Append(IDM_PORT_TAB_PREV, L"上一标签\tCtrl+Shift+Tab");
        menuTabs->Append(IDM_PORT_TAB_CLOSE, L"关闭当前标签\tCtrl+W");

        m_bar = new wxMenuBar();
        m_bar->Append(menuFile, L"文件(&F)");
        m_bar->Append(menuView, L"视图(&V)");
        m_bar->Append(m_menuBookmarks, L"书签(&B)");
        m_bar->Append(menuSettings, L"设置(&S)");
        m_bar->Append(menuTabs, L"标签(&T)");
        frame->SetMenuBar(m_bar);
        RefreshMenuChecks();

        // 帧级 wxStatusBar；v2 三段：0=瞬时消息 / 1=当前章 / 2=进度与排版元信息。
        // 命令层 status 槽与中性 g_status_text_sink 两路文案均落第 0 段。
        auto* statusBar = frame->CreateStatusBar(3);
        statusBar->SetFieldsCount(3);
        const int sbWidths[] = { -1, 180, 180 };
        statusBar->SetStatusWidths(3, sbWidths);
        g_status_text_sink = [statusBar](const std::string& text) {
            if (statusBar) statusBar->SetStatusText(wxString::FromUTF8(text));
        };

        if (!ui_portable::create_host(frame)) {
            delete frame;
            return false;
        }
        ui_portable::attach_status_bar(statusBar);
        ui_portable::attach_menu_bar(m_bar);
        ui_portable::set_bookmarks_changed_sink([this] { RebuildBookmarkMenu(); });
        // N1：宿主内直接套用主题（偏好对话框）后，回壳层同步 wx 外观。
        ui_portable::set_theme_changed_sink([this] { sync_wx_appearance(); });

        // B2：命令层 Ui 钩子注册。已接线槽位转 portable host；未实现回调按
        // 空操作跳过（沿用 Commands.h 既有约定）。
        cmds::set_ui(cmds::Ui{
            [](bool) { sync_wx_appearance(); ui_portable::apply_theme_and_relayout(); },  // after_theme_change
            [] { host::reload(); },                                 // doc_reload
            [] { },                                                 // doc_nav_back（D4）
            [] { ui_portable::refresh_view(); },                     // refresh_doc_view
            [] { ui_portable::layout_host(); },                      // layout_host
            [this](bool show) { if (m_bar) m_bar->Show(show); },    // show_menubar
            [](bool) { },                                           // scroll_timer（B4）
            [](bool) { },                                           // framerate_timer（B4）
            [] { },                                                 // rebuild_global_css
            [] { },                                                 // font_cache_refresh
            [] { },                                                 // sync_menu_state
            [this] { RebuildBookmarkMenu(); },                      // rebuild_menus
            [] { ui_portable::show_homepage(); },                   // homepage_rebuild
            [statusBar](const char* text) { if (statusBar) statusBar->SetStatusText(wxString::FromUTF8(text)); },
            [] { host::zoom_reset(); },                             // view_reset_zoom
            [](bool) { },                                           // enable_choose_font
        });

        BindMenuHandlers(*frame);

        frame->Show(true);
        ui_portable::layout_host();

        // ---- 命令行带书启动（相对/绝对路径均可，交 BookFactory 处理）。
        //      单次 wxTimer 推迟到事件循环首帧绘制完成之后。----
        if (!m_bookArgs.empty()) {
            m_openTimer.SetOwner(this);
            m_openTimer.StartOnce(60);
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
                for (const wxString& path : m_bookArgs) {
                    const std::string path8(path.utf8_str());
                    if (!ui_portable::open_book(path8))
                        wxLogError(wxString::FromUTF8("无法打开书籍文件：%s"), path);
                }
            });
        }

        return true;
    }

private:
    // B7：应用图标 bundle（app.ico 随可执行文件同目录部署；加载失败静默跳过）。
    void apply_app_icon(wxFrame* frame)
    {
        const std::string ico = plat::exe_dir() + "app.ico";
        wxIcon icon(wxString::FromUTF8(ico), wxBITMAP_TYPE_ICO);
        if (!icon.IsOk()) return;
        wxIconBundle bundle;
        bundle.AddIcon(icon);
        frame->SetIcons(bundle);
    }

    static wxString view_label(cmds::Cmd cmd)
    {
        switch (cmd) {
        case cmds::Cmd::FontBigger:     return L"字号放大\tCtrl+=";
        case cmds::Cmd::FontSmaller:    return L"字号缩小\tCtrl+-";
        case cmds::Cmd::FontReset:      return L"字号复位";
        case cmds::Cmd::LineHeightUp:   return L"行距加大";
        case cmds::Cmd::LineHeightDown: return L"行距减小";
        case cmds::Cmd::LineHeightReset: return L"行距复位";
        case cmds::Cmd::WidthBigger:    return L"宽度加大";
        case cmds::Cmd::WidthSmaller:   return L"宽度减小";
        case cmds::Cmd::WidthReset:     return L"宽度复位";
        case cmds::Cmd::ZoomBigger:     return L"缩放放大";
        case cmds::Cmd::ZoomSmaller:    return L"缩放缩小";
        case cmds::Cmd::ZoomReset:      return L"缩放复位";
        case cmds::Cmd::Reload:         return L"重排\tF5";
        default:                        return L"";
        }
    }

    // v2：面板开关勾选态与 g_cfg 同步（目录/状态栏/滚动条/菜单栏）。
    void RefreshMenuChecks()
    {
        if (!m_bar) return;
        auto check = [&](int id, bool on) {
            if (wxMenuItem* it = m_bar->FindItem(id)) it->Check(on);
        };
        check(5121, g_cfg.displayTOC);
        check(5122, g_cfg.displayStatusBar);
        check(5123, g_cfg.displayMenuBar);
        check(5124, g_cfg.displayScrollBar);
    }

    void RebuildBookmarkMenu()
    {
        auto* fresh = new wxMenu();
        fresh->Append(IDM_PORT_BM_ADD, L"添加书签\tF2");
        fresh->Append(IDM_PORT_BM_MANAGER,
            wxString::FromUTF8(std::string(lang::tr("bookmark.manager")).c_str()));
        fresh->AppendSeparator();
        const auto labels = ui_portable::bookmark_labels();
        for (size_t i = 0; i < labels.size(); ++i)
            fresh->Append(IDM_PORT_BM_FIRST + static_cast<int>(i),
                          wxString::FromUTF8(labels[i].c_str()));
        if (m_bar) {
            const size_t idx = m_bar->FindMenu(L"书签(&B)");
            if (idx != static_cast<size_t>(wxNOT_FOUND)) {
                // Replace 返回旧菜单，调用方负责删除（wxMenu 非 wxWindow，无 Destroy）。
                wxMenu* old = m_bar->Replace(idx, fresh, L"书签(&B)");
                delete old;
                m_menuBookmarks = fresh;
                return;
            }
        }
        delete m_menuBookmarks;
        m_menuBookmarks = fresh;
    }

    void BindMenuHandlers(wxFrame& frame)
    {
        frame.Bind(wxEVT_MENU, [this, &frame](wxCommandEvent& e) {
            const int id = e.GetId();

            // 动态书签条目
            if (id >= IDM_PORT_BM_FIRST && id < IDM_PORT_DISABLED_BASE) {
                ui_portable::jump_bookmark(id - IDM_PORT_BM_FIRST);
                return;
            }
            // 禁用态占位条目：无处理器，忽略事件。
            if (id >= IDM_PORT_DISABLED_BASE) return;

            switch (id) {
            case IDM_PORT_OPEN:   ui_portable::open_file_dialog(); return;
            case IDM_PORT_HOME:   ui_portable::show_homepage();    return;
            case IDM_PORT_EXIT:   frame.Close(true);               return;
            case IDM_PORT_FIND:   ui_portable::open_find_bar();    return;
            case IDM_PORT_IMAGE:  ui_portable::show_image_dialog(); return;
            case IDM_PORT_SHOT:   ui_portable::screenshot_to_file(); return;
            case IDM_PORT_PREFS:  ui_portable::show_preferences_dialog(); return;
            case IDM_PORT_FONT:   ui_portable::show_font_dialog(); return;
            case IDM_PORT_STATS:  ui_portable::show_stats_dialog(); return;
            case IDM_PORT_BM_ADD: ui_portable::add_bookmark();    return;
            case IDM_PORT_BM_MANAGER: ui_portable::show_bookmarks_dialog(); return;
            case IDM_PORT_TAB_NEXT: CycleTab(+1);                 return;
            case IDM_PORT_TAB_PREV: CycleTab(-1);                 return;
            case IDM_PORT_TAB_CLOSE: CloseTab();                  return;
            default: break;
            }

            // cmds::Cmd 映射表
            for (const auto& ent : kCmdEntries) {
                if (ent.id == id) {
                    cmds::execute(ent.cmd);
                    // 面板开关：命令体翻转 g_cfg 后，壳层对等显隐。
                    if (ent.cmd == cmds::Cmd::ToggleToc)
                        ui_portable::toggle_toc(g_cfg.displayTOC);
                    else if (ent.cmd == cmds::Cmd::ToggleStatusBar) {
                        if (auto* sb = frame.GetStatusBar()) sb->Show(g_cfg.displayStatusBar);
                    }
                    RefreshMenuChecks();
                    return;
                }
            }
        });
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
        const int cur = ui_portable::tab_active();
        host::tabs_close(cur);
        const int remain = ui_portable::tab_count();
        if (remain > 0) host::tabs_switch(std::clamp(cur, 0, remain - 1));
    }

    std::vector<wxString> m_bookArgs;   // argv 位置参数收集（带书启动）
    wxTimer m_openTimer;                // 单次定时：首帧绘制后执行 argv 带书
    wxMenuBar* m_bar = nullptr;
    wxMenu* m_menuBookmarks = nullptr;
    std::unique_ptr<wxLocale> m_locale; // B7：启动期本地化对象（随 App 存活）
};

} // namespace

wxIMPLEMENT_APP(SimpleReaderPortableApp);
