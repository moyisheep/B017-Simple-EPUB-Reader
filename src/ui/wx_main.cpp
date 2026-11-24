// wxWidgets 入口（M3）。
// 本文件是全局对象的唯一定义 TU（E1：旧 main.cpp 已退役删除，定义按原样
// 保留在此，数值初始化与 Constants.h 的 extern 声明对齐）。
// stb_image 实现单元为 Book/stb_image_impl.cpp（STBI_NO_STDIO，core 与壳共用），
// 本 TU 不再重复定义 STB_IMAGE_IMPLEMENTATION。
#include "Constants.h"
#include "AppSettings.h"
#include "ReadingRecorder.h"

#include <gdiplus.h>
#include <memory>
#include <unordered_map>

#include "RenderHost.h"
#include "Lang.h"
#include "Theme.h"
#include "AppSettings.h"
#include "wx_shell.h"
#include "wx/wx.h"

// ---------- 全局（与 main.cpp 定义一致，仅搬移定义位置） ----------
HIMAGELIST g_hImg = nullptr;   // 图标(可选)
HWND       g_hWnd = nullptr;
HWND       g_hStatus = nullptr;   // 状态栏句柄
HINSTANCE  g_hInst;

AppSettings g_cfg;

std::unique_ptr<ReadingRecorder> g_recorder;

std::uintptr_t g_flushTimer = 0;
std::uintptr_t g_updateTimer = 0;
std::uintptr_t g_framerateTimer = 0;

int  g_splitX = 200;       // 当前 TOC 宽度（初始值）
bool g_dragging = false;   // 是否正在拖动
bool g_mouse_tracked = false;

std::unordered_map<int, std::wstring> g_statusBuf;

// B3 壳侧中性槽定义（MainFrame 构造时填注实现；未注册前为空操作）
std::function<void()> g_menu_sync_sink = nullptr;
std::function<void(const std::wstring& text)> g_status_text_sink = nullptr;
std::function<void(int kind, bool on)> g_timer_sink = nullptr;

// ---------- wxApp ----------
// batch27：命令行带书显式声明位置参数（参照 ui/wx_main_linux.cpp）。
// Windows 壳 OnInit 不调用 wxApp::OnInit() 时基类解析器不运行，argv 直读通道
// 实测已可用；此处补齐 AddParam 使"调用基类解析"的路径同样不拒绝文件路径，
// 与 Linux 壳行为一致，避免将来补上 wxApp::OnInit() 调用后回归。
void SimpleReaderApp::OnInitCmdLine(wxCmdLineParser& parser)
{
    wxApp::OnInitCmdLine(parser);
    parser.AddParam(L"book-file", wxCMD_LINE_VAL_STRING,
                    wxCMD_LINE_PARAM_OPTIONAL | wxCMD_LINE_PARAM_MULTIPLE);
}

bool SimpleReaderApp::OnCmdLineParsed(wxCmdLineParser& parser)
{
    if (!wxApp::OnCmdLineParsed(parser)) return false;
    for (unsigned i = 0; i < parser.GetParamCount(); ++i)
        m_bookArgs.push_back(parser.GetParam(i));
    return true;
}

bool SimpleReaderApp::OnInit()
{
    // 基类完成命令行解析（OnInitCmdLine 已声明位置参数，书路径合法通过）
    if (!wxApp::OnInit()) return false;
    // 壳层等价 wWinMain 的 hInstance：wx 主框架 HWND 即 g_hWnd，
    // GetModuleHandleW(nullptr) 与进程 exe 模块句柄同值。
    g_hInst = GetModuleHandleW(nullptr);

    // 全局设置 + 多语言（与旧 wWinMain 一致）
    g_cfg.load_global();
    theme::apply(g_cfg.theme_id);   // C2：启动即应用主题（tokens/background/night_mode）
    if (g_cfg.ui_lang == 1) lang::set_preferred("zh-CN");
    else if (g_cfg.ui_lang == 2) lang::set_preferred("en-US");
    lang::init();

    // DPI 感知 + 公共控件（状态栏 STATUSCLASSNAME 需要）
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();
    InitCommonControls();

    // GDI+（旧 wWinMain 全局启动；渲染层/解码按需使用）
    ULONG_PTR gdiplusToken{};
    Gdiplus::GdiplusStartupInput gdiplusStartupInput{};
    Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusStartupInput, nullptr);

    MainFrame* frame = new MainFrame();
    frame->Show(true);
    // 原生窗口创建后的初始化由 MainFrame::OnCreate (wxEVT_CREATE) 处理
    return true;
}

int SimpleReaderApp::OnExit()
{
    // destroy_render_host 已在 MainFrame OnClose 调用；此处仅走 wx 收尾
    return wxApp::OnExit();
}

wxIMPLEMENT_APP(SimpleReaderApp);