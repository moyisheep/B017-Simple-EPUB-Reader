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
#include "Theme.h"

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
#include <wx/notebook.h>
#include <wx/spinctrl.h>
#include <wx/combobox.h>
#include <wx/checkbox.h>
#include <wx/stattext.h>
#include <wx/panel.h>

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
    // 无书时 g_cHome 也需重绘；视图窗口同步刷新
    if (g_hView) InvalidateRect(g_hView, nullptr, TRUE);
    extern HWND g_hHomepage;   // RenderHost.cpp 定义
    if (g_hHomepage) InvalidateRect(g_hHomepage, nullptr, TRUE);
}

// ---------- 关于窗口（旧 show_about_dialog 为 MainWindow.cpp 内 static，壳层用 wx 复刻） ----------
// 把 dlg.about.body 里的字面 "\\r\\n" 还原成真正的换行（.lang 约定）
static std::wstring unescape_newlines(std::wstring s)
{
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == L'\\' && i + 3 < s.size()
            && s[i + 1] == L'r' && s[i + 2] == L'\\' && s[i + 3] == L'n')
        {
            out += L"\r\n";
            i += 3;
        }
        else out += s[i];
    }
    return out;
}

static void show_about_dialog_wx()
{
    std::wstring title = lang::tr_or("dlg.about.title", L"关于 SimpleReader");
    std::wstring body = unescape_newlines(lang::tr_or("dlg.about.body", L""));
    if (body.empty()) body = L"SimpleReader — 轻量本地图书阅读器";
    wxDialog dlg(nullptr, wxID_ANY, title,
        wxDefaultPosition, wxSize(560, 420),
        wxDEFAULT_DIALOG_STYLE);
    auto* txt = new wxTextCtrl(&dlg, wxID_ANY, body,
        wxDefaultPosition, wxDefaultSize,
        wxTE_MULTILINE | wxTE_READONLY | wxTE_AUTO_URL);
    auto* ok = new wxButton(&dlg, wxID_OK, lang::tr_or("dlg.ok", L"确定"));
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

// ---------- M4-A：偏好设置对话框 ----------
// wxDialog + wxNotebook（排版/显示/行为 三个 Tab）。
// 确定 = 逐项应用（与各设置现有命令体同款应用逻辑 + 回写当前书 record）；
// 取消 = 不动任何设置。
void MainFrame::ShowPreferences()
{
    auto label = [](const char* key, const wchar_t* fb) {
        return wxString(lang::tr_or(key, fb));
    };

    wxDialog dlg(this, wxID_ANY, label("dlg.prefs.title", L"偏好设置"),
        wxDefaultPosition, wxSize(560, 560), wxDEFAULT_DIALOG_STYLE);
    auto* nb = new wxNotebook(&dlg, wxID_ANY);

    // ---- Tab 1：排版 ----
    wxSpinCtrl* spFont = nullptr;
    wxSpinCtrlDouble* spLine = nullptr;
    wxSpinCtrl* spPara = nullptr;
    wxSpinCtrlDouble* spIndent = nullptr;
    wxCheckBox* chkJustify = nullptr;
    wxCheckBox* chkOverSize = nullptr;
    wxCheckBox* chkOverFont = nullptr;
    {
        auto* page = new wxPanel(nb, wxID_ANY);
        auto* grid = new wxFlexGridSizer(2, 14, 14);
        grid->AddGrowableCol(1, 1);

        spFont   = new wxSpinCtrl(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 8, 48, g_cfg.font_size);
        spLine   = new wxSpinCtrlDouble(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 1.0, 3.0, g_cfg.line_height, 0.05);
        spPara   = new wxSpinCtrl(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 0, 40, g_cfg.paragraph_spacing_px);
        spIndent = new wxSpinCtrlDouble(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 0.0, 3.0, g_cfg.first_line_indent_em, 0.1);
        chkJustify = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.justify", L"两端对齐"));
        chkOverSize = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.override_size", L"正文字号覆盖（忽略书内字号）"));
        chkOverFont = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.override_font", L"正文字体覆盖（忽略书内字体）"));
        chkJustify->SetValue(g_cfg.text_align_justify);
        chkOverSize->SetValue(g_cfg.body_font_override);
        chkOverFont->SetValue(g_cfg.body_font_family_override);

        auto addRow = [&](wxWindow* ctl, const char* key, const wchar_t* fb) {
            grid->Add(new wxStaticText(page, wxID_ANY, label(key, fb)), 0, wxALIGN_CENTER_VERTICAL);
            grid->Add(ctl, 0, wxEXPAND);
        };
        addRow(spFont,   "dlg.prefs.font_size", L"正文字号");
        addRow(spLine,   "dlg.prefs.line_height", L"行距");
        addRow(spPara,   "dlg.prefs.para_space", L"段间距（px）");
        addRow(spIndent, "dlg.prefs.indent", L"首行缩进（em）");
        grid->Add(chkJustify, 0, wxEXPAND);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(chkOverSize, 0, wxEXPAND);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(chkOverFont, 0, wxEXPAND);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));

        page->SetSizer(grid);
        nb->AddPage(page, label("dlg.prefs.tab.typography", L"排版"));
    }

    // ---- Tab 2：显示 ----
    wxComboBox* cmbTheme = nullptr;
    wxCheckBox* chkPaged = nullptr;
    wxSpinCtrl* spMargin = nullptr;
    wxCheckBox* chkToc = nullptr;
    wxCheckBox* chkStatus = nullptr;
    wxCheckBox* chkScroll = nullptr;
    wxCheckBox* sbChk[kStatusItemCount] = {};   // F2.4：状态栏 12 类信息位开关
    {
        auto* page = new wxPanel(nb, wxID_ANY);
        auto* grid = new wxFlexGridSizer(2, 14, 14);
        grid->AddGrowableCol(1, 1);

        wxArrayString themeNames;
        themeNames.Add(label("theme.light", L"浅色"));
        themeNames.Add(label("theme.sepia", L"米色"));
        themeNames.Add(label("theme.dark", L"夜间"));
        themeNames.Add(label("theme.green", L"护眼"));
        themeNames.Add(label("theme.contrast", L"高对比"));
        cmbTheme = new wxComboBox(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, wxDefaultSize, themeNames, wxCB_READONLY);
        cmbTheme->SetSelection(std::clamp(theme::id(), 0, (int)themeNames.size() - 1));

        chkPaged = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.paged_mode", L"分页模式（A4 版式）"));
        chkPaged->SetValue(g_cfg.page_mode != 0);
        spMargin = new wxSpinCtrl(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 5, 60, g_cfg.page_margin_mm);
        chkToc    = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.show_toc", L"显示目录栏"));
        chkToc->SetValue(g_cfg.displayTOC);
        chkStatus = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.show_statusbar", L"显示状态栏"));
        chkStatus->SetValue(g_cfg.displayStatusBar);
        chkScroll = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.show_scrollbar", L"显示滚动条"));
        chkScroll->SetValue(g_cfg.displayScrollBar);

        grid->Add(new wxStaticText(page, wxID_ANY, label("dlg.prefs.theme", L"主题")), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(cmbTheme, 0, wxEXPAND);
        grid->Add(chkPaged, 0, wxEXPAND);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(new wxStaticText(page, wxID_ANY, label("dlg.prefs.page_margin", L"页边距（mm）")), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(spMargin, 0, wxEXPAND);
        grid->Add(chkToc, 0, wxEXPAND);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(chkStatus, 0, wxEXPAND);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(chkScroll, 0, wxEXPAND);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));

        // F2.4：状态栏显示项组（12 类信息位逐项显隐，与右键菜单同一份 [statusbar] 配置）
        //（wx 3.3 起 wxStaticBox 不再是窗口：复选框父窗口用 page 本体）
        auto* sbBox = new wxStaticBoxSizer(wxVERTICAL, page,
            label("dlg.prefs.statusbar_items", L"状态栏显示项"));
        auto* sbGrid = new wxGridSizer(3, 0, 0);
        for (int i = 0; i < kStatusItemCount; ++i)
        {
            sbChk[i] = new wxCheckBox(page, wxID_ANY,
                lang::tr_or(kStatusItems[i].lang_key, kStatusItems[i].label_fb));
            sbChk[i]->SetValue(g_cfg.status_item_visible(kStatusItems[i].ini_key));
            sbGrid->Add(sbChk[i], 0, wxEXPAND);
        }
        sbBox->Add(sbGrid, 0, wxEXPAND | wxALL, 4);

        auto* pageV = new wxBoxSizer(wxVERTICAL);
        pageV->Add(grid, 0, wxEXPAND | wxBOTTOM, 10);
        pageV->Add(sbBox, 0, wxEXPAND);
        page->SetSizer(pageV);
        nb->AddPage(page, label("dlg.prefs.tab.display", L"显示"));
    }

    // ---- Tab 3：行为 ----
    wxSpinCtrl* spAuto = nullptr;
    {
        auto* page = new wxPanel(nb, wxID_ANY);
        auto* grid = new wxFlexGridSizer(2, 14, 14);
        grid->AddGrowableCol(1, 1);

        spAuto = new wxSpinCtrl(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 0, 2000, g_cfg.autoscroll_px);
        grid->Add(new wxStaticText(page, wxID_ANY, label("dlg.prefs.autoscroll", L"自动滚屏速度（px/s，0=关）")), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(spAuto, 0, wxEXPAND);

        page->SetSizer(grid);
        nb->AddPage(page, label("dlg.prefs.tab.behavior", L"行为"));
    }

    // ---- 按钮 + 整体布局 ----
    auto* ok = new wxButton(&dlg, wxID_OK, label("dlg.ok", L"确定"));
    auto* cancel = new wxButton(&dlg, wxID_CANCEL, label("dlg.cancel", L"取消"));
    auto* top = new wxBoxSizer(wxVERTICAL);
    top->Add(nb, 1, wxEXPAND | wxALL, 12);
    auto* bottom = new wxBoxSizer(wxHORIZONTAL);
    bottom->AddStretchSpacer();
    bottom->Add(ok, 0, wxALIGN_CENTER | wxALL, 10);
    bottom->Add(cancel, 0, wxALIGN_CENTER | wxALL, 10);
    bottom->AddStretchSpacer();
    top->Add(bottom, 0, wxEXPAND);
    dlg.SetSizer(top);
    dlg.SetSize(wxSize(560, 600));
    dlg.CenterOnParent();

    if (dlg.ShowModal() != wxID_OK) return;   // 取消 = 不动

    // ---- 确定：逐项应用（与各设置现有命令体同款） ----
    // 排版
    g_cfg.font_size = spFont->GetValue();
    g_cfg.line_height = (float)spLine->GetValue();
    g_cfg.paragraph_spacing_px = spPara->GetValue();
    g_cfg.first_line_indent_em = (float)spIndent->GetValue();
    g_cfg.text_align_justify = chkJustify->GetValue();
    g_cfg.body_font_override = chkOverSize->GetValue();
    g_cfg.body_font_family_override = chkOverFont->GetValue();
    if (g_cMain) g_cMain->clear_font_cache();   // 字号变化 → 清文本布局缓存

    // 显示：主题（ComboBox 索引 == 预设 ID，与菜单顺序一致）
    const int themeSel = cmbTheme->GetSelection();
    if (themeSel >= theme::LIGHT && themeSel <= theme::CONTRAST)
        theme::apply(themeSel);
    g_cfg.page_mode = chkPaged->GetValue() ? 1 : 0;
    g_cfg.page_margin_mm = spMargin->GetValue();
    g_cfg.displayTOC = chkToc->GetValue();
    g_cfg.displayStatusBar = chkStatus->GetValue();
    g_cfg.displayScrollBar = chkScroll->GetValue();

    // 行为：自动滚屏
    g_cfg.autoscroll_px = spAuto->GetValue();

    // F2.4：状态栏逐项显隐（[statusbar] 12 类信息位）
    for (int i = 0; i < kStatusItemCount; ++i)
        g_cfg.statusbar_items[kStatusItems[i].ini_key] = sbChk[i]->GetValue() ? 1 : 0;

    // 全局 CSS 重建（段距/缩进/对齐/覆盖走 g_globalCSS 注入）
    g_globalCSS = g_cfg.enableGlobalCSS ? get_global_css() : "";
    g_cfg.save_global();

    // 修复"每书记录覆盖全局设置导致改字号开旧书不生效"：新排版值同时写入当前书 record
    if (g_recorder)
    {
        g_recorder->m_book_record.fontSize = g_cfg.font_size;
        g_recorder->m_book_record.lineHeightMul = g_cfg.line_height;
        g_recorder->m_book_record.docWidth = g_cfg.document_width;
        g_recorder->flush();
    }

    statusbar_refresh();                 // 隐藏项立即从状态栏消失
    if (g_vd) { g_vd->reload(); UpdateCache(); }   // 重排并重推常驻状态项
    if (g_cfg.autoscroll_px > 0 && g_scrollTimer == 0)
    {
        g_scrollTimer = timeSetEvent(g_cfg.scroll_update_interval_ms, 0, OnScrollTimer, 0, TIME_PERIODIC);
    }

    apply_night_mode();
    SyncMenuState();
    LayoutHost();   // 显隐变化 → 重排
    InvalidateRect(g_hWnd, nullptr, TRUE);
    if (g_hToc) InvalidateRect(g_hToc, nullptr, TRUE);
    if (g_bootstrap) g_bootstrap->build_homepage();   // 主题可能变化 → 主页换肤
}

MainFrame::MainFrame()
    : wxFrame(nullptr, wxID_ANY, a2w(g_cfg.appName), wxDefaultPosition, wxSize(800, 600))
{
    // 主框架即旧 g_hWnd：标题沿用 g_cfg.appName（现有 SetWindowTextW(g_hWnd) 自动生效）
    g_hWnd = GetHWND();  // 窗口创建即拿到 HWND

    // C1：恢复上次窗口位置/尺寸（无记录或越界时保持默认）
    {
        if (g_cfg.win_w > 100 && g_cfg.win_h > 100) {
            SetSize(g_cfg.win_x, g_cfg.win_y, g_cfg.win_w, g_cfg.win_h);
        }
        if (g_cfg.win_maximized) Maximize(true);
    }

    // ---------- 菜单栏：从 lang::tr_or 走多语言（需在语言切换后可重建） ----------
    RebuildMenus();
    m_hMenu = (void*)::GetMenu(g_hWnd);   // 保存原生菜单句柄，供隐藏/恢复用

    // 快捷键（对齐 README 快捷键表；Ctrl+O 已随菜单标签生效）
    wxAcceleratorEntry accels[] = {
        { wxACCEL_NORMAL,  WXK_F5,                 ID_EPUB_RELOAD },
        { wxACCEL_NORMAL,  WXK_F2,                 IDM_BOOKMARK_ADD },   // D1
        { wxACCEL_ALT,     WXK_LEFT,               IDM_NAV_BACK },       // D4
        { wxACCEL_CTRL | wxACCEL_ALT, WXK_DOWN, IDM_AUTOSCROLL_FASTER },  // D6
        { wxACCEL_CTRL | wxACCEL_ALT, WXK_UP,   IDM_AUTOSCROLL_SLOWER },  // D6
        { wxACCEL_NORMAL,  WXK_TAB,                IDM_TOGGLE_TOC_WINDOW },
        { wxACCEL_CTRL,    WXK_ADD,                ID_FONT_BIGGER },
        { wxACCEL_CTRL,    WXK_NUMPAD_ADD,         ID_FONT_BIGGER },
        { wxACCEL_CTRL,    '=',                    ID_FONT_BIGGER },
        { wxACCEL_CTRL,    WXK_SUBTRACT,           ID_FONT_SMALLER },
        { wxACCEL_CTRL,    WXK_NUMPAD_SUBTRACT,    ID_FONT_SMALLER },
        { wxACCEL_CTRL,    WXK_BACK,               ID_FONT_RESET },
        { wxACCEL_CTRL,    ',',                    IDM_PREFERENCES },     // Ctrl+, 偏好设置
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

    // 夜间模式主题 + 菜单勾选全量按 g_cfg 同步（替代 Tools.cpp CheckAllMenuItem）
    apply_night_mode();
    SyncMenuState();
    ShowMenuBar(g_cfg.displayMenuBar);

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

    // wxPanel 默认带 WS_EX_COMPOSITED，会阻断子窗口 DXGI flip 交换链上屏（黑屏），移除
    SetWindowLongPtrW(hPanel, GWL_EXSTYLE,
        GetWindowLongPtrW(hPanel, GWL_EXSTYLE) & ~WS_EX_COMPOSITED);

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

    // M4-B：主页双击 → 打开文件对话框（回调模式：HomePage 层不依赖 wx）
    homepage_set_open_cb([this]() {
        wxFileDialog dlg(this, lang::tr_or("dlg.open_title", L"打开电子书"),
            wxEmptyString, wxEmptyString,
            L"支持的格式"
            L"(*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr)"
            L"|*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr"
            L"|所有文件 (*.*)|*.*",
            wxFD_OPEN | wxFD_FILE_MUST_EXIST);
        if (dlg.ShowModal() == wxID_OK)
            open_book_path(dlg.GetPath().ToStdWstring());
        });

    // 命令行 argv[1] 打开文件
    wxApp* app = wxTheApp;
    if (app->argc > 1) {
        const std::wstring firstFile = app->argv[1].ToStdWstring();
        if (fs::exists(firstFile))
            open_book_path(firstFile);
    }

    // 夜间/漫画初始状态（兜底再刷一遍）
    apply_night_mode();
    SyncMenuState();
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

// ---------- 菜单状态同步（wx 菜单勾选/启用） ----------
void MainFrame::Check(int id, bool on)
{
    if (wxMenuBar* mb = GetMenuBar()) { mb->Check(id, on); return; }
    if (m_hMenu)
        ::CheckMenuItem((HMENU)m_hMenu, id,
            MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
}

void MainFrame::EnableItem(int id, bool on)
{
    if (wxMenuBar* mb = GetMenuBar()) { mb->Enable(id, on); return; }
    if (m_hMenu)
        ::EnableMenuItem((HMENU)m_hMenu, id,
            MF_BYCOMMAND | (on ? MF_ENABLED : MF_DISABLED));
}

void MainFrame::SyncMenuState()
{
    Check(IDM_TOGGLE_NIGHT, g_cfg.night_mode != 0);
    Check(IDM_COMIC_RTL, g_cfg.comic_rtl);
    Check(IDM_COMIC_FIT_WIDTH, g_cfg.comic_fit_width);
    Check(IDM_VIEW_PAGED, g_cfg.page_mode != 0);
    Check(IDM_TOGGLE_EPUB_FONTS, g_cfg.enableEPUBFonts);
    Check(IDM_TOGGLE_HOVER_PREVIEW, g_cfg.enableHoverPreview);
    Check(IDM_TOGGLE_CLICK_PREVIEW, g_cfg.enableClickPreview);
    Check(IDM_TOGGLE_SCROLL_ANIMATION, g_cfg.enableScrollAnimation);
    Check(IDM_TOGGLE_GLOBAL_CSS, g_cfg.enableGlobalCSS);
    Check(IDM_TOGGLE_CSS, g_cfg.enableCSS);
    Check(IDM_TOGGLE_CUSTOM_FONT, g_cfg.enableCustomFont);
    Check(IDM_TOGGLE_FRAME_RATE, g_cfg.displayFrameRate);
    Check(IDM_TOGGLE_STATUS_WINDOW, g_cfg.displayStatusBar);
    Check(IDM_TOGGLE_TOC_WINDOW, g_cfg.displayTOC);
    Check(IDM_TOGGLE_SCROLLBAR_WINDOW, g_cfg.displayScrollBar);
    Check(IDM_TOGGLE_MENUBAR_WINDOW, g_cfg.displayMenuBar);
    // D7：排版勾选
    Check(IDM_LAYOUT_PARA_SPACE, g_cfg.paragraph_spacing_px > 0);
    Check(IDM_LAYOUT_INDENT,     g_cfg.first_line_indent_em > 0);
    Check(IDM_LAYOUT_JUSTIFY,    g_cfg.text_align_justify);
    // M4：正文覆盖勾选
    Check(IDM_LAYOUT_OVERRIDE,      g_cfg.body_font_override);
    Check(IDM_LAYOUT_OVERRIDE_FONT, g_cfg.body_font_family_override);
    // D6：自动滚屏勾选
    Check(IDM_AUTOSCROLL_TOGGLE, g_cfg.autoscroll_px > 0);
    // C2：主题互斥勾选
    Check(IDM_THEME_LIGHT,    theme::id() == theme::LIGHT);
    Check(IDM_THEME_SEPIA,    theme::id() == theme::SEPIA);
    Check(IDM_THEME_DARK,     theme::id() == theme::DARK);
    Check(IDM_THEME_GREEN,    theme::id() == theme::GREEN);
    Check(IDM_THEME_CONTRAST, theme::id() == theme::CONTRAST);
    EnableItem(ID_CHOOSE_FONT, g_cfg.enableCustomFont);
}

void MainFrame::ShowMenuBar(bool show)
{
    HWND h = GetHWND();
    // 菜单句柄直接从 wxMenuBar 取（::GetMenu 在框架刚创建时可能是 0，避免快照竞态）
    if (wxMenuBar* mb = GetMenuBar()) m_hMenu = (void*)mb->GetHMenu();
    if (!m_hMenu) m_hMenu = (void*)::GetMenu(h);
    if (show) {
        if (m_hMenu) ::SetMenu(h, (HMENU)m_hMenu);
    } else {
        ::SetMenu(h, nullptr);
    }
    ::DrawMenuBar(h);
    // 菜单占用的客户区高度变化 → 触发重排（sizer + 渲染宿主）
    SendSizeEvent();
}

// ---------- 菜单重建（语言切换后调用） ----------
void MainFrame::RebuildMenus()
{
    // 先清空旧菜单栏
    SetMenuBar(nullptr);

    auto* menuFile = new wxMenu();
    menuFile->Append(ID_FILE_OPEN, lang::tr_or("menu.file.open", L"打开(&O)...\tCtrl+O"));
    menuFile->AppendSeparator();
    menuFile->Append(ID_FILE_EXIT, lang::tr_or("menu.file.exit", L"退出(&X)"));
    menuFile->AppendSeparator();
    menuFile->Append(ID_APP_ABOUT, lang::tr_or("menu.file.about", L"关于 SimpleReader(&A)"));

    auto* menuSet = new wxMenu();
    // M4-A：设置菜单顶部入口——偏好设置（分派见 HandleCommand IDM_PREFERENCES）
    menuSet->Append(IDM_PREFERENCES, lang::tr_or("menu.settings.preferences", L"偏好设置(&P)...\tCtrl+,"));
    menuSet->AppendSeparator();
    menuSet->Append(IDM_TOGGLE_EPUB_FONTS, lang::tr_or("menu.settings.epub_fonts", L"加载 EPUB 自带字体"));
    menuSet->Append(IDM_TOGGLE_HOVER_PREVIEW, lang::tr_or("menu.settings.hover_preview", L"启用 悬停预览"));
    menuSet->Append(IDM_TOGGLE_CLICK_PREVIEW, lang::tr_or("menu.settings.click_preview", L"启用 点击预览"));
    menuSet->Append(IDM_TOGGLE_SCROLL_ANIMATION, lang::tr_or("menu.settings.scroll_animation", L"启用 滚动动画"));
    menuSet->Append(IDM_VIEW_PAGED, lang::tr_or("menu.settings.paged_mode", L"分页模式（A4 版式）"));
    menuSet->AppendSeparator();
    menuSet->Append(IDM_STATS, lang::tr_or("menu.settings.stats", L"阅读统计"));
    auto* menuLang = new wxMenu();
    menuLang->Append(IDM_LANG_AUTO, lang::tr_or("menu.settings.lang_auto", L"自动（跟随系统）"));
    menuLang->Append(IDM_LANG_ZH, lang::tr_or("menu.settings.lang_zh", L"简体中文"));
    menuLang->Append(IDM_LANG_EN, lang::tr_or("menu.settings.lang_en", L"English"));
    menuSet->AppendSubMenu(menuLang, lang::tr_or("menu.settings.language", L"语言(&L)"));
    menuSet->Append(IDM_SHOT, lang::tr_or("menu.settings.shot", L"保存当前画面（截图）"));
    menuSet->AppendSeparator();
    menuSet->Append(IDM_TOGGLE_GLOBAL_CSS, lang::tr_or("menu.settings.global_css", L"加载 全局 CSS"));
    menuSet->Append(IDM_TOGGLE_CSS, lang::tr_or("menu.settings.epub_css", L"加载 EPUB CSS"));
    menuSet->AppendSeparator();
    menuSet->Append(IDM_TOGGLE_CUSTOM_FONT, lang::tr_or("menu.settings.custom_font", L"启用 自定义字体"));
    menuSet->Append(ID_CHOOSE_FONT, lang::tr_or("menu.settings.choose_font", L"选择字体"));
    auto* menuFont = new wxMenu();
    menuFont->Append(ID_FONT_BIGGER, lang::tr_or("menu.font_size.up", L"+ 增大"));
    menuFont->Append(ID_FONT_SMALLER, lang::tr_or("menu.font_size.down", L"- 减小"));
    menuFont->Append(ID_FONT_RESET, lang::tr_or("menu.font_size.reset", L"o 恢复"));
    menuSet->AppendSubMenu(menuFont, lang::tr_or("menu.font_size", L"字体大小"));
    auto* menuLine = new wxMenu();
    menuLine->Append(ID_LINE_HEIGHT_UP, lang::tr_or("menu.line_height.up", L"+ 增大"));
    menuLine->Append(ID_LINE_HEIGHT_DOWN, lang::tr_or("menu.line_height.down", L"- 减小"));
    menuLine->Append(ID_LINE_HEIGHT_RESET, lang::tr_or("menu.line_height.reset", L"o 恢复"));
    menuSet->AppendSubMenu(menuLine, lang::tr_or("menu.line_height", L"行间距"));
    auto* menuWidth = new wxMenu();
    menuWidth->Append(ID_WIDTH_BIGGER, lang::tr_or("menu.doc_width.up", L"+ 增大"));
    menuWidth->Append(ID_WIDTH_SMALLER, lang::tr_or("menu.doc_width.down", L"- 减小"));
    menuWidth->Append(ID_WIDTH_RESET, lang::tr_or("menu.doc_width.reset", L"o 恢复"));
    menuSet->AppendSubMenu(menuWidth, lang::tr_or("menu.doc_width", L"文档宽度"));
    auto* menuZoom = new wxMenu();
    menuZoom->Append(ID_ZOOM_BIGGER, lang::tr_or("menu.doc_zoom.up", L"+ 增大"));
    menuZoom->Append(ID_ZOOM_SMALLER, lang::tr_or("menu.doc_zoom.down", L"- 减小"));
    menuZoom->Append(ID_ZOOM_RESET, lang::tr_or("menu.doc_zoom.reset", L"o 恢复"));
    menuSet->AppendSubMenu(menuZoom, lang::tr_or("menu.doc_zoom", L"文档缩放倍率"));
    menuSet->AppendSeparator();
    menuSet->Append(IDM_COMIC_RTL, lang::tr_or("menu.comic_rtl", L"漫画 右开（日漫方向）"));
    menuSet->Append(IDM_COMIC_FIT_WIDTH, lang::tr_or("menu.comic_fit_width", L"漫画 适宽"));
    menuSet->AppendSeparator();
    // D7：排版参数（经全局 CSS 注入）
    {
        auto* menuLayout = new wxMenu();
        menuLayout->Append(IDM_LAYOUT_PARA_SPACE, lang::tr_or("layout.para_space", L"段间距（开/关）"));
        menuLayout->Append(IDM_LAYOUT_INDENT,    lang::tr_or("layout.indent", L"首行缩进（开/关）"));
        menuLayout->Append(IDM_LAYOUT_JUSTIFY,   lang::tr_or("layout.justify", L"两端对齐"));
        menuLayout->AppendSeparator();
        menuLayout->Append(IDM_LAYOUT_OVERRIDE,
            lang::tr_or("layout.override_size", L"正文字号覆盖（忽略书内字号）"));
        menuLayout->Append(IDM_LAYOUT_OVERRIDE_FONT,
            lang::tr_or("layout.override_font", L"正文字体覆盖（忽略书内字体）"));
        menuSet->AppendSubMenu(menuLayout, lang::tr_or("menu.layout", L"排版"));
    }
    // D1：书签（动态跳转列表；列表变化时 RebuildMenus 重建）
    {
        auto* menuBm = new wxMenu();
        menuBm->Append(IDM_BOOKMARK_ADD, lang::tr_or("bookmark.add", L"添加书签	F2"));
        const auto bmList = g_recorder ? g_recorder->listBookmarks()
                                       : std::vector<ReadingRecorder::Bookmark>{};
        if (!bmList.empty()) menuBm->AppendSeparator();
        m_bookmarks.clear();
        int n = 0;
        for (const auto& bm : bmList) {
            if (n >= 40) break;
            const std::wstring wlabel = a2w(bm.label);
            menuBm->Append(IDM_BOOKMARK_JUMP_BASE + n,
                lang::tr_or("bookmark.jump", L"跳转：") + wlabel);
            m_bookmarks.push_back(BmEntry{ bm.id, bm.spine_id, bm.offset, wlabel });
            ++n;
        }
        menuSet->AppendSubMenu(menuBm, lang::tr_or("menu.bookmarks", L"书签"));
    }
    menuSet->Append(ID_RESET_ALL, lang::tr_or("menu.settings.reset_all", L"恢复默认"));

    auto* menuView = new wxMenu();
    menuView->Append(IDM_TOGGLE_TOC_WINDOW, lang::tr_or("menu.view.toc", L"目录栏"));
    menuView->Append(IDM_TOGGLE_STATUS_WINDOW, lang::tr_or("menu.view.statusbar", L"状态栏"));
    menuView->Append(IDM_TOGGLE_SCROLLBAR_WINDOW, lang::tr_or("menu.view.scrollbar", L"滚动条"));
    menuView->Append(IDM_TOGGLE_MENUBAR_WINDOW, lang::tr_or("menu.view.menubar", L"菜单栏"));
    menuView->Append(IDM_TOGGLE_FRAME_RATE, lang::tr_or("menu.view.frame_rate", L"显示 帧率"));
    menuView->AppendSeparator();
    menuView->Append(IDM_TOGGLE_NIGHT, lang::tr_or("menu.view.night_mode", L"夜间模式"));
    // C2：主题子菜单（夜间模式为 dark 的旧别名，两者任一切换都走 theme::apply）
    auto* menuTheme = new wxMenu();
    menuTheme->Append(IDM_THEME_LIGHT, lang::tr_or("theme.light", L"浅色"));
    menuTheme->Append(IDM_THEME_SEPIA, lang::tr_or("theme.sepia", L"米色"));
    menuTheme->Append(IDM_THEME_DARK, lang::tr_or("theme.dark", L"夜间"));
    menuTheme->Append(IDM_THEME_GREEN, lang::tr_or("theme.green", L"护眼"));
    menuTheme->Append(IDM_THEME_CONTRAST, lang::tr_or("theme.contrast", L"高对比"));
    menuView->AppendSubMenu(menuTheme, lang::tr_or("menu.view.theme", L"主题"));
    // D6 自动滚屏
    menuView->AppendSeparator();
    menuView->Append(IDM_AUTOSCROLL_TOGGLE, lang::tr_or("menu.autoscroll", L"自动滚屏"));
    menuView->Append(IDM_AUTOSCROLL_FASTER, lang::tr_or("menu.autoscroll_faster", L"滚屏加速 (Ctrl+Alt+↓)"));
    menuView->Append(IDM_AUTOSCROLL_SLOWER, lang::tr_or("menu.autoscroll_slower", L"滚屏减速 (Ctrl+Alt+↑)"));

    auto* menuBar = new wxMenuBar();
    menuBar->Append(menuFile, lang::tr_or("menu.file", L"&文件"));
    menuBar->Append(menuSet, lang::tr_or("menu.settings", L"&设置"));
    menuBar->Append(menuView, lang::tr_or("menu.view", L"&显示"));
    SetMenuBar(menuBar);
    m_hMenu = (void*)menuBar->GetHMenu();   // 语言重建后同步原生句柄
}

// ---------- C4 沉浸模式：全屏 + 隐藏菜单栏/状态栏/目录栏/滚动条 ----------
void MainFrame::ToggleImmersive()
{
    if (!m_immersive) {
        m_savedTOC = g_cfg.displayTOC ? 1 : 0;
        m_savedStatus = g_cfg.displayStatusBar ? 1 : 0;
        m_savedScroll = g_cfg.displayScrollBar ? 1 : 0;
        m_savedMenu = g_cfg.displayMenuBar ? 1 : 0;
        g_cfg.displayTOC = 0;
        g_cfg.displayStatusBar = 0;
        g_cfg.displayScrollBar = 0;
        ShowMenuBar(false);
        ShowFullScreen(true, wxFULLSCREEN_NOBORDER | wxFULLSCREEN_NOCAPTION);
        SyncMenuState();
    } else {
        g_cfg.displayTOC = m_savedTOC;
        g_cfg.displayStatusBar = m_savedStatus;
        g_cfg.displayScrollBar = m_savedScroll;
        ShowMenuBar(m_savedMenu != 0);
        ShowFullScreen(false);
        SyncMenuState();
    }
    m_immersive = !m_immersive;
    LayoutHost();
}

void MainFrame::OnClose(wxCloseEvent& e)
{
    // C1：窗口位置/尺寸记忆（销毁宿主前抓取）
    {
        RECT rc{};
        if (GetWindowRect(GetHWND(), &rc)) {
            g_cfg.save_window_rect(rc.left, rc.top,
                rc.right - rc.left, rc.bottom - rc.top,
                IsZoomed(GetHWND()) != FALSE);
        }
        g_cfg.save_global();
    }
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
    // wx MSW 用有符号 16 位（WXWORD=short）传递菜单命令 ID：resource.h 里
    // 40000+ 的资源 ID 会被符号扩展成负数（40048 -> -25488），导致 switch 全部落空。
    // 这里统一还原成 0..65535 的无符号值。
    int id = e.GetId();
    if (id < 0) id = (int)(unsigned short)(id & 0xFFFF);
    HandleCommand(id);
}

void MainFrame::OnContextMenu(wxContextMenuEvent&)
{
    // 旧 WM_CONTEXTMENU（IDR_POPUP）wx 复刻：复制/目录栏/刷新/选择字体/背景色
    wxMenu popup;
    popup.Append(ID_EDIT_COPY, L"复制");
    popup.Append(IDM_TOGGLE_TOC_WINDOW, L"显示目录栏");
    popup.Append(IDM_TOGGLE_MENUBAR_WINDOW, L"显示/隐藏菜单栏");
    popup.Append(ID_EPUB_RELOAD, L"刷新");
    popup.Append(ID_CHOOSE_FONT, L"选择字体");
    popup.AppendSeparator();
    auto* bg = new wxMenu();
    bg->Append(ID_BACKGROUND_COLOR_DEFAULT, L"默认");
    bg->Append(ID_BACKGROUND_COLOR_BEIGE, L"米色");
    popup.AppendSubMenu(bg, L"背景色");
    // F2.4：状态栏项子菜单（12 类信息位逐项勾选显隐；命令分派见 HandleCommand）
    {
        auto* sbMenu = new wxMenu();
        for (int i = 0; i < kStatusItemCount; ++i)
            sbMenu->AppendCheckItem(IDM_STATUS_ITEM_BASE + i,
                lang::tr_or(kStatusItems[i].lang_key, kStatusItems[i].label_fb));
        popup.AppendSubMenu(sbMenu,
            lang::tr_or("status.item.menu", L"状态栏项"));
        for (int i = 0; i < kStatusItemCount; ++i)
            popup.Check(IDM_STATUS_ITEM_BASE + i,
                g_cfg.status_item_visible(kStatusItems[i].ini_key));
    }

    popup.Check(IDM_TOGGLE_TOC_WINDOW, g_cfg.displayTOC != 0);
    popup.Check(IDM_TOGGLE_MENUBAR_WINDOW, g_cfg.displayMenuBar);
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
        // C2：夜间模式 = dark 主题的快捷开关（与主题子菜单互为同源）
        if (theme::id() == theme::DARK) theme::apply(theme::LIGHT);
        else theme::apply(theme::DARK);
        apply_night_mode();
        SyncMenuState();
        g_cfg.save_global();
        UpdateCache();
        if (g_bootstrap) g_bootstrap->build_homepage();   // M4-B：主页配色同步
        return;

    case IDM_THEME_LIGHT:
    case IDM_THEME_SEPIA:
    case IDM_THEME_DARK:
    case IDM_THEME_GREEN:
    case IDM_THEME_CONTRAST: {
        // C2：主题切换——token 刷新 + 正文/面板全量重绘 + 持久化
        const int preset = (id - IDM_THEME_LIGHT) + theme::LIGHT;
        theme::apply(preset);
        apply_night_mode();
        SyncMenuState();
        g_cfg.save_global();
        UpdateCache();
        InvalidateRect(g_hWnd, nullptr, TRUE);   // 全窗重绘：面板/滚动条换肤
        if (g_hToc) InvalidateRect(g_hToc, nullptr, TRUE);
        if (g_bootstrap) g_bootstrap->build_homepage();   // M4-B：主页配色同步
        return;
    }

    case IDM_COMIC_RTL:
        g_cfg.comic_rtl = !g_cfg.comic_rtl;
        Check(IDM_COMIC_RTL, g_cfg.comic_rtl);
        g_cfg.save_global();
        return;

    case IDM_VIEW_PAGED:
        g_cfg.page_mode = g_cfg.page_mode ? 0 : 1;
        Check(IDM_VIEW_PAGED, g_cfg.page_mode);
        g_cfg.save_global();
        if (g_vd) { g_vd->reload(); UpdateCache(); }
        InvalidateRect(g_hView, nullptr, TRUE);
        return;

    case IDM_STATS:
        stats_show(g_hWnd);
        return;

    case IDM_PREFERENCES:
        ShowPreferences();
        return;

    case IDM_LANG_AUTO:
    case IDM_LANG_ZH:
    case IDM_LANG_EN:
        g_cfg.ui_lang = (id == IDM_LANG_ZH) ? 1 : (id == IDM_LANG_EN ? 2 : 0);
        g_cfg.save_global();
        // 即时生效：重新解析语言包 + 重建菜单（无需重启）
        if (g_cfg.ui_lang == 1) lang::set_preferred("zh-CN");
        else if (g_cfg.ui_lang == 2) lang::set_preferred("en-US");
        else lang::set_preferred("");
        lang::reload();
        RebuildMenus();
        SyncMenuState();
        if (g_bootstrap) g_bootstrap->build_homepage();   // M4-B：主页文案随语言重建
        wxMessageBox(lang::tr_or("msg.lang_switched", L"界面语言已切换。"),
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
        Check(IDM_COMIC_FIT_WIDTH, g_cfg.comic_fit_width);
        g_cfg.save_global();
        return;

    case IDM_TOGGLE_CSS:
        g_cfg.enableCSS = !g_cfg.enableCSS;
        Check(IDM_TOGGLE_CSS, g_cfg.enableCSS);
        if (g_vd) { g_vd->reload(); }
        return;

    case IDM_TOGGLE_JS:
        g_cfg.enableJS = !g_cfg.enableJS;
        Check(IDM_TOGGLE_JS, g_cfg.enableJS);
        if (g_vd) { g_vd->reload(); }
        return;

    case IDM_TOGGLE_GLOBAL_CSS:
        g_cfg.enableGlobalCSS = !g_cfg.enableGlobalCSS;
        g_cfg.enableGlobalCSS ? g_globalCSS = get_global_css() : g_globalCSS = "";
        Check(IDM_TOGGLE_GLOBAL_CSS, g_cfg.enableGlobalCSS);
        if (g_vd) { g_vd->reload(); }
        return;

    case IDM_TOGGLE_EPUB_FONTS:
        g_cfg.enableEPUBFonts = !g_cfg.enableEPUBFonts;
        Check(IDM_TOGGLE_EPUB_FONTS, g_cfg.enableEPUBFonts);
        if (g_cMain) { g_cMain->clear_font_cache(); }
        if (g_cMain && g_cMain->m_fontBin.empty()) { g_cMain->build_font_index(make_temp_dir()); }
        if (g_vd) { g_vd->reload(); }
        return;

    case IDM_TOGGLE_HOVER_PREVIEW:
        g_cfg.enableHoverPreview = !g_cfg.enableHoverPreview;
        Check(IDM_TOGGLE_HOVER_PREVIEW, g_cfg.enableHoverPreview);
        return;
    case IDM_TOGGLE_CLICK_PREVIEW:
        g_cfg.enableClickPreview = !g_cfg.enableClickPreview;
        Check(IDM_TOGGLE_CLICK_PREVIEW, g_cfg.enableClickPreview);
        return;
    case IDM_TOGGLE_CUSTOM_FONT:
        g_cfg.enableCustomFont = !g_cfg.enableCustomFont;
        EnableItem(ID_CHOOSE_FONT, g_cfg.enableCustomFont);
        Check(IDM_TOGGLE_CUSTOM_FONT, g_cfg.enableCustomFont);
        if (g_vd) { g_vd->reload(); }
        return;
    case IDM_TOGGLE_SCROLL_ANIMATION:
        g_cfg.enableScrollAnimation = !g_cfg.enableScrollAnimation;
        timeKillEvent(g_scrollTimer);
        g_scrollTimer = 0;
        Check(IDM_TOGGLE_SCROLL_ANIMATION, g_cfg.enableScrollAnimation);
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
        Check(IDM_TOGGLE_FRAME_RATE, g_cfg.displayFrameRate);
        return;
    case IDM_TOGGLE_TOC_WINDOW:
        g_cfg.displayTOC = !g_cfg.displayTOC;
        Check(IDM_TOGGLE_TOC_WINDOW, g_cfg.displayTOC);
        LayoutHost();   // 等价旧 PostMessage(g_hWnd, WM_SIZE, 0, 0)
        return;
    case IDM_TOGGLE_SCROLLBAR_WINDOW:
        g_cfg.displayScrollBar = !g_cfg.displayScrollBar;
        Check(IDM_TOGGLE_SCROLLBAR_WINDOW, g_cfg.displayScrollBar);
        LayoutHost();
        return;
    case IDM_TOGGLE_STATUS_WINDOW:
        g_cfg.displayStatusBar = !g_cfg.displayStatusBar;
        Check(IDM_TOGGLE_STATUS_WINDOW, g_cfg.displayStatusBar);
        LayoutHost();
        return;
    case IDM_TOGGLE_MENUBAR_WINDOW:
        g_cfg.displayMenuBar = !g_cfg.displayMenuBar;
        Check(IDM_TOGGLE_MENUBAR_WINDOW, g_cfg.displayMenuBar);
        ShowMenuBar(g_cfg.displayMenuBar);
        g_cfg.save_global();
        return;

    case IDM_LAYOUT_PARA_SPACE:
        // D7：段间距开关（12px）
        g_cfg.paragraph_spacing_px = g_cfg.paragraph_spacing_px > 0 ? 0 : 12;
        g_globalCSS = g_cfg.enableGlobalCSS ? get_global_css() : "";
        g_cfg.save_global();
        if (g_vd) g_vd->reload();
        return;
    case IDM_LAYOUT_INDENT:
        g_cfg.first_line_indent_em = g_cfg.first_line_indent_em > 0 ? 0 : 2.0f;
        g_globalCSS = g_cfg.enableGlobalCSS ? get_global_css() : "";
        g_cfg.save_global();
        if (g_vd) g_vd->reload();
        return;
    case IDM_LAYOUT_JUSTIFY:
        g_cfg.text_align_justify = !g_cfg.text_align_justify;
        g_globalCSS = g_cfg.enableGlobalCSS ? get_global_css() : "";
        g_cfg.save_global();
        if (g_vd) g_vd->reload();
        return;
    case IDM_LAYOUT_OVERRIDE:
        // M4：正文字号覆盖（对抗书内 CSS 的 pt 字号；改完全文重排）
        g_cfg.body_font_override = !g_cfg.body_font_override;
        Check(IDM_LAYOUT_OVERRIDE, g_cfg.body_font_override);
        g_globalCSS = g_cfg.enableGlobalCSS ? get_global_css() : "";
        g_cfg.save_global();
        if (g_vd) g_vd->reload();
        return;
    case IDM_LAYOUT_OVERRIDE_FONT:
        // M4：正文字体覆盖（对抗书内 CSS 的 !important 字体）
        g_cfg.body_font_family_override = !g_cfg.body_font_family_override;
        Check(IDM_LAYOUT_OVERRIDE_FONT, g_cfg.body_font_family_override);
        g_globalCSS = g_cfg.enableGlobalCSS ? get_global_css() : "";
        g_cfg.save_global();
        if (g_vd) g_vd->reload();
        return;

    case IDM_AUTOSCROLL_TOGGLE:
        // D6：开关（保留速度值，便于下次恢复）
        g_cfg.autoscroll_px = g_cfg.autoscroll_px > 0 ? 0 : 200;
        Check(IDM_AUTOSCROLL_TOGGLE, g_cfg.autoscroll_px > 0);
        g_cfg.save_global();
        if (g_cfg.autoscroll_px > 0 && g_scrollTimer == 0) {
            g_scrollTimer = timeSetEvent(g_cfg.scroll_update_interval_ms, 0, OnScrollTimer, 0, TIME_PERIODIC);
        }
        return;
    case IDM_AUTOSCROLL_FASTER:
        g_cfg.autoscroll_px = std::min(g_cfg.autoscroll_px + 100, 3000);
        if (g_cfg.autoscroll_px == 0) g_cfg.autoscroll_px = 100;
        Check(IDM_AUTOSCROLL_TOGGLE, g_cfg.autoscroll_px > 0);
        g_cfg.save_global();
        return;
    case IDM_AUTOSCROLL_SLOWER:
        g_cfg.autoscroll_px = std::max(g_cfg.autoscroll_px - 100, 0);
        Check(IDM_AUTOSCROLL_TOGGLE, g_cfg.autoscroll_px > 0);
        g_cfg.save_global();
        return;

    case IDM_NAV_BACK:
        if (g_vd) { g_vd->nav_back(); }   // D4：历史回退
        return;

    case IDM_BOOKMARK_ADD: {
        // D1：在当前位置（章 + 文档偏移）加书签
        if (!g_vd || !g_states.isLoaded) return;
        const ScrollPosition p = g_vd->get_scroll_position();
        const std::string label = g_book ? g_book->get_chapter_name_by_id(p.spine_id) : "";
        if (g_recorder && g_recorder->addBookmark(p.spine_id, (int)p.offset, label)) {
            SetStatus(STATUSBAR_INFO, L"书签已添加");
            RebuildMenus();   // 刷新跳转列表
            SyncMenuState();
        }
        return;
    }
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
        SyncMenuState();
        LayoutHost();
        if (g_vd) { g_vd->reload(); }
        return;
    default: break;
    }

    // D1：书签跳转（动态 ID 段）
    if (id >= IDM_BOOKMARK_JUMP_BASE && id < IDM_BOOKMARK_JUMP_BASE + 40) {
        const int idx = id - IDM_BOOKMARK_JUMP_BASE;
        if (g_vd && g_states.isLoaded && idx >= 0 && idx < (int)m_bookmarks.size()) {
            const auto& bm = m_bookmarks[(size_t)idx];
            g_offsetY.store((float)bm.offset, std::memory_order_relaxed);
            g_vd->OnTreeSelChanged("#page=" + std::to_string(bm.spine + 1));
        }
        return;
    }

    // F2.4：状态栏项显隐切换（右键菜单 IDM_STATUS_ITEM_BASE + 索引；偏好设置
    // 走 ShowPreferences 的 [statusbar] 组）。切换后立即重建状态栏并重推常驻项。
    if (id >= IDM_STATUS_ITEM_BASE && id < IDM_STATUS_ITEM_BASE + kStatusItemCount) {
        const int idx = id - IDM_STATUS_ITEM_BASE;
        if (idx >= 0 && idx < kStatusItemCount) {
            const StatusItemDef& item = kStatusItems[idx];
            const bool show = !g_cfg.status_item_visible(item.ini_key);
            g_cfg.statusbar_items[item.ini_key] = show ? 1 : 0;
            g_cfg.save_global();
            statusbar_refresh();   // 隐藏项当帧消失（摘除缓冲残留后重拼接）
            UpdateCache();         // 重推进度/时长/排版等常驻项（勾选后立即重现）
        }
        return;
    }
    return;   // 未在旧版处理的 ID（如 IDM_TOGGLE_MENUBAR_WINDOW）同样不响应
}

#ifdef __WXMSW__
// ---------- 自定义消息拦截：解析线程 → g_hWnd（本框架 HWND） ----------
WXLRESULT MainFrame::MSWWindowProc(WXUINT msg, WXWPARAM wp, WXLPARAM lp)
{
    
    switch (msg)
    {
    case WM_SIZE:
        // 旧壳用 PostMessage(WM_SIZE, 0, 0) 作为“重排信号”，不携带尺寸；
        // 若交给 wx 会被解释成客户区 0×0（布局塌陷）。这里按真实面板客户区重排。
        if (wp == SIZE_RESTORED && lp == 0)
        {
            if (m_hostReady) LayoutHost();
            return 0;
        }
        break;   // 真实尺寸变化交回 wx（会触发 wxEVT_SIZE → OnFrameSize）
    case WM_KEYDOWN:
        // 兜底：焦点在原生子窗口(ViewWindow)时，CHAR_HOOK 收不到按键
        if (wp == VK_F1) { show_about_dialog_wx(); return 0; }
        if (wp == VK_F11) { ToggleImmersive(); return 0; }                   // C4
        if (wp == VK_ESCAPE && m_immersive) { ToggleImmersive(); return 0; } // C4
        break;
    case WM_EPUB_PARSED:            // 后台解析完成 → 渲染层装配
        on_book_parsed(wp);
        return 0;
    case WM_LOAD_ERROR:             // 加载失败 → 错误页（lp 堆串由内部释放）
        on_book_load_error(wp, lp);
        return 0;
    case WM_EPUB_CACHE_UPDATED:     // 滚动/分章增量（V-1：wp=标志位，lp=delta 位模式）
        on_cache_updated(wp, lp);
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
    int code = e.GetKeyCode();   // D5：Space 会原地改写为 PgDn

    if (code == WXK_F1) { show_about_dialog_wx(); return; }
    // F2.2：Ctrl+F 查找条。焦点在 wx 窗口时 CHAR_HOOK 才收到按键；焦点在
    // 原生子窗口(ViewWindow)时由 ViewWndProc WM_KEYDOWN 自行处理（GetFocus 判界）
    if (code == 'F' && e.ControlDown() && ::GetFocus() != g_hView)
    {
        view_toggle_find_bar();
        return;
    }
    // D5：Home/End 跳顶/跳底
    if (code == WXK_HOME || code == WXK_END) {
        if (g_vd) {
            float vd_height = 0.f;
            {
                std::lock_guard<std::mutex> lk(g_vdStateMtx);
                vd_height = g_vd->m_height;
            }
            RECT rc; ::GetClientRect(g_hWnd, &rc);
            const float page = (float)(rc.bottom - rc.top);
            g_offsetY.store(code == WXK_HOME ? 0.f : std::max(0.f, vd_height - page),
                std::memory_order_relaxed);
            UpdateCache();
            InvalidateRect(g_hView, nullptr, FALSE);
        }
        return;
    }
    // D5：空格 = 向下翻一页（与 PgDn 同义）
    if (code == WXK_SPACE && !e.HasAnyModifiers()) code = WXK_PAGEDOWN;
    if (code == WXK_F11) { ToggleImmersive(); return; }                  // C4
    if (code == WXK_ESCAPE && m_immersive) { ToggleImmersive(); return; } // C4

    // 页面族（DjVu/CBZ）：整页翻页（漫画右开或 EPUB spine rtl 时方向反转）
    if (g_book && g_book->is_paged() && g_vd)
    {
        const bool rtl = g_cfg.comic_rtl || g_book->is_rtl_spine();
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