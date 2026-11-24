// wxWidgets UI 壳实现（M3）。
// 职责对齐旧 MainWindow.cpp 的壳层部分（WM_CREATE / WM_SIZE / WM_COMMAND /
// WM_KEYDOWN / WM_DROPFILES / WM_DESTROY），渲染层全部经 RenderHost API 驱动。
// 核实记录：旧版 WM_COMMAND 各命令体均在 MainWindow.cpp 的 WndProc 内处理，
// RenderHost / ViewWindow 中没有对应 WM_COMMAND 分支（仅 RenderHost 收敛了
// 字号/行高/宽度/缩放/刷新等最小命令面），因此壳层按旧实现逐一复刻命令体。
#include "wx_shell.h"

#include "Constants.h"   // E1：全局 extern + Win32 基础头（原 main.h 已退役删除）
#include "ToolsWin.h"    // E2：SetStatus/UpdateCache/定时器回调等平台件
#include "AppStates.h"
#include "HomePage.h"
#include "ViewWindow.h"
#include "TocPanel.h"
#include "RenderHost.h"
#include "TabManager.h"      // S-1 阶段 2：多标签实例 + 计时验证
#include "FontPanel.h"
#include "StatsPanel.h"
#include "AppSettings.h"
#include "SimpleContainer.h"
#include "VirtualDoc.h"
#include "Tools.h"
#include "Lang.h"
#include "Theme.h"
#include "Commands.h"   // E3：命令语义层（HandleCommand 语义体迁入）

#ifdef _WIN32
#include <commctrl.h>   // ui-spec §4.4：SB_GETBORDER / SB_SETMINHEIGHT（状态栏高度）
#endif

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
#include <wx/aui/auibook.h>
#include <wx/aui/tabart.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dcclient.h>
#include <wx/statusbr.h>
#include <wx/dnd.h>

#include <algorithm>
#include <iterator>
#include <cwchar>
#include <cstdio>

// VirtualDoc 状态锁（定义于 VirtualDoc.cpp）：保护 m_blocks/m_height 的跨线程读写
extern std::mutex g_vdStateMtx;

// ---------- S-1 阶段 1：SimpleReaderTabArt ----------
// 派生 wxAuiGenericTabArt（复用其关闭按钮命中/悬停/下拉实现），仅按 ui-spec §5
// 覆盖尺寸与绘制：36pt 栏高、主题 token 配色、激活态底部 2px accent 线。
// 未保存 ● 由 UpdateTabCaptions 走标题前缀呈现（避免遮挡 base 绘制文字）。
namespace {

inline wxColour to_wx(const ColorRGBA8& c)
{
    return wxColour(c.r, c.g, c.b);
}

class SimpleReaderTabArt : public wxAuiGenericTabArt
{
public:
    wxAuiTabArt* Clone() override { return new SimpleReaderTabArt(); }

    void SetColour(const wxColour&) override
    {
        wxAuiGenericTabArt::SetColour(to_wx(theme::current().window_bg));
    }
    void SetActiveColour(const wxColour&) override
    {
        wxAuiGenericTabArt::SetActiveColour(to_wx(theme::current().selection_bg));
    }

    void DrawBackground(wxDC& dc, wxWindow*, const wxRect& rect) override
    {
        dc.SetBrush(wxBrush(to_wx(theme::current().window_bg)));
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRectangle(rect);
    }

    // ui-spec §5.2：标签栏 36pt 高（100% DPI 基准，随 DPI 缩放）
    int GetBestTabCtrlSize(wxWindow* wnd,
                           const wxAuiNotebookPageArray& pages,
                           const wxSize& requiredBmpSize) override
    {
        const int baseSize = wxAuiGenericTabArt::GetBestTabCtrlSize(wnd, pages, requiredBmpSize);
        return std::max(baseSize, wnd->FromDIP(36));
    }

    wxSize GetPageTabSize(wxReadOnlyDC& dc, wxWindow* wnd,
                          const wxAuiNotebookPage& page,
                          int* xExtent = nullptr) override
    {
        wxSize sz = wxAuiGenericTabArt::GetPageTabSize(dc, wnd, page, xExtent);
        // ui-spec §5.2：最小 120 / 最大 240 DIP，超出省略号由 base 处理
        sz.x = std::clamp(sz.x, wnd->FromDIP(120), wnd->FromDIP(240));
        sz.y = wnd->FromDIP(36);
        return sz;
    }

    int DrawPageTab(wxDC& dc, wxWindow* wnd, wxAuiNotebookPage& page,
                    const wxRect& rect) override
    {
        const int closeState = wxAuiGenericTabArt::DrawPageTab(dc, wnd, page, rect);
        if (page.active)
        {
            // 激活态底部 2px accent 实线（token 色）
            wxPen pen(to_wx(theme::current().accent), std::max(2, wnd->FromDIP(2)));
            dc.SetPen(pen);
            const int y = rect.GetBottom() - 1;
            dc.DrawLine(rect.GetLeft(), y, rect.GetRight() + 1, y);
        }
        return closeState;
    }
};

} // namespace

// B3 #33：壳侧拖放目标——取首个投递文件直入标签登记（与 Linux BookDropTarget 对等）。
class ShellDropTarget final : public wxFileDropTarget
{
public:
    explicit ShellDropTarget(MainFrame* frame) : m_frame(frame) {}
    bool OnDropFiles(wxCoord, wxCoord, const wxArrayString& files) override
    {
        if (!m_frame || files.empty()) return false;
        m_frame->OpenBookFromDrop(files[0].ToStdWstring());
        return true;
    }
private:
    MainFrame* m_frame;
};

// ---------- 夜间模式应用（与旧 MainWindow.cpp apply_night_mode 一致） ----------
static void apply_night_mode()
{
    cmds::night_bg_sync();   // E3：背景同步的可移植核心在命令层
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
    // ui-spec §4.5：统一控件高度 32 DIP（4×8）
    const wxSize szCtrl(-1, dlg.FromDIP(32));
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
        // ui-spec §4.5：行间距 14 -> 16（4×4）
        auto* grid = new wxFlexGridSizer(2, 16, 16);
        grid->AddGrowableCol(1, 1);

        spFont   = new wxSpinCtrl(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, szCtrl, wxSP_ARROW_KEYS, 8, 48, g_cfg.font_size);
        spLine   = new wxSpinCtrlDouble(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, szCtrl, wxSP_ARROW_KEYS, 1.0, 3.0, g_cfg.line_height, 0.05);
        spPara   = new wxSpinCtrl(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, szCtrl, wxSP_ARROW_KEYS, 0, 40, g_cfg.paragraph_spacing_px);
        spIndent = new wxSpinCtrlDouble(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, szCtrl, wxSP_ARROW_KEYS, 0.0, 3.0, g_cfg.first_line_indent_em, 0.1);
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
        // 复选框保持原生自然高（MSW 勾选框文字顶端对齐，强制 32 会错位），
        // 以 wxALIGN_CENTER_VERTICAL 在 32 高行内垂直居中对齐
        grid->Add(chkJustify, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(chkOverSize, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(chkOverFont, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));

        // ui-spec §4.5：页边距 wxALL 16（4×4）
        auto* pageV = new wxBoxSizer(wxVERTICAL);
        pageV->Add(grid, 1, wxEXPAND | wxALL, 16);
        page->SetSizer(pageV);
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
        auto* grid = new wxFlexGridSizer(2, 16, 16);
        grid->AddGrowableCol(1, 1);

        wxArrayString themeNames;
        themeNames.Add(label("theme.light", L"浅色"));
        themeNames.Add(label("theme.sepia", L"米色"));
        themeNames.Add(label("theme.dark", L"夜间"));
        themeNames.Add(label("theme.green", L"护眼"));
        themeNames.Add(label("theme.contrast", L"高对比"));
        cmbTheme = new wxComboBox(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, szCtrl, themeNames, wxCB_READONLY);
        cmbTheme->SetSelection(std::clamp(theme::id(), 0, (int)themeNames.size() - 1));

        chkPaged = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.paged_mode", L"分页模式（A4 版式）"));
        chkPaged->SetValue(g_cfg.page_mode != 0);
        spMargin = new wxSpinCtrl(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, szCtrl, wxSP_ARROW_KEYS, 5, 60, g_cfg.page_margin_mm);
        chkToc    = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.show_toc", L"显示目录栏"));
        chkToc->SetValue(g_cfg.displayTOC);
        chkStatus = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.show_statusbar", L"显示状态栏"));
        chkStatus->SetValue(g_cfg.displayStatusBar);
        chkScroll = new wxCheckBox(page, wxID_ANY, label("dlg.prefs.show_scrollbar", L"显示滚动条"));
        chkScroll->SetValue(g_cfg.displayScrollBar);

        grid->Add(new wxStaticText(page, wxID_ANY, label("dlg.prefs.theme", L"主题")), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(cmbTheme, 0, wxEXPAND);
        grid->Add(chkPaged, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(new wxStaticText(page, wxID_ANY, label("dlg.prefs.page_margin", L"页边距（mm）")), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(spMargin, 0, wxEXPAND);
        grid->Add(chkToc, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(chkStatus, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString));
        grid->Add(chkScroll, 0, wxALIGN_CENTER_VERTICAL);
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
            sbGrid->Add(sbChk[i], 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 4);
        }
        // ui-spec §4.5：分组框内边距 wxALL 8（4×2）
        sbBox->Add(sbGrid, 0, wxEXPAND | wxALL, 8);

        auto* pageV = new wxBoxSizer(wxVERTICAL);
        pageV->Add(grid, 0, wxEXPAND | wxBOTTOM, 10);
        pageV->Add(sbBox, 0, wxEXPAND);
        auto* pageOuter = new wxBoxSizer(wxVERTICAL);
        pageOuter->Add(pageV, 1, wxEXPAND | wxALL, 16);
        page->SetSizer(pageOuter);
        nb->AddPage(page, label("dlg.prefs.tab.display", L"显示"));
    }

    // ---- Tab 3：行为 ----
    wxSpinCtrl* spAuto = nullptr;
    wxCheckBox* chkRestoreTabs = nullptr;
    {
        auto* page = new wxPanel(nb, wxID_ANY);
        auto* grid = new wxFlexGridSizer(2, 16, 16);
        grid->AddGrowableCol(1, 1);

        spAuto = new wxSpinCtrl(page, wxID_ANY, wxEmptyString,
            wxDefaultPosition, szCtrl, wxSP_ARROW_KEYS, 0, 2000, g_cfg.autoscroll_px);
        grid->Add(new wxStaticText(page, wxID_ANY, label("dlg.prefs.autoscroll", L"自动滚屏速度（px/s，0=关）")), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(spAuto, 0, wxEXPAND);

        chkRestoreTabs = new wxCheckBox(page, wxID_ANY,
            label("dlg.prefs.restore_tabs", L"记住并恢复上次打开的标签"));
        chkRestoreTabs->SetValue(g_cfg.restore_last_tabs);
        grid->Add(chkRestoreTabs, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(new wxStaticText(page, wxID_ANY, wxEmptyString), 0, wxALIGN_CENTER_VERTICAL);

        auto* pageV = new wxBoxSizer(wxVERTICAL);
        pageV->Add(grid, 1, wxEXPAND | wxALL, 16);
        page->SetSizer(pageV);
        nb->AddPage(page, label("dlg.prefs.tab.behavior", L"行为"));
    }

    // ---- 按钮 + 整体布局 ----
    auto* ok = new wxButton(&dlg, wxID_OK, label("dlg.ok", L"确定"));
    auto* cancel = new wxButton(&dlg, wxID_CANCEL, label("dlg.cancel", L"取消"));
    auto* top = new wxBoxSizer(wxVERTICAL);
    // ui-spec §4.5：页边距 wxALL 16（4×4）
    top->Add(nb, 1, wxEXPAND | wxALL, 16);
    auto* bottom = new wxBoxSizer(wxHORIZONTAL);
    // ui-spec §4.5：底部按钮区 wxALL 16 + 按钮间距 12（4×2/4×3）
    bottom->AddStretchSpacer();
    bottom->Add(ok, 0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM, 16);
    bottom->AddSpacer(dlg.FromDIP(12));
    bottom->Add(cancel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT | wxTOP | wxBOTTOM, 16);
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

    // 行为：自动滚屏 + 标签会话恢复开关
    g_cfg.autoscroll_px = spAuto->GetValue();
    g_cfg.restore_last_tabs = chkRestoreTabs->GetValue();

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
        g_scrollTimer = 1;
        m_scrollAnimTimer.Start(g_cfg.scroll_update_interval_ms);
    }

    apply_night_mode();
    SyncMenuState();
    LayoutHost();   // 显隐变化 → 重排
    InvalidateRect(g_hWnd, nullptr, TRUE);
    if (g_hToc) InvalidateRect(g_hToc, nullptr, TRUE);
    // B4：首页伪书在主视图时按新管线重建；旧 g_cHome 路径保留兜底。
    if (g_bootstrap) {
        if (g_states.homeActive) g_bootstrap->build_homepage_in_main();
        else g_bootstrap->build_homepage();
    }
}

// ---------- E4：快捷键表（手势 → 菜单 ID；name 供 settings.toml [keys] 覆盖） ----------
// 缺省对齐 README 快捷键表；多手势 ';' 分隔；[keys] 值置空字符串 = 禁用该项。
// 非法手势串整项跳过（回落零绑定，防误配崩溃）。
struct AccelDef { const char* name; int id; const char* def; };
static const AccelDef kAccelDefs[] = {
    { "reload",            ID_EPUB_RELOAD,        "F5" },
    { "bookmark_add",      IDM_BOOKMARK_ADD,      "F2" },
    { "nav_back",          IDM_NAV_BACK,          "Alt+Left" },
    { "autoscroll_faster", IDM_AUTOSCROLL_FASTER, "Ctrl+Alt+Down" },
    { "autoscroll_slower", IDM_AUTOSCROLL_SLOWER, "Ctrl+Alt+Up" },
    { "toggle_toc",        IDM_TOGGLE_TOC_WINDOW, "Tab" },
    { "font_bigger",       ID_FONT_BIGGER,        "Ctrl+Add;Ctrl+NumpadAdd;Ctrl+=" },
    { "font_smaller",      ID_FONT_SMALLER,       "Ctrl+Subtract;Ctrl+NumpadSubtract" },
    { "font_reset",        ID_FONT_RESET,         "Ctrl+Backspace" },
    { "preferences",       IDM_PREFERENCES,       "Ctrl+," },
    { "line_height_up",    ID_LINE_HEIGHT_UP,     "Ctrl+Shift+Add" },
    { "line_height_down",  ID_LINE_HEIGHT_DOWN,   "Ctrl+Shift+Subtract" },
    { "line_height_reset", ID_LINE_HEIGHT_RESET,  "Ctrl+Shift+Backspace" },
    { "width_bigger",      ID_WIDTH_BIGGER,       "Alt+Add" },
    { "width_smaller",     ID_WIDTH_SMALLER,      "Alt+Subtract" },
    { "width_reset",       ID_WIDTH_RESET,        "Alt+Backspace" },
    { "copy",              ID_EDIT_COPY,          "Ctrl+C" },
    { "tab_next",          IDM_TAB_NEXT,          "Ctrl+Tab" },
    { "tab_prev",          IDM_TAB_PREV,          "Ctrl+Shift+Tab" },
    { "tab_close",         IDM_TAB_CLOSE,         "Ctrl+W" },
};

// 中性键码 → wx 键码（可移植层不依赖 wx，翻译只在此处）
static int wx_key_from_neutral(int k)
{
    if (k >= 0x20 && k < 0x80) return k;   // 可打印 ASCII（'A'/'='/',','W'/Space 等）
    switch (k)
    {
    case cmds::Key_Backspace:       return WXK_BACK;
    case cmds::Key_Tab:             return WXK_TAB;
    case cmds::Key_Return:          return WXK_RETURN;
    case cmds::Key_Escape:          return WXK_ESCAPE;
    case cmds::Key_Home:            return WXK_HOME;
    case cmds::Key_End:             return WXK_END;
    case cmds::Key_PageUp:          return WXK_PAGEUP;
    case cmds::Key_PageDown:        return WXK_PAGEDOWN;
    case cmds::Key_Left:            return WXK_LEFT;
    case cmds::Key_Right:           return WXK_RIGHT;
    case cmds::Key_Up:              return WXK_UP;
    case cmds::Key_Down:            return WXK_DOWN;
    case cmds::Key_Insert:          return WXK_INSERT;
    case cmds::Key_Delete:          return WXK_DELETE;
    case cmds::Key_Add:             return WXK_ADD;
    case cmds::Key_Subtract:        return WXK_SUBTRACT;
    case cmds::Key_NumpadAdd:       return WXK_NUMPAD_ADD;
    case cmds::Key_NumpadSubtract:  return WXK_NUMPAD_SUBTRACT;
    default:
        if (k >= cmds::Key_F1 && k <= cmds::Key_F12)
            return WXK_F1 + (k - cmds::Key_F1);
        break;
    }
    return 0;
}

static wxAcceleratorTable build_accelerator_table()
{
    std::vector<wxAcceleratorEntry> es;
    es.reserve(24);
    for (const auto& d : kAccelDefs)
    {
        const auto it = g_cfg.keys.find(d.name);
        const std::string gs = (it != g_cfg.keys.end()) ? it->second : d.def;
        std::vector<cmds::KeyGesture> parsed;
        cmds::parse_gestures(gs, parsed);   // 空串=禁用；非法项忽略
        for (const auto& g : parsed)
        {
            const int wxk = wx_key_from_neutral(g.key);
            if (!wxk) continue;
            int flags = wxACCEL_NORMAL;
            if (g.alt)   flags |= wxACCEL_ALT;
            if (g.ctrl)  flags |= wxACCEL_CTRL;
            if (g.shift) flags |= wxACCEL_SHIFT;
            es.push_back(wxAcceleratorEntry(flags, wxk, d.id));
        }
    }
    return wxAcceleratorTable(static_cast<int>(es.size()), es.data());
}

MainFrame::MainFrame()
    : wxFrame(nullptr, wxID_ANY, a2w(g_cfg.appName), wxDefaultPosition, wxSize(800, 600))
    , m_scrollAnimTimer(this, 1001)
    , m_frameRateTimer(this, 1002)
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

    // ---------- E3：命令层 Ui 钩子（语义在 Commands.cpp；壳只做平台件） ----------
    cmds::set_ui(cmds::Ui{
        [this](bool full) {                       // after_theme_change
            apply_night_mode();
            SyncMenuState();
            UpdateCache();
            view_invalidate_find_bar();
            if (full) {                            // 面板/滚动条换肤：全窗重绘
                InvalidateRect(g_hWnd, nullptr, TRUE);
                if (g_hToc) InvalidateRect(g_hToc, nullptr, TRUE);
            }
            // B4：首页伪书在主视图时按新管线重建；旧 g_cHome 路径保留兜底。
            if (g_bootstrap) {
                if (g_states.homeActive) g_bootstrap->build_homepage_in_main();
                else g_bootstrap->build_homepage();
            }
        },
        []() { if (g_vd) g_vd->reload(); },                                    // doc_reload
        []() { if (g_vd) g_vd->nav_back(); },                                  // doc_nav_back
        []() { UpdateCache(); InvalidateRect(g_hView, nullptr, TRUE); },       // refresh_doc_view
        [this]() { LayoutHost(); },                                            // layout_host
        [this](bool show) { ShowMenuBar(show); },                              // show_menubar
        [this](bool on) {                                                          // scroll_timer（B3 #31：wxTimer）
            if (on) {
                if (g_scrollTimer == 0) {
                    g_scrollTimer = 1;
                    m_scrollAnimTimer.Start(g_cfg.scroll_update_interval_ms);
                }
            } else {
                g_scrollTimer = 0;
                m_scrollAnimTimer.Stop();
            }
        },
        [this](bool on) {                                                          // framerate_timer（B3 #31：wxTimer）
            if (on) {
                if (g_framerateTimer == 0) {
                    g_framerateTimer = 1;
                    m_frameRateTimer.Start(1000);
                }
            } else {
                g_statusBuf.clear();
                g_framerateTimer = 0;
                m_frameRateTimer.Stop();
            }
        },
        []() { g_globalCSS = g_cfg.enableGlobalCSS ? get_global_css() : ""; }, // rebuild_global_css
        [this]() {                                                             // font_cache_refresh
            if (g_cMain) g_cMain->clear_font_cache();
            if (g_cMain && g_cMain->m_fontBin.empty()) g_cMain->build_font_index(make_temp_dir());
        },
        [this]() { SyncMenuState(); },                                         // sync_menu_state
        [this]() { RebuildMenus(); },                                          // rebuild_menus
        []() {                                                                 // homepage_rebuild
            if (!g_bootstrap) return;
            if (g_states.homeActive) g_bootstrap->build_homepage_in_main();
            else g_bootstrap->build_homepage();
        },
        [](const wchar_t* s) { SetStatus(STATUSBAR_INFO, s); },                // status
        [this]() { if (g_cMain) g_cMain->m_zoom_factor = 1.0f; },              // view_reset_zoom
        [this](bool on) { EnableItem(ID_CHOOSE_FONT, on); },                   // enable_choose_font
    });

    // B3 #19/#31：中性槽注册——core/渲染层经 Constants.h 槽位触达壳侧 wx 菜单/状态栏/定时器。
    g_menu_sync_sink = [this]() { SyncMenuState(); };
    g_status_text_sink = [this](const std::wstring& text) {
        if (m_status) m_status->SetStatusText(wxString(text.c_str(), text.size()));
    };
    g_timer_sink = [this](int kind, bool on) {
        if (kind == 0) {   // 滚动动画定时器
            if (on) {
                if (g_scrollTimer == 0) {
                    g_scrollTimer = 1;
                    m_scrollAnimTimer.Start(g_cfg.scroll_update_interval_ms);
                }
            } else {
                g_scrollTimer = 0;
                m_scrollAnimTimer.Stop();
            }
        } else {           // 帧率定时器
            if (on) {
                if (g_framerateTimer == 0) {
                    g_framerateTimer = 1;
                    m_frameRateTimer.Start(1000);
                }
            } else {
                g_framerateTimer = 0;
                m_frameRateTimer.Stop();
            }
        }
    };

    // 快捷键（E4：数据驱动 + settings.toml [keys] 自定义覆盖；缺省对齐 README 表）
    SetAcceleratorTable(build_accelerator_table());

    // ---------- 客户区：标签栏（顶部）+ 单个原生子面板 → 渲染宿主 ----------
    // 标签栏用 wxAuiNotebook 作为“纯标签栏”：page 为空 wxPanel，内容仍复用 m_panel
    // 上的单一渲染宿主（快照切换，见 S-1 阶段 1 方案）。
    SetupTabBar();

    m_panel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize,
        wxWANTS_CHARS);
    // 用 sizer 让面板铺满客户区（否则面板尺寸为 0,0，窗口显示空白）
    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);
    // 标签栏：固定高度 ~36 DIP，单标签时由 RebuildTabPages 隐藏
    sizer->Add(m_tabs, 0, wxEXPAND);
    sizer->Add(m_panel, 1, wxEXPAND);
    SetSizer(sizer);
    // 注意：此处不再立即 create_render_host，需等窗口 Realize 后在 InitializeHost 中完成

    // B3 #33：拖放打开由 wxFileDropTarget 接管（挂在宿主面板上，见 InitializeHost），
    // 旧 DragAcceptFiles / WM_DROPFILES 通道已移除。

    // 夜间模式主题 + 菜单勾选全量按 g_cfg 同步（替代 Tools.cpp CheckAllMenuItem）
    apply_night_mode();
    SyncMenuState();
    ShowMenuBar(g_cfg.displayMenuBar);

    // ---------- 事件绑定 ----------
    Bind(wxEVT_MENU, &MainFrame::OnMenu, this);
    Bind(wxEVT_SIZE, &MainFrame::OnFrameSize, this);
    Bind(wxEVT_CLOSE_WINDOW, &MainFrame::OnClose, this);
    Bind(wxEVT_CHAR_HOOK, &MainFrame::OnCharHook, this);
    // B3 #31：定时器事件按 timer id 分派到滚动动画 / 帧率处理
    Bind(wxEVT_TIMER, &MainFrame::OnScrollAnimTimer, this, m_scrollAnimTimer.GetId());
    Bind(wxEVT_TIMER, &MainFrame::OnFrameRateTimer, this, m_frameRateTimer.GetId());
    m_panel->Bind(wxEVT_CONTEXT_MENU, &MainFrame::OnContextMenu, this);
    // S-1：标签栏事件
    m_tabs->Bind(wxEVT_AUINOTEBOOK_PAGE_CHANGED, &MainFrame::OnTabPageChanged, this);
    m_tabs->Bind(wxEVT_AUINOTEBOOK_PAGE_CLOSE, &MainFrame::OnTabPageClose, this);
    m_tabs->Bind(wxEVT_AUINOTEBOOK_TAB_MIDDLE_DOWN, &MainFrame::OnTabMiddleDown, this);
    m_tabs->Bind(wxEVT_AUINOTEBOOK_TAB_RIGHT_DOWN, &MainFrame::OnTabRightDown, this);
    // 面板原生窗口创建后初始化渲染宿主（此时 m_panel->GetHWND() 有效）。
    // 注意：wxStatusBar 等子窗口创建时 wxEVT_CREATE 会冒泡到面板，必须用
    // m_hostStarted 防重入，否则 InitializeHost 递归重建状态栏（灰屏回归）。
    m_panel->Bind(wxEVT_CREATE, [this](wxWindowCreateEvent&) {
        if (!m_hostStarted) { m_hostStarted = true; InitializeHost(); }
    });
    // 兜底：事件循环跑起来后用 CallAfter 初始化
    CallAfter([this]() {
        if (!m_hostStarted) { m_hostStarted = true; InitializeHost(); }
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

    // B3 #29：原生 STATUSCLASSNAME 状态栏 → wxStatusBar（挂在宿主面板底部，
    // 显隐/占位仍由 resize_render_host 既有逻辑接管；边框/最小高由 wx 布局接管）。
    // g_hStatus 保留为 HWND 兼容守卫（RenderHost/TabManager 的 ShowWindow/GetWindowRect 判断）。
    m_status = new wxStatusBar(m_panel, wxID_ANY, wxSTB_DEFAULT_STYLE);
    m_status->SetFieldsCount(1);
    g_hStatus = m_status->GetHWND();

    // B3 #33：拖放目标挂在宿主面板（取首个文件直入标签登记；旧堆串 DupPath 释放语义
    // 由 wx 数据对象接管，无需手工 CoTaskMemFree）。
    m_panel->SetDropTarget(new ShellDropTarget(this));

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
            OpenBookInTab(dlg.GetPath().ToStdWstring());
        });

    // S-1 启动恢复：仅当 [session] restore_last_tabs 开启时，读取 [tabs] 快照集合，
    // 重建标签页并激活 last_active 最近者。开关关闭（默认）时不恢复上次标签；
    // 内存中的陈旧快照一并清空，本次会话打开的书从干净列表开始（退出时仍按现状写回快照）。
    if (g_cfg.restore_last_tabs)
    {
        RebuildTabPages();
        if (!g_cfg.tabs.empty())
        {
            // S-1 阶段 2：先为所有会话路径创建独立文档实例（Book + VirtualDoc + worker），
            // 再激活目标——已加载实例走瞬时切换，未加载实例按需解析。
            std::vector<std::wstring> paths;
            paths.reserve(g_cfg.tabs.size());
            for (const auto& s : g_cfg.tabs) paths.push_back(s.book_path);
            tabs_rebuild(paths);

            // 选 last_active_us 最大者为激活标签
            int best = 0;
            for (size_t i = 1; i < g_cfg.tabs.size(); ++i)
                if (g_cfg.tabs[i].last_active_us > g_cfg.tabs[best].last_active_us) best = (int)i;
            m_activeTab = best;
            if (m_tabs->GetPageCount() > 0) m_tabs->SetSelection(best);
            const std::wstring path = g_cfg.tabs[best].book_path;
            if (fs::exists(path)) tabs_switch(best);
        }
    }
    else
    {
        g_cfg.tabs.clear();
        m_tabUnsaved.clear();
        m_activeTab = -1;
        // B4：快照清空后显式重排一次，让无书兜底分支把首页伪书装入主视图
        // （此前的尺寸事件可能在 clear 之前已派发，无后续 resize 重入）。
        if (m_hostReady) LayoutHost();
    }

    // batch31+：命令行带书在会话恢复之后打开并激活（显式带书优先呈现）。
    // 与文件对话框同通道登记新标签；书已在会话标签中则直接激活。
    // batch27 原实现只在无恢复会话时消费书参数，历史快照存在时命令行书被吞掉。
    auto* app = static_cast<SimpleReaderApp*>(wxTheApp);
    if (app)
    {
        for (const wxString& arg : app->m_bookArgs)
        {
            const std::wstring file = arg.ToStdWstring();
            if (fs::exists(file)) OpenBookInTab(file);
        }
    }

    // 夜间/漫画初始状态（兜底再刷一遍）
    apply_night_mode();
    SyncMenuState();
}

// ==================== S-1 阶段 1：快照多标签标签栏 ====================

void MainFrame::SetupTabBar()
{
    // wxAUI_NB_MIDDLE_CLICK_CLOSE：中键关闭；CLOSE_ON_ACTIVE_TAB：激活标签显示关闭按钮
    const long style = wxAUI_NB_TOP | wxAUI_NB_SCROLL_BUTTONS |
                       wxAUI_NB_CLOSE_ON_ACTIVE_TAB | wxAUI_NB_MIDDLE_CLICK_CLOSE;
    m_tabs = new wxAuiNotebook(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, style);
    m_tabs->SetArtProvider(new SimpleReaderTabArt());
    m_tabs->SetMinSize(wxSize(-1, m_tabs->FromDIP(36)));
    m_tabUnsaved.assign(g_cfg.tabs.size(), false);
}

int MainFrame::TabIndexForPath(const std::wstring& path) const
{
    if (path.empty()) return -1;
    for (size_t i = 0; i < g_cfg.tabs.size(); ++i)
        if (g_cfg.tabs[i].book_path == path) return (int)i;
    return -1;
}

void MainFrame::RebuildTabPages()
{
    if (!m_tabs) return;
    m_suppressTabEvent = true;
    while (m_tabs->GetPageCount() > 0)
        m_tabs->DeletePage(m_tabs->GetPageCount() - 1);

    if (m_tabUnsaved.size() != g_cfg.tabs.size())
        m_tabUnsaved.assign(g_cfg.tabs.size(), false);

    for (size_t i = 0; i < g_cfg.tabs.size(); ++i)
    {
        const std::wstring& p = g_cfg.tabs[i].book_path;
        const std::wstring leaf = fs::path(p).filename().wstring();
        wxString caption(leaf.c_str(), leaf.size());
        if (caption.empty()) caption = lang::tr_or("tab.untitled", L"未命名");
        if (m_tabUnsaved[i]) caption = L"● " + caption;
        // 空 page 面板：渲染内容仍由 m_panel 上的单一宿主承载（快照切换）
        m_tabs->AddPage(new wxPanel(m_tabs), caption, false);
        m_tabs->SetPageToolTip(i, wxString(p.c_str(), p.size()));
    }
    if (m_activeTab >= 0 && m_activeTab < (int)m_tabs->GetPageCount())
        m_tabs->SetSelection(m_activeTab);

    // 单标签自动隐藏：<=1 个标签时隐藏整行标签栏
    const bool show = m_tabs->GetPageCount() > 1;
    if (m_tabs->IsShown() != show)
    {
        m_tabs->Show(show);
        Layout();
        if (m_hostReady) LayoutHost();
    }
    m_suppressTabEvent = false;
}

void MainFrame::SaveCurrentTabSnapshot()
{
    if (m_activeTab < 0 || m_activeTab >= (int)g_cfg.tabs.size()) return;
    if (!g_states.isLoaded || !g_vd || !g_book) return;

    ScrollPosition p = g_vd->get_scroll_position();
    auto& session = g_cfg.tabs[(size_t)m_activeTab];
    session.book_path = a2w(g_book->get_book_path());
    session.spine_id = p.spine_id;
    session.offset_ratio = (p.height > 0.0f) ? (p.offset / p.height) : 0.0f;

    // 复用现有 record 恢复链：把当前位置写入该书 record 并 flush，
    // 下次 open_book_path→on_book_parsed 会按 lastSpineId/lastOffset 恢复。
    if (g_recorder && g_recorder->m_book_record.id >= 0)
    {
        g_recorder->m_book_record.lastSpineId = p.spine_id;
        g_recorder->m_book_record.lastOffset = (int)p.offset;
        g_recorder->flush();
    }
    MarkTabUnsaved(m_activeTab, false);
}

void MainFrame::MarkTabUnsaved(int idx, bool unsaved)
{
    if (idx < 0 || idx >= (int)m_tabUnsaved.size()) return;
    if (m_tabUnsaved[idx] == unsaved) return;
    m_tabUnsaved[idx] = unsaved;
    UpdateTabCaptions();
}

void MainFrame::UpdateTabCaptions()
{
    if (!m_tabs) return;
    for (size_t i = 0; i < g_cfg.tabs.size() && i < (size_t)m_tabs->GetPageCount(); ++i)
    {
        const std::wstring leaf = fs::path(g_cfg.tabs[i].book_path).filename().wstring();
        wxString caption(leaf.c_str(), leaf.size());
        if (caption.empty()) caption = lang::tr_or("tab.untitled", L"未命名");
        if (i < m_tabUnsaved.size() && m_tabUnsaved[i]) caption = L"● " + caption;
        m_tabs->SetPageText((size_t)i, caption);
    }
}

void MainFrame::OpenBookFromDrop(const std::wstring& path)
{
    OpenBookInTab(path);
}

void MainFrame::OpenBookInTab(const std::wstring& path)
{
    if (path.empty()) return;

    // 已在标签集合中 → 直接激活，不重复开书
    const int existing = TabIndexForPath(path);
    if (existing >= 0)
    {
        if (existing != m_activeTab) ActivateTab(existing, false);
        return;
    }

    // 标签上限 8：超出拒绝 + 状态栏提示
    if ((int)g_cfg.tabs.size() >= kMaxTabs)
    {
        SetStatus(STATUSBAR_INFO,
            lang::tr_or("tab.limit_reached", L"标签已达上限（最多 8 个），无法再打开新书"));
        return;
    }

    // 保存当前标签位置快照
    SaveCurrentTabSnapshot();

    // S-1 阶段 2：先在实例层创建独立文档实例（Book+VD+worker），再登记 UI 会话。
    // 二者索引始终一致：g_cfg.tabs[i] ↔ g_tabs->at(i)。
    if (tabs_find_path(path) < 0)
        tabs_add_instance(path);

    TabSession session;
    session.book_path = path;
    session.last_active_us = nowUs();
    g_cfg.tabs.push_back(std::move(session));
    m_tabUnsaved.push_back(false);
    m_activeTab = (int)g_cfg.tabs.size() - 1;
    g_cfg.save_global();
    RebuildTabPages();

    // 加载或瞬时激活该实例（首次=异步解析；已加载=瞬时切换）
    tabs_switch(m_activeTab);
}

void MainFrame::ActivateTab(int idx, bool fromUser)
{
    if (idx < 0 || idx >= (int)g_cfg.tabs.size()) return;
    if (!fromUser && idx == m_activeTab && g_states.isLoaded) return;

    // S-1 阶段 2 切换协议：保存当前位置 → 瞬时激活目标实例
    // （g_book/g_vd 激活指针 reassign + 渲染宿主 adopt_docs 重绑，无 Book::load）。
    SaveCurrentTabSnapshot();
    m_activeTab = idx;
    g_cfg.tabs[(size_t)idx].last_active_us = nowUs();
    g_cfg.save_global();

    // 确保可见标签跟随激活（Ctrl+Tab / 右键等程序性切换）。
    // 抑制 PAGE_CHANGED，避免重入 ActivateTab。
    if (m_tabs && m_tabs->GetSelection() != idx)
    {
        m_suppressTabEvent = true;
        m_tabs->SetSelection(idx);
        m_suppressTabEvent = false;
    }

    const std::wstring path = g_cfg.tabs[(size_t)idx].book_path;
    if (fs::exists(path))
        tabs_switch(idx);
    else
        SetStatus(STATUSBAR_INFO,
            lang::tr_or("tab.file_missing", L"标签对应文件不存在，请重新打开"));
}

void MainFrame::CloseTabAt(int idx)
{
    if (idx < 0 || idx >= (int)g_cfg.tabs.size()) return;
    const bool closingActive = (idx == m_activeTab);
    const std::wstring activePathBefore = (m_activeTab >= 0 && m_activeTab < (int)g_cfg.tabs.size())
        ? g_cfg.tabs[(size_t)m_activeTab].book_path : std::wstring();
    if (closingActive) SaveCurrentTabSnapshot();

    // S-1 阶段 2：先释放实例层的对应文档实例（VirtualDoc worker 有界 join），
    // 保持 g_tabs[i] 与 g_cfg.tabs[i] 索引一致。
    tabs_close(idx);

    g_cfg.tabs.erase(g_cfg.tabs.begin() + idx);
    if (idx < (int)m_tabUnsaved.size()) m_tabUnsaved.erase(m_tabUnsaved.begin() + idx);
    g_cfg.save_global();

    if (g_cfg.tabs.empty())
    {
        // 最后一个关闭 → 回到无书状态（主页）：卸载当前书并通知渲染宿主
        m_activeTab = -1;
        if (g_cMain) g_cMain->clear();
        g_states.isLoaded = false;
        g_book.reset();
        g_vd = nullptr;
        RECT rc{}; ::GetClientRect(m_panel->GetHWND(), &rc);
        resize_render_host(rc);
        RebuildTabPages();
        return;
    }

    if (m_activeTab >= (int)g_cfg.tabs.size())
        m_activeTab = (int)g_cfg.tabs.size() - 1;

    // 仅当“当前激活书”的目标路径发生变化时才重新 open_book_path，
    // 避免“关闭其他标签”循环里重复触发（open_book_path 有解析中拒绝保护）。
    const std::wstring activePathAfter = (m_activeTab >= 0)
        ? g_cfg.tabs[(size_t)m_activeTab].book_path : std::wstring();
    const bool needReload = closingActive ||
        (!activePathBefore.empty() && activePathBefore != activePathAfter);

    RebuildTabPages();
    if (needReload && m_activeTab >= 0)
    {
        g_cfg.tabs[(size_t)m_activeTab].last_active_us = nowUs();
        // S-1 阶段 2：关闭活跃标签后直接瞬时激活接任实例（无重载）。
        tabs_switch(m_activeTab);
    }
}

void MainFrame::CycleTab(int delta)
{
    const int n = (int)g_cfg.tabs.size();
    if (n < 2) return;
    const int cur = (m_activeTab < 0) ? 0 : m_activeTab;
    const int next = ((cur + delta) % n + n) % n;
    ActivateTab(next, true);
}

// ---------- 标签栏事件 ----------
void MainFrame::OnTabPageChanged(wxAuiNotebookEvent& e)
{
    if (m_suppressTabEvent) return;
    const int sel = e.GetSelection();
    if (sel == m_activeTab) return;
    ActivateTab(sel, true);
}

void MainFrame::OnTabPageClose(wxAuiNotebookEvent& e)
{
    // wxAUI_NB_CLOSE_ON_ACTIVE_TAB 的关闭按钮走此事件
    e.Veto();   // 由 CloseTabAt 统一维护 g_cfg.tabs 与快照，避免双重删除
    CloseTabAt(e.GetSelection());
}

void MainFrame::OnTabMiddleDown(wxAuiNotebookEvent& e)
{
    // wxAUI_NB_MIDDLE_CLICK_CLOSE 已使中键点击自动发 PAGE_CLOSE，
    // 由 OnTabPageClose 统一走 CloseTabAt；此处只放行，避免重复关闭。
    e.Skip();
}

void MainFrame::OnTabRightDown(wxAuiNotebookEvent& e)
{
    const int idx = e.GetSelection();
    if (idx < 0 || idx >= (int)g_cfg.tabs.size()) { e.Skip(); return; }

    wxMenu menu;
    menu.Append(IDM_TAB_CLOSE, lang::tr_or("tab.close", L"关闭标签"));
    menu.Append(IDM_TAB_CLOSE_OTHERS, lang::tr_or("tab.close_others", L"关闭其他标签"));
    menu.Append(IDM_TAB_CLOSE_RIGHT, lang::tr_or("tab.close_right", L"关闭右侧标签"));
    menu.AppendSeparator();
    menu.Append(IDM_TAB_COPY_PATH, lang::tr_or("tab.copy_path", L"复制路径"));
    m_contextTab = idx;   // HandleCommand 从成员读取目标索引
    PopupMenu(&menu);
}

// ---------- 布局 ----------
void MainFrame::LayoutHost()
{
    if (!m_panel || !m_panel->GetHWND()) return;
    // 面板尺寸由 sizer 自动铺满客户区，这里不再 SetSize；只把面板客户区喂给渲染宿主
    RECT rcPanel;
    ::GetClientRect(m_panel->GetHWND(), &rcPanel);
    // B3 #29：wxStatusBar 停靠面板底部（面板无独立 sizer，手工占位；高度取自然高）。
    if (m_status)
    {
        const int h = m_status->GetBestSize().GetHeight();
        m_status->SetSize(0, rcPanel.bottom - h, rcPanel.right, h);
    }
    resize_render_host(rcPanel);
}

void MainFrame::OnFrameSize(wxSizeEvent& e)
{
    e.Skip();
    if (m_hostReady) LayoutHost();
}

// B3 #31：wxTimer 壳线程回调——转发既有 tools_win 定时器函数体（线程模型归一随 B4）。
void MainFrame::OnScrollAnimTimer(wxTimerEvent&)
{
    ::OnScrollTimer(0, 0, 0, 0, 0);
}

void MainFrame::OnFrameRateTimer(wxTimerEvent&)
{
    ::OnFrameRateTimer(0, 0, 0, 0, 0);
}

// ---------- 菜单状态同步（wx 菜单勾选/启用） ----------
// B3 #30：原生 HMENU 兜底分支已移除；菜单勾选/启用仅走 wxMenuBar。
void MainFrame::Check(int id, bool on)
{
    if (wxMenuBar* mb = GetMenuBar()) mb->Check(id, on);
}

void MainFrame::EnableItem(int id, bool on)
{
    if (wxMenuBar* mb = GetMenuBar()) mb->Enable(id, on);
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
    // B3 #30：菜单栏显隐改 wxMenuBar 可见性；不再走原生 GetMenu/SetMenu/DrawMenuBar 句柄兜底。
    if (wxMenuBar* mb = GetMenuBar()) mb->Show(show);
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
    // S-1：退出前保存当前标签位置快照到 [tabs]，供下次启动恢复
    SaveCurrentTabSnapshot();
    g_cfg.save_global();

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
        cmds::execute(cmds::Cmd::NightMode);
        return;

    case IDM_THEME_LIGHT:
        cmds::execute(cmds::Cmd::ThemeLight);
        return;
    case IDM_THEME_SEPIA:
        cmds::execute(cmds::Cmd::ThemeSepia);
        return;
    case IDM_THEME_DARK:
        cmds::execute(cmds::Cmd::ThemeDark);
        return;
    case IDM_THEME_GREEN:
        cmds::execute(cmds::Cmd::ThemeGreen);
        return;
    case IDM_THEME_CONTRAST:
        cmds::execute(cmds::Cmd::ThemeContrast);
        return;

    case IDM_COMIC_RTL:
        cmds::execute(cmds::Cmd::ComicRtl);
        Check(IDM_COMIC_RTL, g_cfg.comic_rtl);
        return;

    case IDM_VIEW_PAGED:
        cmds::execute(cmds::Cmd::ViewPaged);
        Check(IDM_VIEW_PAGED, g_cfg.page_mode != 0);
        return;

    case IDM_STATS:
        stats_show(g_hWnd);
        return;

    case IDM_PREFERENCES:
        ShowPreferences();
        return;

    case IDM_LANG_AUTO:
        cmds::execute(cmds::Cmd::LangAuto);
        wxMessageBox(lang::tr_or("msg.lang_switched", L"界面语言已切换。"),
            L"SimpleReader", wxOK | wxICON_INFORMATION);
        return;
    case IDM_LANG_ZH:
        cmds::execute(cmds::Cmd::LangZh);
        wxMessageBox(lang::tr_or("msg.lang_switched", L"界面语言已切换。"),
            L"SimpleReader", wxOK | wxICON_INFORMATION);
        return;
    case IDM_LANG_EN:
        cmds::execute(cmds::Cmd::LangEn);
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
        cmds::execute(cmds::Cmd::ComicFitWidth);
        Check(IDM_COMIC_FIT_WIDTH, g_cfg.comic_fit_width);
        return;

    case IDM_TOGGLE_CSS:
        cmds::execute(cmds::Cmd::ToggleCss);
        Check(IDM_TOGGLE_CSS, g_cfg.enableCSS);
        return;

    case IDM_TOGGLE_JS:
        cmds::execute(cmds::Cmd::ToggleJs);
        Check(IDM_TOGGLE_JS, g_cfg.enableJS);
        return;

    case IDM_TOGGLE_GLOBAL_CSS:
        cmds::execute(cmds::Cmd::ToggleGlobalCss);
        Check(IDM_TOGGLE_GLOBAL_CSS, g_cfg.enableGlobalCSS);
        return;

    case IDM_TOGGLE_EPUB_FONTS:
        cmds::execute(cmds::Cmd::ToggleEpubFonts);
        Check(IDM_TOGGLE_EPUB_FONTS, g_cfg.enableEPUBFonts);
        return;

    case IDM_TOGGLE_HOVER_PREVIEW:
        cmds::execute(cmds::Cmd::ToggleHoverPreview);
        Check(IDM_TOGGLE_HOVER_PREVIEW, g_cfg.enableHoverPreview);
        return;
    case IDM_TOGGLE_CLICK_PREVIEW:
        cmds::execute(cmds::Cmd::ToggleClickPreview);
        Check(IDM_TOGGLE_CLICK_PREVIEW, g_cfg.enableClickPreview);
        return;
    case IDM_TOGGLE_CUSTOM_FONT:
        cmds::execute(cmds::Cmd::ToggleCustomFont);
        Check(IDM_TOGGLE_CUSTOM_FONT, g_cfg.enableCustomFont);
        return;
    case IDM_TOGGLE_SCROLL_ANIMATION:
        cmds::execute(cmds::Cmd::ToggleScrollAnimation);
        Check(IDM_TOGGLE_SCROLL_ANIMATION, g_cfg.enableScrollAnimation);
        return;
    case IDM_TOGGLE_FRAME_RATE:
        cmds::execute(cmds::Cmd::ToggleFrameRate);
        Check(IDM_TOGGLE_FRAME_RATE, g_cfg.displayFrameRate);
        return;
    case IDM_TOGGLE_TOC_WINDOW:
        cmds::execute(cmds::Cmd::ToggleToc);
        Check(IDM_TOGGLE_TOC_WINDOW, g_cfg.displayTOC);
        return;
    case IDM_TOGGLE_SCROLLBAR_WINDOW:
        cmds::execute(cmds::Cmd::ToggleScrollbar);
        Check(IDM_TOGGLE_SCROLLBAR_WINDOW, g_cfg.displayScrollBar);
        return;
    case IDM_TOGGLE_STATUS_WINDOW:
        cmds::execute(cmds::Cmd::ToggleStatusBar);
        Check(IDM_TOGGLE_STATUS_WINDOW, g_cfg.displayStatusBar);
        return;
    case IDM_TOGGLE_MENUBAR_WINDOW:
        cmds::execute(cmds::Cmd::ToggleMenuBar);
        Check(IDM_TOGGLE_MENUBAR_WINDOW, g_cfg.displayMenuBar);
        return;

    case IDM_LAYOUT_PARA_SPACE:
        cmds::execute(cmds::Cmd::LayoutParaSpace);   // D7：段间距开关（12px）
        return;
    case IDM_LAYOUT_INDENT:
        cmds::execute(cmds::Cmd::LayoutIndent);
        return;
    case IDM_LAYOUT_JUSTIFY:
        cmds::execute(cmds::Cmd::LayoutJustify);
        return;
    case IDM_LAYOUT_OVERRIDE:
        cmds::execute(cmds::Cmd::LayoutOverride);    // M4：正文字号覆盖
        Check(IDM_LAYOUT_OVERRIDE, g_cfg.body_font_override);
        return;
    case IDM_LAYOUT_OVERRIDE_FONT:
        cmds::execute(cmds::Cmd::LayoutOverrideFont); // M4：正文字体覆盖
        Check(IDM_LAYOUT_OVERRIDE_FONT, g_cfg.body_font_family_override);
        return;

    case IDM_AUTOSCROLL_TOGGLE:
        cmds::execute(cmds::Cmd::AutoscrollToggle);  // D6：开关（保留速度值）
        Check(IDM_AUTOSCROLL_TOGGLE, g_cfg.autoscroll_px > 0);
        return;
    case IDM_AUTOSCROLL_FASTER:
        cmds::execute(cmds::Cmd::AutoscrollFaster);
        Check(IDM_AUTOSCROLL_TOGGLE, g_cfg.autoscroll_px > 0);
        return;
    case IDM_AUTOSCROLL_SLOWER:
        cmds::execute(cmds::Cmd::AutoscrollSlower);
        Check(IDM_AUTOSCROLL_TOGGLE, g_cfg.autoscroll_px > 0);
        return;

    case IDM_NAV_BACK:
        cmds::execute(cmds::Cmd::NavBack);   // D4：历史回退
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
        cmds::execute(cmds::Cmd::Reload);   // RenderHost 命令面
        return;
    case ID_CHOOSE_FONT:
    {
        auto original = g_cfg.font_name;
        // B3 #37：字体选择对话框由代码构建的 wxDialog 接管（FontPanel.cpp），
        // 返回选中项序号+1；取消/回滚语义与原 DialogBoxParam 一致。
        int idx = ChooseFontDialog(this);
        if (idx <= 0)
        {
            g_cfg.font_name = original;
            if (g_vd) { g_vd->reload(); }
        }
        return;
    }
    case ID_FONT_BIGGER:        cmds::execute(cmds::Cmd::FontBigger);      return;
    case ID_FONT_SMALLER:       cmds::execute(cmds::Cmd::FontSmaller);     return;
    case ID_FONT_RESET:         cmds::execute(cmds::Cmd::FontReset);       return;
    case ID_LINE_HEIGHT_UP:     cmds::execute(cmds::Cmd::LineHeightUp);    return;
    case ID_LINE_HEIGHT_DOWN:   cmds::execute(cmds::Cmd::LineHeightDown);  return;
    case ID_LINE_HEIGHT_RESET:  cmds::execute(cmds::Cmd::LineHeightReset); return;
    case ID_WIDTH_BIGGER:       cmds::execute(cmds::Cmd::WidthBigger);     return;
    case ID_WIDTH_SMALLER:      cmds::execute(cmds::Cmd::WidthSmaller);    return;
    case ID_WIDTH_RESET:        cmds::execute(cmds::Cmd::WidthReset);      return;
    case ID_ZOOM_BIGGER:        cmds::execute(cmds::Cmd::ZoomBigger);      return;
    case ID_ZOOM_SMALLER:       cmds::execute(cmds::Cmd::ZoomSmaller);     return;
    case ID_ZOOM_RESET:         cmds::execute(cmds::Cmd::ZoomReset);       return;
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
            OpenBookInTab(dlg.GetPath().ToStdWstring());   // S-1：新标签打开
        return;
    }

    // ---------- S-1 阶段 1：标签栏命令 ----------
    case IDM_TAB_NEXT:  CycleTab(+1); return;
    case IDM_TAB_PREV:  CycleTab(-1); return;
    case IDM_TAB_CLOSE:
        CloseTabAt(m_activeTab);
        return;
    case IDM_TAB_CLOSE_OTHERS:
    {
        const int keep = m_contextTab;
        if (keep < 0) return;
        // 从后往前关闭除 keep 之外的所有标签，避免索引漂移
        for (int i = (int)g_cfg.tabs.size() - 1; i >= 0; --i)
            if (i != keep) CloseTabAt(i);
        m_contextTab = -1;
        return;
    }
    case IDM_TAB_CLOSE_RIGHT:
    {
        const int from = m_contextTab;
        if (from < 0) return;
        for (int i = (int)g_cfg.tabs.size() - 1; i > from; --i)
            CloseTabAt(i);
        m_contextTab = -1;
        return;
    }
    case IDM_TAB_COPY_PATH:
    {
        const int idx = m_contextTab;
        if (idx < 0 || idx >= (int)g_cfg.tabs.size()) { m_contextTab = -1; return; }
        const std::wstring& cp = g_cfg.tabs[(size_t)idx].book_path;
        if (wxTheClipboard->Open())
        {
            wxTheClipboard->SetData(new wxTextDataObject(wxString(cp.c_str(), cp.size())));
            wxTheClipboard->Close();
        }
        m_contextTab = -1;
        return;
    }
    case IDM_TAB_TEST_OPEN:
    {
        // 自动化专用：从 <SR_SETTINGS_DIR>\sr_test_open.txt 读 UTF-8 路径开书。
        // 环境变量在进程启动时继承；请求文件可在运行中由外部测试驱动更新。
        wchar_t dir[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"SR_SETTINGS_DIR", dir, MAX_PATH) == 0) return;
        const std::wstring req = std::wstring(dir) + L"\\sr_test_open.txt";
        FILE* f = nullptr;
        if (_wfopen_s(&f, req.c_str(), L"rb") != 0 || !f) return;
        std::string utf8;
        char buf[4096];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) utf8.append(buf, n);
        std::fclose(f);
        while (!utf8.empty() && (utf8.back() == '\r' || utf8.back() == '\n')) utf8.pop_back();
        if (!utf8.empty()) OpenBookInTab(a2w(utf8));
        return;
    }
    case IDM_TAB_TEST_SWITCH:
    {
        // 自动化专用：sr_test_switch.txt 为十进制索引；切换后 TabManager 自动把
        // 耗时写入 sr_switch_timing.txt（微秒），供 <100ms 断言。
        wchar_t dir[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"SR_SETTINGS_DIR", dir, MAX_PATH) == 0) return;
        FILE* f = nullptr;
        if (_wfopen_s(&f, (std::wstring(dir) + L"\\sr_test_switch.txt").c_str(), L"r") != 0 || !f) return;
        int target = -1;
        std::fwscanf(f, L"%d", &target);
        std::fclose(f);
        if (target >= 0 && target < (int)g_cfg.tabs.size())
            ActivateTab(target, true);
        return;
    }
    case IDM_TAB_TEST_SNAPSHOT:
    {
        // 自动化专用：写每个标签的 {index,path,offset,instance ptr} 到 sr_tab_snapshot.txt。
        // 证明各标签持有独立 Book/VirtualDoc 实例、位置互不影响。
        wchar_t dir[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"SR_SETTINGS_DIR", dir, MAX_PATH) == 0) return;
        FILE* f = nullptr;
        if (_wfopen_s(&f, (std::wstring(dir) + L"\\sr_tab_snapshot.txt").c_str(), L"w") == 0 && f)
        {
            for (size_t i = 0; i < g_cfg.tabs.size() && g_tabs; ++i)
            {
                TabDoc* d = g_tabs->at((int)i);
                if (!d) continue;
                std::fwprintf(f, L"%d\t%s\t%.4f\t%p\t%p\t%d\n", (int)i,
                    d->path.c_str(), d->savedOffset.load(std::memory_order_relaxed),
                    (void*)d->book.get(), (void*)d->vd.get(), d->loaded ? 1 : 0);
            }
            std::fclose(f);
        }
        return;
    }
    case ID_FILE_EXIT:
        Close(true);
        return;
    case ID_BACKGROUND_COLOR_DEFAULT:
        cmds::execute(cmds::Cmd::BackgroundDefault);
        return;
    case ID_BACKGROUND_COLOR_BEIGE:
        cmds::execute(cmds::Cmd::BackgroundBeige);
        return;
    case ID_RESET_ALL:
        cmds::execute(cmds::Cmd::ResetAll);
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
        // 兜底：焦点在原生子窗口(ViewWindow)时，CHAR_HOOK/加速键收不到按键
        if (wp == VK_F1) { show_about_dialog_wx(); return 0; }
        if (wp == VK_F11) { ToggleImmersive(); return 0; }                   // C4
        if (wp == VK_ESCAPE && m_immersive) { ToggleImmersive(); return 0; } // C4
        // S-1：Ctrl+Tab / Ctrl+Shift+Tab 切换标签（原生焦点兜底）
        if (wp == VK_TAB && (::GetKeyState(VK_CONTROL) & 0x8000))
        {
            CycleTab((::GetKeyState(VK_SHIFT) & 0x8000) ? -1 : +1);
            return 0;
        }
        // S-1：Ctrl+W 关闭当前标签（原生焦点兜底）
        if (wp == 'W' && (::GetKeyState(VK_CONTROL) & 0x8000))
        {
            CloseTabAt(m_activeTab);
            return 0;
        }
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
        OpenBookInTab(file ? std::wstring(file) : std::wstring());
        CoTaskMemFree((void*)file);
        return 0;
    }
    case WM_COPYDATA:
    {
        // S-1：跨进程消息注入开书（自动化/IPC）：COPYDATASTRUCT.lpData = NUL 结尾宽路径。
        // 经 OpenBookInTab 统一走标签登记，避免模拟鼠标/键盘。
        auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lp);
        if (cds && cds->lpData && cds->cbData >= sizeof(wchar_t))
        {
            const wchar_t* p = reinterpret_cast<const wchar_t*>(cds->lpData);
            const size_t maxChars = cds->cbData / sizeof(wchar_t);
            size_t len = 0;
            while (len < maxChars && p[len] != L'\0') ++len;
            OpenBookInTab(std::wstring(p, len));
        }
        return 1;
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

    // S-1：位置发生变化 → 当前标签标记 ●（切换/退出保存快照后清除）
    MarkTabUnsaved(m_activeTab, true);

    UpdateCache();
    InvalidateRect(g_hView, nullptr, FALSE);
}
#endif