// wxWidgets 入口（M3）。
// 本文件替代旧 main.cpp 的全局对象定义与 wWinMain 初始化序列：
// main.cpp 不参与 app_wx 目标编译，而 Constants.h 仍 extern 引用这些全局，
// 因此按 main.cpp 原样在此定义（数值初始化保持一致）。
// stb_image 实现：全工程从未定义 STB_IMAGE_IMPLEMENTATION（既有缺口，
// core.lib 的 DjVuIW44 / SimpleContainer 均引用 stbi 符号），
// 在本目标唯一入口 TU 内提供一次实现。
#define STB_IMAGE_IMPLEMENTATION
#include "main.h"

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

MMRESULT g_flushTimer = 0;
MMRESULT g_updateTimer = 0;
MMRESULT g_framerateTimer = 0;

int  g_splitX = 200;       // 当前 TOC 宽度（初始值）
bool g_dragging = false;   // 是否正在拖动
bool g_mouse_tracked = false;

std::unordered_map<int, std::wstring> g_statusBuf;

// ---------- wxApp ----------
bool SimpleReaderApp::OnInit()
{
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
    GdiplusStartupInput gdiplusStartupInput{};
    GdiplusStartup(&gdiplusToken, &gdiplusStartupInput, nullptr);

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