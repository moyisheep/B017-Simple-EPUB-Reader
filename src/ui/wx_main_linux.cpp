// wx_main_linux.cpp — 非 Windows 平台（Linux wxGTK3 / macOS）唯一 wx 入口
//
// 不依赖 HWND / D2D / GDI+：create_host() 内部使用
// render::SoftwareRenderTarget + litehtml 完成章节排版与上屏（wxPaintDC）。
//
// B5：在 B2/B3/B4 命令面 + 标签快照存储之上补齐 Linux 壳主体交互接线——
// 文件/视图/书签/设置/标签菜单、查找条、偏好与统计对话框、图片窗、截图、
// 书签动态列表、测试钩子（宿主轮询）。未实现的高级项按 R8 在菜单层不暴露。
#if !defined(__WXMSW__)

#include "wx_portable_host.h"

#include "AppSettings.h"
#include "ReadingRecorder.h"
#include "Commands.h"       // B2：命令语义层（菜单事件 → cmds::execute）
#include "HostContract.h"   // B2：中性宿主契约（命令面 host::*）

#include <wx/wx.h>
#include <wx/cmdline.h>
#include <wx/filedlg.h>
#include <wx/statusbr.h>

#include <algorithm>
#include <memory>
#include <vector>
#include <iterator>

AppSettings g_cfg;
std::unique_ptr<ReadingRecorder> g_recorder;

// B3 壳侧中性槽（Linux 最小壳暂留空桩；状态栏对等接线已接帧级 wxStatusBar）
std::function<void()> g_menu_sync_sink = nullptr;
std::function<void(const std::wstring& text)> g_status_text_sink = nullptr;
std::function<void(int kind, bool on)> g_timer_sink = nullptr;

namespace {

// 壳层本地命令 ID（与 Constants.h Win32 ID 段隔离）。
enum {
    IDM_LINUX_OPEN = 19001,
    IDM_LINUX_HOME,
    IDM_LINUX_EXIT,
    IDM_LINUX_FIND,
    IDM_LINUX_IMAGE,
    IDM_LINUX_SHOT,
    IDM_LINUX_PREFS,
    IDM_LINUX_STATS,
    IDM_LINUX_BM_ADD,
    IDM_LINUX_BM_FIRST,        // 动态书签条目自该下标起
    IDM_LINUX_TAB_NEXT,
    IDM_LINUX_TAB_PREV,
    IDM_LINUX_TAB_CLOSE,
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
};

// 文件过滤器与 Windows 壳 wx_shell.cpp 的打开对话框同款
// （BookFactory 支持的扩展名清单）
const wchar_t* const kOpenFilter =
    L"支持的格式 (*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;"
    L"*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr)"
    L"|*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;"
    L"*.md;*.chm;*.cbz;*.cbr"
    L"|所有文件 (*.*)|*.*";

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

        auto* frame = new wxFrame(nullptr, wxID_ANY, wxT("SimpleReader"),
                                  wxDefaultPosition, wxSize(1024, 768));

        // ---- 菜单栏装配（B5：文件/视图/书签/设置/标签五组） ----
        auto* menuFile = new wxMenu();
        menuFile->Append(IDM_LINUX_OPEN, L"打开(&O)...\tCtrl+O");
        menuFile->Append(IDM_LINUX_HOME, L"回到主页\tF6");
        menuFile->AppendSeparator();
        menuFile->Append(IDM_LINUX_EXIT, L"退出(&X)\tCtrl+Q");

        auto* menuView = new wxMenu();
        menuView->Append(IDM_LINUX_FIND, L"查找(&F)\tCtrl+F");
        menuView->Append(IDM_LINUX_IMAGE, L"图片窗(&I)");
        menuView->Append(IDM_LINUX_SHOT, L"截图(&S)");
        menuView->AppendSeparator();
        menuView->Append(5121, L"目录(&T)");
        menuView->Append(5122, L"状态栏(&S)");
        menuView->Append(5123, L"菜单栏(&M)\tF11");
        menuView->AppendSeparator();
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

        m_menuBookmarks = new wxMenu();
        RebuildBookmarkMenu();

        auto* menuSettings = new wxMenu();
        menuSettings->Append(IDM_LINUX_PREFS, L"偏好设置(&P)...");
        menuSettings->Append(IDM_LINUX_STATS, L"阅读统计(&R)...");

        auto* menuTabs = new wxMenu();
        menuTabs->Append(IDM_LINUX_TAB_NEXT, L"下一标签\tCtrl+Tab");
        menuTabs->Append(IDM_LINUX_TAB_PREV, L"上一标签\tCtrl+Shift+Tab");
        menuTabs->Append(IDM_LINUX_TAB_CLOSE, L"关闭当前标签\tCtrl+W");

        m_bar = new wxMenuBar();
        m_bar->Append(menuFile, L"文件(&F)");
        m_bar->Append(menuView, L"视图(&V)");
        m_bar->Append(m_menuBookmarks, L"书签(&B)");
        m_bar->Append(menuSettings, L"设置(&S)");
        m_bar->Append(menuTabs, L"标签(&T)");
        frame->SetMenuBar(m_bar);

        // B3 #29：帧级 wxStatusBar（与 Windows 壳对等；命令层 status 槽与中性
        // g_status_text_sink 两路文案推送均接到此栏）。
        auto* statusBar = frame->CreateStatusBar(1);
        statusBar->SetFieldsCount(1);
        g_status_text_sink = [statusBar](const std::wstring& text) {
            if (statusBar) statusBar->SetStatusText(wxString(text.c_str(), text.size()));
        };

        if (!ui_portable::create_host(frame)) {
            delete frame;
            return false;
        }
        ui_portable::attach_status_bar(statusBar);
        ui_portable::attach_menu_bar(m_bar);
        ui_portable::set_bookmarks_changed_sink([this] { RebuildBookmarkMenu(); });

        // B2：命令层 Ui 钩子注册。已接线槽位转 portable host；未实现回调按
        // 空操作跳过（沿用 Commands.h 既有约定）。
        cmds::set_ui(cmds::Ui{
            [](bool) { ui_portable::apply_theme_and_relayout(); },  // after_theme_change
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
            [statusBar](const wchar_t* text) { if (statusBar) statusBar->SetStatusText(wxString(text)); },
            [] { host::zoom_reset(); },                             // view_reset_zoom
            [](bool) { },                                           // enable_choose_font
        });

        BindMenuHandlers(*frame);

        frame->Show(true);
        ui_portable::layout_host();

        // ---- 命令行带书启动（相对/绝对路径均可，交 BookFactory 处理）。
        //      单次 wxTimer 推迟到事件循环首帧 GTK 绘制完成之后（GDK 重绘
        //      优先级高于定时器源，触发时首轮渲染必然已完成）。----
        if (!m_bookArgs.empty()) {
            m_openTimer.SetOwner(this);
            m_openTimer.StartOnce(60);
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
                for (const wxString& path : m_bookArgs) {
                    if (!ui_portable::open_book(path.ToStdWstring()))
                        wxLogError(L"无法打开书籍文件：%s", path.c_str());
                }
            });
        }

        return true;
    }

private:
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

    void RebuildBookmarkMenu()
    {
        auto* fresh = new wxMenu();
        fresh->Append(IDM_LINUX_BM_ADD, L"添加书签\tF2");
        fresh->AppendSeparator();
        const auto labels = ui_portable::bookmark_labels();
        for (size_t i = 0; i < labels.size(); ++i)
            fresh->Append(IDM_LINUX_BM_FIRST + static_cast<int>(i),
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
            if (id >= IDM_LINUX_BM_FIRST) {
                ui_portable::jump_bookmark(id - IDM_LINUX_BM_FIRST);
                return;
            }

            switch (id) {
            case IDM_LINUX_OPEN:   ui_portable::open_file_dialog(); return;
            case IDM_LINUX_HOME:   ui_portable::show_homepage();    return;
            case IDM_LINUX_EXIT:   frame.Close(true);               return;
            case IDM_LINUX_FIND:   ui_portable::open_find_bar();    return;
            case IDM_LINUX_IMAGE:  ui_portable::show_image_dialog(); return;
            case IDM_LINUX_SHOT:   ui_portable::screenshot_to_file(); return;
            case IDM_LINUX_PREFS:  ui_portable::show_preferences_dialog(); return;
            case IDM_LINUX_STATS:  ui_portable::show_stats_dialog(); return;
            case IDM_LINUX_BM_ADD: ui_portable::add_bookmark();    return;
            case IDM_LINUX_TAB_NEXT: CycleTab(+1);                 return;
            case IDM_LINUX_TAB_PREV: CycleTab(-1);                 return;
            case IDM_LINUX_TAB_CLOSE: CloseTab();                  return;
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
};

} // namespace

wxIMPLEMENT_APP(SimpleReaderPortableApp);

#endif // !__WXMSW__
