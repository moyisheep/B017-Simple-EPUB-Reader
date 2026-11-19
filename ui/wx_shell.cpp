// wxWidgets UI 壳实现（M3）。
// 职责对齐旧 MainWindow.cpp 的壳层部分（WM_CREATE / WM_SIZE / WM_COMMAND /
// WM_KEYDOWN / WM_DROPFILES / WM_DESTROY），渲染层全部经 RenderHost API 驱动。
// 核实记录：旧版 WM_COMMAND 各命令体均在 MainWindow.cpp 的 WndProc 内处理，
// RenderHost / ViewWindow 中没有对应 WM_COMMAND 分支（仅 RenderHost 收敛了
// 字号/行高/宽度/缩放/刷新等最小命令面），因此壳层按旧实现逐一复刻命令体。
#include "wx_shell.h"

#include "main.h"
#include "RenderHost.h"
#include "FontPanel.h"
#include "StatsPanel.h"
#include "AppSettings.h"
#include "SimpleContainer.h"
#include "VirtualDoc.h"
#include "Tools.h"
#include "Lang.h"

#include <wx/menu.h>
#include <wx/filedlg.h>
#include <wx/timer.h>
#include <wx/settings.h>
#include <wx/dialog.h>
#include <wx/textctrl.h>
#include <wx/sizer.h>
#include <wx/button.h>
#include <wx/msgdlg.h>
#include <wx/accel.h>

#include <algorithm>
#include <iterator>

// VirtualDoc 状态锁（定义于 VirtualDoc.cpp）：保护 m_blocks/m_height 的跨线程读写
extern std::mutex g_vdStateMtx;

// ---------- 夜间模式应用（与旧 MainWindow.cpp apply_night_mode 一致） ----------
static void apply_night_mode()
{
    g_cfg.background_color = g_cfg.night_mode
        ? D2D1::ColorF{ 0.118f, 0.118f, 0.118f, 1.0f }   // #1e1e1e
        : g_cfg.default_background_color;
    if (g_cMain) g_cMain->apply_theme();
}

// ---------- 关于窗口（旧 show_about_dialog 为 MainWindow.cpp 内 static，壳层用 wx 复刻） ----------
static void show_about_dialog_wx()
{
    wxDialog dlg(nullptr, wxID_ANY, L"关于 SimpleReader",
        wxDefaultPosition, wxSize(560, 420),
        wxDEFAULT_DIALOG_STYLE);
    const wchar_t* about_text =
        L"SimpleReader — 轻量本地图书阅读器\r\n\r\n"
        L"支持格式：EPUB / MOBI / AZW3 / DjVu / TXT / HTML / XHTML\r\n"
        L"渲染管线：litehtml + Direct2D / DirectWrite\r\n"
        L"解码器：MOBI(PalmDOC/HUFF/CDIC)、DjVu(BZZ/ZP/JB2/IW44/MMR) 均为自研实现\r\n\r\n"
        L"第三方组件：\r\n"
        L"  litehtml · miniz · tinyxml2 · blake3\r\n"
        L"  lunasvg · plutovg · freetype · sqlite3\r\n\r\n"
        L"定位：高性能 · 打开快速 · 轻量级\r\n"
        L"（F1 打开本页；Ctrl+F 查找；Ctrl+C 复制选中文本）";
    auto* txt = new wxTextCtrl(&dlg, wxID_ANY, about_text,
        wxDefaultPosition, wxDefaultSize,
        wxTE_MULTILINE | wxTE_READONLY | wxTE_AUTO_URL);
    auto* ok = new wxButton(&dlg, wxID_OK, L"确定");
    auto* top = new wxBoxSizer(wxVERTICAL);
    top->Add(txt, 1, wxEXPAND | wxALL, 16);
    auto* bottom = new wxBoxSizer(wxHORIZONTAL);
    bottom->AddStretchSpacer();
    bottom->Add(ok, 0, wxALIGN_CENTER | wxALL, 10);
    bottom->AddStretchSpacer();
    top->Add(bottom, 0, wxEXPAND);
    dlg.SetSizer(top);
    dlg.ShowModal();
}

MainFrame::MainFrame()
    : wxFrame(nullptr, wxID_ANY, a2w(g_cfg.appName), wxDefaultPosition, wxSize(800, 600))
{
    // 主框架即旧 g_hWnd：标题沿用 g_cfg.appName（现有 SetWindowTextW(g_hWnd) 自动生效）
    g_hWnd = GetHWND();  // 窗口创建即拿到 HWND

    // ---------- 菜单栏：wxMenu 重建 resource.rc 的 IDR_MENU_MAIN（同一套 IDM_* ID） ----------
    auto* menuFile = new wxMenu();
    menuFile->Append(ID_FILE_OPEN, L"打开(&O)...\tCtrl+O");
    menuFile->AppendSeparator();
    menuFile->Append(ID_FILE_EXIT, L"退出(&X)");
    menuFile->AppendSeparator();
    menuFile->Append(ID_APP_ABOUT, L"关于 SimpleReader(&A)");

    auto* menuSet = new wxMenu();
    menuSet->Append(IDM_TOGGLE_EPUB_FONTS, L"加载 EPUB 自带字体");
    menuSet->Append(IDM_TOGGLE_HOVER_PREVIEW, L"启用 悬停预览");
    menuSet->Append(IDM_TOGGLE_CLICK_PREVIEW, L"启用 点击预览");
    menuSet->Append(IDM_TOGGLE_SCROLL_ANIMATION, L"启用 滚动动画");
    menuSet->Append(IDM_VIEW_PAGED, L"分页模式（A4 版式）");
    menuSet->AppendSeparator();
    menuSet->Append(IDM_STATS, L"阅读统计");
    auto* menuLang = new wxMenu();
    menuLang->Append(IDM_LANG_AUTO, L"自动（跟随系统）");
    menuLang->Append(IDM_LANG_ZH, L"简体中文");
    menuLang->Append(IDM_LANG_EN, L"English");
    menuSet->AppendSubMenu(menuLang, L"语言(&L)");
    menuSet->Append(IDM_SHOT, L"保存当前画面（截图）");
    menuSet->AppendSeparator();
    menuSet->Append(IDM_TOGGLE_GLOBAL_CSS, L"加载 全局 CSS");
    menuSet->Append(IDM_TOGGLE_CSS, L"加载 EPUB CSS");
    menuSet->AppendSeparator();
    menuSet->Append(IDM_TOGGLE_CUSTOM_FONT, L"启用 自定义字体");
    menuSet->Append(ID_CHOOSE_FONT, L"选择字体");
    auto* menuFont = new wxMenu();
    menuFont->Append(ID_FONT_BIGGER, L"+ 增大");
    menuFont->Append(ID_FONT_SMALLER, L"- 减小");
    menuFont->Append(ID_FONT_RESET, L"o 恢复");
    menuSet->AppendSubMenu(menuFont, L"字体大小");
    auto* menuLine = new wxMenu();
    menuLine->Append(ID_LINE_HEIGHT_UP, L"+ 增大");
    menuLine->Append(ID_LINE_HEIGHT_DOWN, L"- 减小");
    menuLine->Append(ID_LINE_HEIGHT_RESET, L"o 恢复");
    menuSet->AppendSubMenu(menuLine, L"行间距");
    auto* menuWidth = new wxMenu();
    menuWidth->Append(ID_WIDTH_BIGGER, L"+ 增大");
    menuWidth->Append(ID_WIDTH_SMALLER, L"- 减小");
    menuWidth->Append(ID_WIDTH_RESET, L"o 恢复");
    menuSet->AppendSubMenu(menuWidth, L"文档宽度");
    auto* menuZoom = new wxMenu();
    menuZoom->Append(ID_ZOOM_BIGGER, L"+ 增大");
    menuZoom->Append(ID_ZOOM_SMALLER, L"- 减小");
    menuZoom->Append(ID_ZOOM_RESET, L"o 恢复");
    menuSet->AppendSubMenu(menuZoom, L"文档缩放倍率");
    menuSet->AppendSeparator();
    menuSet->Append(IDM_COMIC_RTL, L"漫画 右开（日漫方向）");
    menuSet->Append(IDM_COMIC_FIT_WIDTH, L"漫画 适宽");
    menuSet->AppendSeparator();
    menuSet->Append(ID_RESET_ALL, L"恢复默认");

    auto* menuView = new wxMenu();
    menuView->Append(IDM_TOGGLE_TOC_WINDOW, L"目录栏");
    menuView->Append(IDM_TOGGLE_STATUS_WINDOW, L"状态栏");
    menuView->Append(IDM_TOGGLE_SCROLLBAR_WINDOW, L"滚动条");
    menuView->Append(IDM_TOGGLE_MENUBAR_WINDOW, L"菜单栏");
    menuView->Append(IDM_TOGGLE_FRAME_RATE, L"显示 帧率");
    menuView->AppendSeparator();
    menuView->Append(IDM_TOGGLE_NIGHT, L"夜间模式");

    auto* menuBar = new wxMenuBar();
    menuBar->Append(menuFile, L"&文件");
    menuBar->Append(menuSet, L"&设置");
    menuBar->Append(menuView, L"&显示");
    SetMenuBar(menuBar);

    // 快捷键（对齐旧 AccelManager 注册表；Ctrl+O 已随菜单标签生效）
    wxAcceleratorEntry accels[] = {
        { wxACCEL_NORMAL,  WXK_F5,                 ID_EPUB_RELOAD },
        { wxACCEL_NORMAL,  WXK_TAB,                IDM_TOGGLE_TOC_WINDOW },
        { wxACCEL_CTRL,    WXK_ADD,                ID_FONT_BIGGER },
        { wxACCEL_CTRL,    WXK_NUMPAD_ADD,         ID_FONT_BIGGER },
        { wxACCEL_CTRL,    WXK_SUBTRACT,           ID_FONT_SMALLER },
        { wxACCEL_CTRL,    WXK_NUMPAD_SUBTRACT,    ID_FONT_SMALLER },
        { wxACCEL_CTRL,    WXK_BACK,               ID_FONT_RESET },
        { wxACCEL_CTRL | wxACCEL_SHIFT, WXK_ADD,   ID_LINE_HEIGHT_UP },
        { wxACCEL_CTRL | wxACCEL_SHIFT, WXK_SUBTRACT, ID_LINE_HEIGHT_DOWN },
        { wxACCEL_CTRL | wxACCEL_SHIFT, WXK_BACK,  ID_LINE_HEIGHT_RESET },
        { wxACCEL_ALT,     WXK_ADD,                ID_WIDTH_BIGGER },
        { wxACCEL_ALT,     WXK_SUBTRACT,           ID_WIDTH_SMALLER },
        { wxACCEL_ALT,     WXK_BACK,               ID_WIDTH_RESET },
        { wxACCEL_CTRL,    'C',                    ID_EDIT_COPY },
    };
    SetAcceleratorTable(wxAcceleratorTable(std::size(accels), accels));

    // ---------- 客户区：单个原生子面板 → 渲染宿主 ----------
    m_panel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize,
        wxWANTS_CHARS);
    // 用 sizer 让面板铺满客户区（否则面板尺寸为 0,0，窗口显示空白）
    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_panel, 1, wxEXPAND);
    SetSizer(sizer);
    // 注意：此处不再立即 create_render_host，需等窗口 Realize 后在 InitializeHost 中完成

    ::DragAcceptFiles(g_hWnd, TRUE);   // 对齐旧 WM_CREATE

    // 夜间/漫画初始状态（INI 加载后同步菜单，对齐旧 WM_CREATE）
    apply_night_mode();
    CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_NIGHT,
        MF_BYCOMMAND | (g_cfg.night_mode ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(GetMenu(g_hWnd), IDM_COMIC_RTL,
        MF_BYCOMMAND | (g_cfg.comic_rtl ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(GetMenu(g_hWnd), IDM_COMIC_FIT_WIDTH,
        MF_BYCOMMAND | (g_cfg.comic_fit_width ? MF_CHECKED : MF_UNCHECKED));
    // rc 模板中 CHECKED 的项按 g_cfg 实况同步（AppBootstrap 构造内已调 CheckAllMenuItem，
    // 这里对语言无关的显示项兜底再刷一遍）
    CheckAllMenuItem();

    // ---------- 事件绑定 ----------
    Bind(wxEVT_MENU, &MainFrame::OnMenu, this);
    Bind(wxEVT_SIZE, &MainFrame::OnFrameSize, this);
    Bind(wxEVT_CLOSE_WINDOW, &MainFrame::OnClose, this);
    Bind(wxEVT_CHAR_HOOK, &MainFrame::OnCharHook, this);
    m_panel->Bind(wxEVT_CONTEXT_MENU, &MainFrame::OnContextMenu, this);
    // 面板原生窗口创建后初始化渲染宿主（此时 m_panel->GetHWND() 有效）
    m_panel->Bind(wxEVT_CREATE, [this](wxWindowCreateEvent&) { InitializeHost(); });
    // 兜底：事件循环跑起来后用 CallAfter 初始化
    CallAfter([this]() {
        if (!m_hostReady && m_panel->GetHWND()) InitializeHost();
    });
}

void MainFrame::InitializeHost()
{
    if (m_hostReady) return;
    HWND hPanel = m_panel->GetHWND();
    if (!hPanel) return;

    // 状态栏：旧 MainWindow 建在主窗口客户区底部；此处建在宿主面板内，
    // resize_render_host 的显隐/占位逻辑与 Tools.cpp SetStatus 零改动。
    g_hStatus = CreateWindowExW(0, STATUSCLASSNAMEW, L"就绪",
        WS_CHILD | SBARS_SIZEGRIP,
        0, 0, 0, 0,
        hPanel, nullptr, g_hInst, nullptr);

    RECT rcClient;
    ::GetClientRect(hPanel, &rcClient);
    create_render_host(hPanel, rcClient);
    m_hostReady = (g_hView && IsWindow(g_hView));

    // 命令行 argv[1] 打开文件
    wxApp* app = wxTheApp;
    if (app->argc > 1) {
        const std::wstring firstFile = app->argv[1].ToStdWstring();
        if (fs::exists(firstFile))
            open_book_path(firstFile);
    }

    // 夜间/漫画初始状态（兜底再刷一遍）
    apply_night_mode();
    CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_NIGHT,
        MF_BYCOMMAND | (g_cfg.night_mode ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(GetMenu(g_hWnd), IDM_COMIC_RTL,
        MF_BYCOMMAND | (g_cfg.comic_rtl ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(GetMenu(g_hWnd), IDM_COMIC_FIT_WIDTH,
        MF_BYCOMMAND | (g_cfg.comic_fit_width ? MF_CHECKED : MF_UNCHECKED));
    CheckAllMenuItem();
}

// ---------- 布局 ----------
void MainFrame::LayoutHost()
{
    if (!m_panel || !m_panel->GetHWND()) return;
    // 面板尺寸由 sizer 自动铺满客户区，这里不再 SetSize；只把面板客户区喂给渲染宿主
    RECT rcPanel;
    ::GetClientRect(m_panel->GetHWND(), &rcPanel);
    resize_render_host(rcPanel);
}

void MainFrame::OnFrameSize(wxSizeEvent& e)
{
    e.Skip();
    if (m_hostReady) LayoutHost();
}

void MainFrame::OnClose(wxCloseEvent& e)
{
    // 退出：停渲染定时器 + flush 阅读记录 + 销毁渲染子窗口/对象（对齐旧 WM_DESTROY）
    if (m_hostReady) {
        destroy_render_host();
        m_hostReady = false;
    }
    e.Skip();   // 后续由 wx 销毁框架与面板（状态栏随面板销毁，无句柄泄漏）
}

// ---------- 菜单命令分派（与旧 MainWindow.cpp WM_COMMAND 同款） ----------
void MainFrame::OnMenu(wxCommandEvent& e)
{
    HandleCommand(e.GetId());
}

void MainFrame::OnContextMenu(wxContextMenuEvent&)
{
    // 旧 WM_CONTEXTMENU（IDR_POPUP）wx 复刻：复制/目录栏/刷新/选择字体/背景色
    wxMenu popup;
    popup.Append(ID_EDIT_COPY, L"复制");
    popup.Append(IDM_TOGGLE_TOC_WINDOW, L"显示目录栏");
    popup.Append(ID_EPUB_RELOAD, L"刷新");
    popup.Append(ID_CHOOSE_FONT, L"选择字体");
    popup.AppendSeparator();
    auto* bg = new wxMenu();
    bg->Append(ID_BACKGROUND_COLOR_DEFAULT, L"默认");
    bg->Append(ID_BACKGROUND_COLOR_BEIGE, L"米色");
    popup.AppendSubMenu(bg, L"背景色");

    popup.Check(IDM_TOGGLE_TOC_WINDOW, g_cfg.displayTOC != 0);
    popup.Enable(ID_CHOOSE_FONT, g_cfg.enableCustomFont != 0);

    // 菜单命令经 wxCommandEvent 冒泡到框架，由已绑定的 OnMenu 统一分派
    PopupMenu(&popup);
}

void MainFrame::HandleCommand(int id)
{
    // 与旧 MainWindow.cpp WM_COMMAND 的 switch(LOWORD(wp)) 逐条对应
    switch (id)
    {
    case IDM_TOGGLE_NIGHT:
        g_cfg.night_mode = g_cfg.night_mode ? 0 : 1;
        apply_night_mode();
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_NIGHT,
            MF_BYCOMMAND | (g_cfg.night_mode ? MF_CHECKED : MF_UNCHECKED));
        g_cfg.save_global();
        UpdateCache();
        return;

    case IDM_COMIC_RTL:
        g_cfg.comic_rtl = !g_cfg.comic_rtl;
        CheckMenuItem(GetMenu(g_hWnd), IDM_COMIC_RTL,
            MF_BYCOMMAND | (g_cfg.comic_rtl ? MF_CHECKED : MF_UNCHECKED));
        g_cfg.save_global();
        return;

    case IDM_VIEW_PAGED:
        g_cfg.page_mode = g_cfg.page_mode ? 0 : 1;
        CheckMenuItem(GetMenu(g_hWnd), IDM_VIEW_PAGED,
            MF_BYCOMMAND | (g_cfg.page_mode ? MF_CHECKED : MF_UNCHECKED));
        g_cfg.save_global();
        if (g_vd) { g_vd->reload(); UpdateCache(); }
        InvalidateRect(g_hView, nullptr, TRUE);
        return;

    case IDM_STATS:
        stats_show(g_hWnd);
        return;

    case IDM_LANG_AUTO:
    case IDM_LANG_ZH:
    case IDM_LANG_EN:
        g_cfg.ui_lang = (id == IDM_LANG_ZH) ? 1 : (id == IDM_LANG_EN ? 2 : 0);
        g_cfg.save_global();
        wxMessageBox(lang::tr_or("msg.restart_required", L"语言设置已保存，重启程序后生效。"),
            L"SimpleReader", wxOK | wxICON_INFORMATION);
        return;

    case ID_APP_ABOUT:
        show_about_dialog_wx();
        return;

    case IDM_SHOT:
        if (g_cMain) { g_cMain->m_shotPending = true; g_cMain->m_shotFile.clear(); }
        SetStatus(STATUSBAR_INFO, L"截图已保存到程序目录");
        return;

    case IDM_COMIC_FIT_WIDTH:
        g_cfg.comic_fit_width = !g_cfg.comic_fit_width;
        CheckMenuItem(GetMenu(g_hWnd), IDM_COMIC_FIT_WIDTH,
            MF_BYCOMMAND | (g_cfg.comic_fit_width ? MF_CHECKED : MF_UNCHECKED));
        g_cfg.save_global();
        return;

    case IDM_TOGGLE_CSS:
        g_cfg.enableCSS = !g_cfg.enableCSS;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_CSS,
            MF_BYCOMMAND | (g_cfg.enableCSS ? MF_CHECKED : MF_UNCHECKED));
        if (g_vd) { g_vd->reload(); }
        return;

    case IDM_TOGGLE_JS:
        g_cfg.enableJS = !g_cfg.enableJS;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_JS,
            MF_BYCOMMAND | (g_cfg.enableJS ? MF_CHECKED : MF_UNCHECKED));
        if (g_vd) { g_vd->reload(); }
        return;

    case IDM_TOGGLE_GLOBAL_CSS:
        g_cfg.enableGlobalCSS = !g_cfg.enableGlobalCSS;
        g_cfg.enableGlobalCSS ? g_globalCSS = get_global_css() : g_globalCSS = "";
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_GLOBAL_CSS,
            MF_BYCOMMAND | (g_cfg.enableGlobalCSS ? MF_CHECKED : MF_UNCHECKED));
        if (g_vd) { g_vd->reload(); }
        return;

    case IDM_TOGGLE_EPUB_FONTS:
        g_cfg.enableEPUBFonts = !g_cfg.enableEPUBFonts;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_EPUB_FONTS,
            MF_BYCOMMAND | (g_cfg.enableEPUBFonts ? MF_CHECKED : MF_UNCHECKED));
        if (g_cMain) { g_cMain->clear_font_cache(); }
        if (g_cMain && g_cMain->m_fontBin.empty()) { g_cMain->build_font_index(make_temp_dir()); }
        if (g_vd) { g_vd->reload(); }
        return;

    case IDM_TOGGLE_HOVER_PREVIEW:
        g_cfg.enableHoverPreview = !g_cfg.enableHoverPreview;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_HOVER_PREVIEW,
            MF_BYCOMMAND | (g_cfg.enableHoverPreview ? MF_CHECKED : MF_UNCHECKED));
        return;
    case IDM_TOGGLE_CLICK_PREVIEW:
        g_cfg.enableClickPreview = !g_cfg.enableClickPreview;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_CLICK_PREVIEW,
            MF_BYCOMMAND | (g_cfg.enableClickPreview ? MF_CHECKED : MF_UNCHECKED));
        return;
    case IDM_TOGGLE_CUSTOM_FONT:
        g_cfg.enableCustomFont = !g_cfg.enableCustomFont;
        EnableMenuItem(GetMenu(g_hWnd), ID_CHOOSE_FONT, g_cfg.enableCustomFont ? MF_ENABLED : MF_DISABLED);
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_CUSTOM_FONT,
            MF_BYCOMMAND | (g_cfg.enableCustomFont ? MF_CHECKED : MF_UNCHECKED));
        if (g_vd) { g_vd->reload(); }
        return;
    case IDM_TOGGLE_SCROLL_ANIMATION:
        g_cfg.enableScrollAnimation = !g_cfg.enableScrollAnimation;
        timeKillEvent(g_scrollTimer);
        g_scrollTimer = 0;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_SCROLL_ANIMATION,
            MF_BYCOMMAND | (g_cfg.enableScrollAnimation ? MF_CHECKED : MF_UNCHECKED));
        return;
    case IDM_TOGGLE_FRAME_RATE:
        g_cfg.displayFrameRate = !g_cfg.displayFrameRate;
        if (g_cfg.displayFrameRate)
        {
            timeKillEvent(g_framerateTimer);
            g_framerateTimer = timeSetEvent(1000, 0, OnFrameRateTimer, 0, TIME_PERIODIC);
        }
        else
        {
            g_statusBuf.clear();
            timeKillEvent(g_framerateTimer);
            g_framerateTimer = 0;
        }
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_FRAME_RATE,
            MF_BYCOMMAND | (g_cfg.displayFrameRate ? MF_CHECKED : MF_UNCHECKED));
        return;
    case IDM_TOGGLE_TOC_WINDOW:
        g_cfg.displayTOC = !g_cfg.displayTOC;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_TOC_WINDOW,
            MF_BYCOMMAND | (g_cfg.displayTOC ? MF_CHECKED : MF_UNCHECKED));
        LayoutHost();   // 等价旧 PostMessage(g_hWnd, WM_SIZE, 0, 0)
        return;
    case IDM_TOGGLE_SCROLLBAR_WINDOW:
        g_cfg.displayScrollBar = !g_cfg.displayScrollBar;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_SCROLLBAR_WINDOW,
            MF_BYCOMMAND | (g_cfg.displayScrollBar ? MF_CHECKED : MF_UNCHECKED));
        LayoutHost();
        return;
    case IDM_TOGGLE_STATUS_WINDOW:
        g_cfg.displayStatusBar = !g_cfg.displayStatusBar;
        CheckMenuItem(GetMenu(g_hWnd), IDM_TOGGLE_STATUS_WINDOW,
            MF_BYCOMMAND | (g_cfg.displayStatusBar ? MF_CHECKED : MF_UNCHECKED));
        LayoutHost();
        return;

    case ID_EPUB_RELOAD:
        reload();   // RenderHost 命令面
        return;
    case ID_CHOOSE_FONT:
    {
        auto original = g_cfg.font_name;
        int idx = (int)DialogBoxParam(g_hInst,
            MAKEINTRESOURCE(IDD_FONTDLG),
            g_hWnd,
            FontDlgProc,
            0);
        if (idx <= 0)
        {
            g_cfg.font_name = original;
            if (g_vd) { g_vd->reload(); }
        }
        return;
    }
    case ID_FONT_BIGGER:        font_size_step(+1.0f);  return;
    case ID_FONT_SMALLER:       font_size_step(-1.0f);  return;
    case ID_FONT_RESET:         font_size_reset();      return;
    case ID_LINE_HEIGHT_UP:     line_height_step(+0.1f);   return;
    case ID_LINE_HEIGHT_DOWN:   line_height_step(-0.1f);   return;
    case ID_LINE_HEIGHT_RESET:  line_height_reset();        return;
    case ID_WIDTH_BIGGER:       doc_width_step(+50.0f);     return;
    case ID_WIDTH_SMALLER:      doc_width_step(-50.0f);     return;
    case ID_WIDTH_RESET:        doc_width_reset();          return;
    case ID_ZOOM_BIGGER:        zoom_step(+0.1f);           return;
    case ID_ZOOM_SMALLER:       zoom_step(-0.1f);           return;
    case ID_ZOOM_RESET:         zoom_reset();               return;
    case ID_EDIT_COPY:
    {
        if (IsMouseOverWindow(g_hView) && g_cMain)
            g_bootstrap->copy_to_clipboard(g_hWnd, g_cMain->m_sel_text);
        if (IsMouseOverWindow(g_hToc) && g_toc)
            g_bootstrap->copy_to_clipboard(g_hWnd, g_toc->m_sel_text);
        return;
    }
    case ID_FILE_OPEN:
    {
        // 宽路径直传（对齐旧 OpenEpubWithDialog 的宽字符语义）
        wxFileDialog dlg(this, L"打开书籍", wxEmptyString, wxEmptyString,
            L"支持的格式"
            L"(*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr)"
            L"|*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr"
            L"|所有文件 (*.*)|*.*",
            wxFD_OPEN | wxFD_FILE_MUST_EXIST);
        if (dlg.ShowModal() == wxID_OK)
            open_book_path(dlg.GetPath().ToStdWstring());
        return;
    }
    case ID_FILE_EXIT:
        Close(true);
        return;
    case ID_BACKGROUND_COLOR_DEFAULT:
        g_cfg.background_color = g_cfg.default_background_color;
        if (g_vd) { g_vd->reload(); }
        return;
    case ID_BACKGROUND_COLOR_BEIGE:
        g_cfg.background_color = { 246.0f / 255.0f, 243.0f / 255.0f, 233.0f / 255.0f, 1.0f };
        if (g_vd) { g_vd->reload(); }
        return;
    case ID_RESET_ALL:
        g_cMain->m_zoom_factor = 1.0f;
        g_cfg.font_name = g_cfg.default_font_name;
        g_cfg.font_size = g_cfg.default_font_size;
        g_cfg.document_width = g_cfg.default_document_width;
        g_cfg.line_height = g_cfg.default_line_height;
        g_cfg.background_color = g_cfg.default_background_color;
        g_cfg.displayFrameRate = true;
        g_cfg.displayScrollBar = true;
        g_cfg.displayStatusBar = true;
        g_cfg.displayTOC = true;
        g_cfg.enableClickPreview = true;
        g_cfg.enableCSS = true;
        g_cfg.enableCustomFont = false;
        g_cfg.enableEPUBFonts = true;
        g_cfg.enableFontRealtimePreview = true;
        g_cfg.enableGlobalCSS = true;
        g_cfg.enableHoverPreview = true;
        g_cfg.enableScrollAnimation = false;
        CheckAllMenuItem();
        LayoutHost();
        if (g_vd) { g_vd->reload(); }
        return;
    default:
        return;   // 未在旧版处理的 ID（如 IDM_TOGGLE_MENUBAR_WINDOW）同样不响应
    }
}

#ifdef __WXMSW__
// ---------- 自定义消息拦截：解析线程 → g_hWnd（本框架 HWND） ----------
WXLRESULT MainFrame::MSWWindowProc(WXUINT msg, WXWPARAM wp, WXLPARAM lp)
{
    
    switch (msg)
    {
    case WM_EPUB_PARSED:            // 后台解析完成 → 渲染层装配
        on_book_parsed(wp);
        return 0;
    case WM_LOAD_ERROR:             // 加载失败 → 错误页（lp 堆串由内部释放）
        on_book_load_error(wp, lp);
        return 0;
    case WM_EPUB_CACHE_UPDATED:     // 滚动/分章增量
        on_cache_updated(lp);
        return 0;
    case WM_EPUB_OPEN:              // 拖放等旧消息入口（lp 堆串本层释放）
    {
        const wchar_t* file = (const wchar_t*)lp;
        open_book_path(file ? std::wstring(file) : std::wstring());
        CoTaskMemFree((void*)file);
        return 0;
    }
    case WM_DROPFILES:
    {
        wchar_t file[MAX_PATH]{};
        DragQueryFileW((HDROP)wp, 0, file, MAX_PATH);
        DragFinish((HDROP)wp);
        PostMessage(g_hWnd, WM_EPUB_OPEN, 0, (LPARAM)DupPath(file));
        return 0;
    }
    default: break;
    }
    return wxFrame::MSWWindowProc(msg, wp, lp);
}

// ---------- 键盘（frame 级 CHAR_HOOK：F1 / 翻页 / 滚动） ----------
void MainFrame::OnCharHook(wxKeyEvent& e)
{
    const int code = e.GetKeyCode();

    if (code == WXK_F1) { show_about_dialog_wx(); return; }

    // 页面族（DjVu/CBZ）：整页翻页（漫画右开方向可反转）
    if (g_book && g_book->is_paged() && g_vd)
    {
        const bool rtl = g_cfg.comic_rtl;
        const int cur = g_vd->current_page();
        int target = -1;
        if (code == WXK_PAGEDOWN)  target = rtl ? cur - 1 : cur + 1;
        if (code == WXK_PAGEUP) target = rtl ? cur + 1 : cur - 1;
        if (code == WXK_LEFT)  target = rtl ? cur + 1 : cur - 1;
        if (code == WXK_RIGHT) target = rtl ? cur - 1 : cur + 1;
        if (target >= 0 && g_vd->jump_to_page(target))
        {
            UpdateCache();
            InvalidateRect(g_hView, nullptr, FALSE);
            return;
        }
    }

    RECT rc; ::GetClientRect(g_hWnd, &rc);
    float page = (float)(rc.bottom - rc.top);
    float line = g_cMain->m_line_height;

    float delta = 0.f;
    switch (code)
    {
    case WXK_UP:    delta = -line;  break;
    case WXK_DOWN:  delta = line;   break;
    case WXK_PAGEUP: delta = -page;  break;
    case WXK_PAGEDOWN:  delta = page;   break;
    default:        break;
    }
    if (delta == 0.f) { e.Skip(); return; }

    float vd_height;
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        vd_height = g_vd->m_height;
    }
    float old = g_offsetY.load(std::memory_order_relaxed);
    float desired;
    do {
        desired = std::clamp(old + delta, -1.0f, std::max(0.0f, vd_height - page));
    } while (!g_offsetY.compare_exchange_weak(old, desired,
        std::memory_order_relaxed, std::memory_order_relaxed));

    UpdateCache();
    InvalidateRect(g_hView, nullptr, FALSE);
}
#endif