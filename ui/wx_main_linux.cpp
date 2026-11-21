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

#include <wx/wx.h>
#include <wx/cmdline.h>
#include <wx/filedlg.h>

#include <memory>
#include <vector>

AppSettings g_cfg;
std::unique_ptr<ReadingRecorder> g_recorder;

namespace {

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
        frame->SetMenuBar(bar);

        if (!ui_portable::create_host(frame)) {
            delete frame;
            return false;
        }

        frame->Bind(wxEVT_MENU, [frame](wxCommandEvent&) {
            wxFileDialog dlg(frame, L"打开电子书", wxEmptyString, wxEmptyString,
                             kOpenFilter, wxFD_OPEN | wxFD_FILE_MUST_EXIST);
            if (dlg.ShowModal() == wxID_OK)
                ui_portable::open_book(dlg.GetPath().ToStdWstring());
        }, wxID_OPEN);
        frame->Bind(wxEVT_MENU, [frame](wxCommandEvent&) {
            frame->Close(true);
        }, wxID_EXIT);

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
