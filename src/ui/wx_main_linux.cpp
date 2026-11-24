// wx_main_linux.cpp — 非 Windows 平台（Linux wxGTK3 / macOS）唯一 wx 入口
//
// 不依赖 HWND / D2D / GDI+：create_host() 内部使用
// render::SoftwareRenderTarget + litehtml 完成章节排版与上屏（wxPaintDC）。
//
// batch17（batch16 遗留-1）：补齐 Linux 壳三种开书通道，全部汇入
// ui_portable::open_book()（本文件此前全仓无调用方）：
//   1) 命令行 argv：基类 wxApp::OnInit() 内 wxCmdLineParser 默认不接受
//      位置参数（任何文件参数都报 "Unexpected parameter" 并退出，
//      batch16 截图⑦）。OnInitCmdLine 声明可选位置参数后收集到
//      m_bookArgs，OnInit 建好宿主后交给 open_book。
//   2) 菜单/快捷键：File → 打开(Ctrl+O)，wxFileDialog（GTK 原生对话框）。
//   3) 拖放：wxFileDropTarget，接线在 wx_portable_host.cpp create_host()。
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

#include <memory>
#include <vector>
#include <iterator>

AppSettings g_cfg;
std::unique_ptr<ReadingRecorder> g_recorder;

// B3 壳侧中性槽（Linux 最小壳暂留空桩；状态栏/定时器对等接线随本批 B3/B4 渐进接入）
std::function<void()> g_menu_sync_sink = nullptr;
std::function<void(const std::wstring& text)> g_status_text_sink = nullptr;
std::function<void(int kind, bool on)> g_timer_sink = nullptr;

namespace {

// B2：视图菜单条目 → cmds::Cmd 映射表。ID 仅作壳层映射键，命令语义以枚举为
// 唯一源（R7）；未在 Linux 接线的命令不在此表暴露。
struct ViewEntry { int id; cmds::Cmd cmd; const wchar_t* label; };
static const ViewEntry kViewEntries[] = {
    { 5001, cmds::Cmd::FontBigger,     L"字号放大\tCtrl+=" },
    { 5002, cmds::Cmd::FontSmaller,     L"字号缩小\tCtrl+-" },
    { 5003, cmds::Cmd::FontReset,      L"字号复位" },
    { 5004, cmds::Cmd::LineHeightUp,    L"行距加大" },
    { 5005, cmds::Cmd::LineHeightDown,  L"行距减小" },
    { 5006, cmds::Cmd::LineHeightReset,  L"行距复位" },
    { 5007, cmds::Cmd::WidthBigger,     L"宽度加大" },
    { 5008, cmds::Cmd::WidthSmaller,    L"宽度减小" },
    { 5009, cmds::Cmd::WidthReset,       L"宽度复位" },
    { 5010, cmds::Cmd::ZoomBigger,      L"缩放放大" },
    { 5011, cmds::Cmd::ZoomSmaller,     L"缩放缩小" },
    { 5012, cmds::Cmd::ZoomReset,       L"缩放复位" },
    { 5013, cmds::Cmd::Reload,          L"重排\tF5" },
    { 5014, cmds::Cmd::NightMode,       L"夜间模式" },
};

// 文件过滤器与 Windows 壳 wx_shell.cpp 的 HomePage/菜单打开对话框同款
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

        // ---- 菜单栏：File → 打开(Ctrl+O)/退出（标签对齐 Windows 壳）----
        auto* menuFile = new wxMenu();
        menuFile->Append(wxID_OPEN, L"打开(&O)...\tCtrl+O");
        menuFile->AppendSeparator();
        menuFile->Append(wxID_EXIT, L"退出(&X)\tCtrl-Q");
        auto* bar = new wxMenuBar();
        bar->Append(menuFile, L"文件(&F)");

        // B2：视图菜单——已接线命令经 cmds::execute 走命令层 → 宿主契约
        auto* menuView = new wxMenu();
        for (const auto& e : kViewEntries) menuView->Append(e.id, e.label);
        bar->Append(menuView, L"视图(&V)");
        frame->SetMenuBar(bar);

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

        // B2：命令层 Ui 钩子注册。已接线槽位转 portable host；未实现回调按
        // 空操作跳过（沿用 Commands.h 既有约定），定时器/菜单重建/状态栏/主页
        // 等随 B4/B5 接入。
        cmds::set_ui(cmds::Ui{
            [](bool) { ui_portable::apply_theme_and_relayout(); },  // after_theme_change
            [] { host::reload(); },                                 // doc_reload
            [] { },                                                 // doc_nav_back（B5）
            [] { ui_portable::refresh_view(); },                    // refresh_doc_view
            [] { ui_portable::layout_host(); },                     // layout_host
            [bar](bool show) { if (bar) bar->Show(show); },         // show_menubar
            [](bool) { },                                           // scroll_timer（B4）
            [](bool) { },                                           // framerate_timer（B4）
            [] { },                                                 // rebuild_global_css
            [] { },                                                 // font_cache_refresh
            [] { },                                                 // sync_menu_state
            [] { },                                                 // rebuild_menus
            [] { },                                                 // homepage_rebuild
            [statusBar](const wchar_t* text) { if (statusBar) statusBar->SetStatusText(wxString(text)); },  // status（B3 接入）
            [] { host::zoom_reset(); },                             // view_reset_zoom
            [](bool) { },                                           // enable_choose_font
        });

        frame->Bind(wxEVT_MENU, [frame](wxCommandEvent&) {
            wxFileDialog dlg(frame, L"打开电子书", wxEmptyString, wxEmptyString,
                             kOpenFilter, wxFD_OPEN | wxFD_FILE_MUST_EXIST);
            if (dlg.ShowModal() == wxID_OK)
                ui_portable::open_book(dlg.GetPath().ToStdWstring());
        }, wxID_OPEN);
        frame->Bind(wxEVT_MENU, [frame](wxCommandEvent&) {
            frame->Close(true);
        }, wxID_EXIT);
        frame->Bind(wxEVT_MENU, [](wxCommandEvent& e) {
            for (const auto& ent : kViewEntries)
                if (ent.id == e.GetId()) { cmds::execute(ent.cmd); return; }
        }, kViewEntries[0].id, kViewEntries[std::size(kViewEntries) - 1].id);

        frame->Show(true);
        ui_portable::layout_host();

        // ---- 命令行带书启动（相对/绝对路径均可，交 BookFactory 处理）。
        //      单次 wxTimer 推迟到事件循环首帧 GTK 绘制完成之后（GDK 重绘
        //      优先级高于定时器源，触发时首轮渲染必然已完成）——与菜单/拖放
        //      同时机；实测在 OnInit 内直接 open_book 时，其排队 Refresh 会
        //      并入 GTK 首轮绘制周期被裁剪丢弃，画布停留在未绘制状态。----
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
    std::vector<wxString> m_bookArgs;   // argv 位置参数收集（带书启动）
    wxTimer m_openTimer;                // 单次定时：首帧绘制后执行 argv 带书
};

} // namespace

wxIMPLEMENT_APP(SimpleReaderPortableApp);

#endif // !__WXMSW__
