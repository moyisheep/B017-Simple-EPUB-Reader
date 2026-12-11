// SettingsWindow.cpp — 见 SettingsWindow.h。
//
// 独立设置窗口：wxFrame + HtmlPanel（litehtml+Skia 渲染 HTML、自绘滚轮/滚动条）。
// 表单控件点击经 HtmlPanel 表单回调 → wxTheApp::CallAfter 延后处理（避免在
// litehtml 事件栈里重建文档）→ 写回 g_cfg（语言走命令以重建菜单）→ 刷新本窗口。
#include "SettingsWindow.h"

#include <wx/app.h>
#include <wx/frame.h>
#include <wx/event.h>
#include <wx/sizer.h>

#include <string>

#include "HtmlPanelWx.h"
#include "Commands.h"        // 语言切换命令（重建菜单 + 文案）
#include "Panels.h"          // compose_settings_html（轻量声明，不拉入 HostInternal）
#include "WxPortableHost.h"  // on_settings_control_change / show_preferences_dialog
#include "../Core/Lang.h"

namespace settings_win {

namespace {

wxFrame*   g_win   = nullptr;
HtmlPanel* g_panel = nullptr;

void do_close()
{
    if (!g_win) return;
    wxFrame* w = g_win;
    g_win = nullptr;
    g_panel = nullptr;
    w->Destroy();
}

void refresh_panel()
{
    if (!g_panel) return;
    g_panel->set_html(ui_portable::compose_settings_html());
    g_panel->refresh_theme();
}

void on_link(const std::string& href)
{
    if (href == "sr://prefs/close")    { do_close(); return; }
    if (href == "sr://prefs/advanced") { do_close(); ui_portable::show_preferences_dialog(); return; }
}

} // namespace

void open()
{
    if (g_win) { g_win->Raise(); return; }

    wxWindow* parent = wxTheApp ? wxTheApp->GetTopWindow() : nullptr;
    const std::string title = std::string(lang::tr_or("dlg.prefs.title", "设置"));
    g_win = new wxFrame(parent, wxID_ANY, wxString::FromUTF8(title.c_str()),
                        wxDefaultPosition, wxSize(600, 720), wxDEFAULT_FRAME_STYLE);
    g_panel = new HtmlPanel(g_win, wxID_ANY);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(g_panel, 1, wxEXPAND);
    g_win->SetSizer(sizer);

    g_panel->on_link_click([](const std::string& href) { on_link(href); });
    g_panel->set_form_change_handler([](const std::string& id, bool checked) {
        // 语言单选：仅"选中"事件处理，且经命令走全量语言切换（重建菜单）。
        if (!checked && (id == "lang_auto" || id == "lang_zh" || id == "lang_en")) return;
        if (!wxTheApp) return;
        wxTheApp->CallAfter([id, checked] {
            if (id == "lang_auto")      cmds::execute(cmds::Cmd::LangAuto);
            else if (id == "lang_zh")   cmds::execute(cmds::Cmd::LangZh);
            else if (id == "lang_en")   cmds::execute(cmds::Cmd::LangEn);
            else                        ui_portable::on_settings_control_change(id, checked);
            refresh_panel();
        });
    });
    g_panel->set_text_change_handler([](const std::string& id, const std::string& text) {
        // 文本项（字号/行距）：只写回配置 + 重排主窗口，不重建设置页——
        // 否则每次键入都会丢失焦点/光标（litehtml 文档重建）。
        if (!wxTheApp) return;
        wxTheApp->CallAfter([id, text] { ui_portable::on_settings_text_change(id, text); });
    });

    g_panel->set_html(ui_portable::compose_settings_html());
    g_panel->refresh_theme();
    g_win->Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent& e) {
        g_panel = nullptr;
        g_win = nullptr;
        e.Skip();
    });
    g_win->Centre();
    g_win->Show();
}

void close() { do_close(); }

bool is_open() { return g_win != nullptr; }

} // namespace settings_win
