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
// 待应用标记：窗口开启期间只写 g_cfg，关闭时统一重排一次（避免每次点击全量重排卡顿）。
bool g_pending       = false;
bool g_theme_changed = false;

// 立即应用窗口期间的待生效改动（关闭前调用；须在事件循环内，不可在 litehtml 事件栈内）。
void flush_pending()
{
    if (!g_pending) return;
    const bool theme = g_theme_changed;
    g_pending = false;
    g_theme_changed = false;
    ui_portable::apply_settings_pending(theme);
}

void do_close()
{
    if (!g_win) return;
    flush_pending();
    wxFrame* w = g_win;
    g_win = nullptr;
    g_panel = nullptr;
    w->Destroy();
}

void refresh_panel()
{
    if (!g_panel) return;
    // 当前主题 + 新 HTML 一次重建（compose 已内联新 token，核心 vars 同步更新）。
    g_panel->set_html_with_theme(ui_portable::compose_settings_html());
}

void on_link(const std::string& href)
{
    if (!wxTheApp) return;
    // 链接点击发生在 litehtml 事件栈内：关窗/开对话框必须延后到事件循环，
    // 否则销毁正被回调的文档会悬垂。
    if (href == "sr://prefs/close") {
        wxTheApp->CallAfter([] { do_close(); });
    } else if (href == "sr://prefs/advanced") {
        wxTheApp->CallAfter([] { do_close(); ui_portable::show_preferences_dialog(); });
    }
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
    g_win->Layout();   // 先完成布局，保证首次排版拿到真实视口（避免 1×1 抖动重排）

    g_panel->on_link_click([](const std::string& href) { on_link(href); });
    g_panel->set_form_change_handler([](const std::string& id, bool checked) {
        // 语言单选：仅"选中"事件处理，且经命令走全量语言切换（重建菜单）。
        if (!checked && (id == "lang_auto" || id == "lang_zh" || id == "lang_en")) return;
        if (!wxTheApp) return;
        wxTheApp->CallAfter([id, checked] {
            // 只有主题/语言会改变设置页自身外观（配色、选中态、文案），
            // 其余开关由 litehtml 控件自行反映勾选态，无需重建整页（省一次解析+排版+光栅）。
            const bool rebuild = id.rfind("theme_", 0) == 0 || id.rfind("lang_", 0) == 0;
            bool themeChanged = false;
            if (id == "lang_auto")      cmds::execute(cmds::Cmd::LangAuto);
            else if (id == "lang_zh")   cmds::execute(cmds::Cmd::LangZh);
            else if (id == "lang_en")   cmds::execute(cmds::Cmd::LangEn);
            else                        themeChanged = ui_portable::on_settings_control_change(id, checked);

            // 主视图重排统一延后到窗口关闭时一次执行（见 flush_pending）。
            if (themeChanged) { g_pending = true; g_theme_changed = true; }
            else if (id.rfind("lang_", 0) == 0 || id == "displayStatusBar") g_pending = true;
            if (rebuild) refresh_panel();
        });
    });
    g_panel->set_text_change_handler([](const std::string& id, const std::string& text) {
        // 文本项（字号/行距）：只写回配置，不重排也不重建设置页——
        // 重排会拖慢输入，重建设置页会丢焦点/光标（litehtml 文档重建）。
        if (!wxTheApp) return;
        wxTheApp->CallAfter([id, text] {
            if (ui_portable::on_settings_text_change(id, text)) g_pending = true;
        });
    });

    g_panel->set_html_with_theme(ui_portable::compose_settings_html());
    g_win->Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent& e) {
        flush_pending();
        g_panel = nullptr;
        g_win = nullptr;
        e.Skip();
    });
    g_win->Centre();
    g_win->Show();
    // 打开即把键盘焦点交给页面（点击文本控件后 CHAR/KEY_DOWN 才能直达核心）。
    g_panel->SetFocus();
}

void close() { do_close(); }

bool is_open() { return g_win != nullptr; }

} // namespace settings_win
