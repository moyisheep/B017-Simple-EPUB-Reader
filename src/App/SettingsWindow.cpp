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
#include <wx/timer.h>
#include <wx/filedlg.h>
#include <wx/dirdlg.h>

#include <string>
#include <algorithm>
#include <cstdlib>

#include "HtmlPanelWx.h"
#include "Commands.h"        // 语言切换命令（重建菜单 + 文案）
#include "Panels.h"          // compose_settings_html（轻量声明，不拉入 HostInternal）
#include "ThemeManager.h"    // 主题变更订阅（窗口开启期间随主题刷新）
#include "WxPortableHost.h"  // on_settings_control_change / show_preferences_dialog
#include "../Core/Lang.h"

namespace settings_win {

namespace {

wxFrame*   g_win   = nullptr;
HtmlPanel* g_panel = nullptr;
int        g_theme_sub = 0;           // theme_mgr 订阅句柄（窗口开启期间有效）
// 待应用标记：窗口开启期间只写 g_cfg，停止操作 150ms 后合并提交一次
// （关闭窗口时立即提交），避免每次点击都全量重排造成卡顿。
bool g_pending       = false;
bool g_theme_changed = false;
int  g_page          = 0;             // 左侧导航当前页（0..5）
wxTimer* g_apply_timer = nullptr;   // 由 g_win 拥有；防抖合并重排

// 立即应用窗口期间的待生效改动（须在事件循环内，不可在 litehtml 事件栈内）。
void flush_pending()
{
    if (!g_pending) return;
    const bool theme = g_theme_changed;
    g_pending = false;
    g_theme_changed = false;
    ui_portable::apply_settings_pending(theme);
}

// 防抖：连续点击/输入合并为一次提交；无定时器时立即提交。
void schedule_apply()
{
    if (!g_apply_timer) { flush_pending(); return; }
    g_apply_timer->StartOnce(150);
}

void unsubscribe_theme()
{
    if (g_theme_sub) { theme_mgr::unsubscribe(g_theme_sub); g_theme_sub = 0; }
}

void do_close()
{
    if (!g_win) return;
    unsubscribe_theme();   // 先退订，避免提交主题时回调到即将销毁的面板
    if (g_apply_timer) { g_apply_timer->Stop(); g_apply_timer = nullptr; }
    flush_pending();
    wxFrame* w = g_win;
    g_win = nullptr;
    g_panel = nullptr;
    w->Destroy();
}

void refresh_panel(bool keep_scroll = true)
{
    if (!g_panel) return;
    // 当前主题 + 新 HTML 一次重建；切页时重置滚动，其余重建保留位置。
    g_panel->set_html_with_theme(ui_portable::compose_settings_html(g_page), {}, keep_scroll);
}

void on_link(const std::string& href)
{
    if (!wxTheApp) return;
    // 链接点击发生在 litehtml 事件栈内：关窗/开对话框必须延后到事件循环，
    // 否则销毁正被回调的文档会悬垂。
    if (href == "sr://prefs/close") {
        wxTheApp->CallAfter([] { do_close(); });
    } else if (href.rfind("sr://page/", 0) == 0) {
        const int page = std::clamp(std::atoi(href.c_str() + 10), 0, 5);
        wxTheApp->CallAfter([page] { g_page = page; refresh_panel(false); });
    } else if (href.rfind("sr://cycle/", 0) == 0) {
        const std::string id = href.substr(11);
        wxTheApp->CallAfter([id] {
            const bool themeChanged = ui_portable::on_settings_cycle(id);
            g_pending = true;
            if (themeChanged) g_theme_changed = true;
            schedule_apply();
            refresh_panel();   // 枚举文案/联动置灰随值更新
        });
    } else if (href == "sr://pick/font") {
        wxTheApp->CallAfter([] { ui_portable::show_font_dialog(); });
    } else if (href == "sr://pick/customtheme") {
        wxTheApp->CallAfter([] { ui_portable::show_custom_theme_dialog(); });
    } else if (href == "sr://pick/bgimage") {
        wxTheApp->CallAfter([] {
            wxFileDialog dlg(g_win,
                wxString::FromUTF8(std::string(lang::tr_or("dlg.prefs.bg_image", "背景图片")).c_str()),
                wxEmptyString, wxEmptyString,
                wxString::FromUTF8(std::string(lang::tr_or("dlg.filter.image",
                    "图片文件 (*.png;*.jpg;*.jpeg;*.bmp;*.gif)|*.png;*.jpg;*.jpeg;*.bmp;*.gif|所有文件 (*.*)|*.*")).c_str()),
                wxFD_OPEN | wxFD_FILE_MUST_EXIST);
            if (dlg.ShowModal() != wxID_OK) return;
            ui_portable::on_settings_bg_image(std::string(dlg.GetPath().utf8_str()));
            g_pending = true;
            schedule_apply();
            refresh_panel();
        });
    } else if (href == "sr://pick/datadir") {
        wxTheApp->CallAfter([] {
            wxDirDialog dlg(g_win,
                wxString::FromUTF8(std::string(lang::tr_or("dlg.prefs.data_dir", "自定义数据位置")).c_str()),
                wxEmptyString, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
            if (dlg.ShowModal() != wxID_OK) return;
            ui_portable::on_settings_data_dir(std::string(dlg.GetPath().utf8_str()));
            refresh_panel();   // 成功与否都重绘：更新当前生效目录 / 回退提示
        });
    } else if (href == "sr://run/bgclear") {
        wxTheApp->CallAfter([] {
            ui_portable::on_settings_bg_image(std::string());
            g_pending = true;
            schedule_apply();
            refresh_panel();
        });
    } else if (href == "sr://run/keysreset") {
        wxTheApp->CallAfter([] {
            ui_portable::on_settings_reset_keys();
            refresh_panel();
        });
    } else if (href == "sr://run/keyhelp") {
        wxTheApp->CallAfter([] { ui_portable::show_shortcut_help_dialog(); });
    } else if (href == "sr://run/advanced") {
        wxTheApp->CallAfter([] { ui_portable::open_advanced_settings(); });
    } else if (href == "sr://run/opendata") {
        wxTheApp->CallAfter([] { ui_portable::open_data_dir(); });
    }
}

} // namespace

void open(int page)
{
    if (g_win) { g_page = std::clamp(page, 0, 5); refresh_panel(false); g_win->Raise(); return; }
    g_page = std::clamp(page, 0, 5);

    wxWindow* parent = wxTheApp ? wxTheApp->GetTopWindow() : nullptr;
    const std::string title = std::string(lang::tr_or("dlg.prefs.title", "设置"));
    g_win = new wxFrame(parent, wxID_ANY, wxString::FromUTF8(title.c_str()),
                        wxDefaultPosition, wxSize(860, 680), wxDEFAULT_FRAME_STYLE);
    g_panel = new HtmlPanel(g_win, wxID_ANY);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(g_panel, 1, wxEXPAND);
    g_win->SetSizer(sizer);
    g_win->Layout();   // 先完成布局，保证首次排版拿到真实视口（避免 1×1 抖动重排）

    g_apply_timer = new wxTimer(g_win, wxID_ANY);
    g_win->Bind(wxEVT_TIMER, [](wxTimerEvent&) { flush_pending(); });

    g_panel->on_link_click([](const std::string& href) { on_link(href); });
    g_panel->set_form_change_handler([](const std::string& id, bool checked) {
        // 语言单选：仅"选中"事件处理，且经命令走全量语言切换（重建菜单）。
        if (!checked && (id == "lang_auto" || id == "lang_zh" || id == "lang_en")) return;
        if (!wxTheApp) return;
        wxTheApp->CallAfter([id, checked] {
            // 主题/语言/联动开关会改变设置页自身外观或从属项置灰态，需重建；
            // 其余开关由 litehtml 控件自行反映勾选态，无需重建整页。
            const bool rebuild = id.rfind("theme_", 0) == 0 || id.rfind("lang_", 0) == 0 ||
                id == "enableTabs" || id == "displayStatusBar" || id == "enableHoverPreview";
            bool themeChanged = false;
            if (id == "lang_auto")      cmds::execute(cmds::Cmd::LangAuto);
            else if (id == "lang_zh")   cmds::execute(cmds::Cmd::LangZh);
            else if (id == "lang_en")   cmds::execute(cmds::Cmd::LangEn);
            else                        themeChanged = ui_portable::on_settings_control_change(id, checked);

            // 主视图重排按防抖合并（停止操作 150ms 后一次），关闭窗口立即提交。
            if (themeChanged) { g_pending = true; g_theme_changed = true; }
            else if (id.rfind("lang_", 0) == 0 || id == "displayStatusBar" ||
                     id == "text_align_justify" || id == "enableEPUBFonts" ||
                     id == "bodyFontOverride" || id == "bodyFontFamilyOverride" ||
                     id == "enableCSS" || id == "enableGlobalCSS" || id == "enableJS")
                g_pending = true;
            if (g_pending) schedule_apply();
            if (rebuild) refresh_panel();
        });
    });
    g_panel->set_text_change_handler([](const std::string& id, const std::string& text) {
        // 文本项（字号/行距）：只写回配置，不重排也不重建设置页——
        // 重排会拖慢输入，重建设置页会丢焦点/光标（litehtml 文档重建）。
        if (!wxTheApp) return;
        wxTheApp->CallAfter([id, text] {
            if (ui_portable::on_settings_text_change(id, text)) {
                g_pending = true;
                schedule_apply();   // 停止输入 150ms 后才重排一次
            }
        });
    });

    g_panel->set_html_with_theme(ui_portable::compose_settings_html(g_page));
    // 主题在窗口外切换（快捷键 / 旧对话框）时也要换肤：订阅统一变更中心。
    g_theme_sub = theme_mgr::subscribe([] { refresh_panel(); });
    g_win->Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent& e) {
        unsubscribe_theme();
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
