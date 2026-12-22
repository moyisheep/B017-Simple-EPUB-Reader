// FootnotePopup.cpp — 见 FootnotePopup.h。
#include "FootnotePopup.h"

#include "ChromeMetrics.h"
#include "HtmlPanelWx.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Platform/DebugLog.h"

#include <wx/app.h>
#include <wx/display.h>
#include <wx/eventfilter.h>
#include <wx/utils.h>
#include <wx/popupwin.h>
#include <wx/sizer.h>
#include <wx/window.h>

#include <algorithm>
#include <string>

namespace {

// 「跳转到注释原文」入口的伪 scheme：由浮层拦下，不交给正文导航。
const char* const kJumpScheme = "sr-footnote-jump:";

class NotePopup;

NotePopup* g_popup = nullptr;

class NotePopup final : public wxPopupTransientWindow, public wxEventFilter {
public:
    NotePopup(wxWindow* parent, const std::string& html, int width,
              std::function<void()> jump_on)
        : wxPopupTransientWindow(parent, wxBORDER_NONE), jump_on_(std::move(jump_on)) {
        // 与菜单/目录悬停同一套弹层外观：6 DIP 圆角 + 1 px border 色边框。
        // 面板缩进 1 px，让弹层自己的 1 px 圆角边框露得出来（面板铺满会把边框整条盖掉）。
        SetCornerRadiusDip(chrome_metrics::popup_corner_dip);
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            // 同菜单弹层：用 wxPaintDC 直画，auto-buffered 会不透明直拷、把四角涂死。
            wxPaintDC dc(this);
            const theme::ThemeTokens& tk = theme::current();
            const wxSize sz = GetClientSize();
            dc.SetPen(wxPen(wxColour(tk.border.r, tk.border.g, tk.border.b), 1));
            dc.SetBrush(wxBrush(wxColour(tk.window_bg.r, tk.window_bg.g, tk.window_bg.b)));
            dc.DrawRoundedRectangle(0, 0, sz.x, sz.y, FromDIP(chrome_metrics::popup_corner_dip));
        });
        panel_ = new HtmlPanel(this, wxID_ANY, wxPoint(0, 0), wxSize(width, 200));
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        sizer->Add(panel_, 1, wxEXPAND | wxALL, 1);
        SetSizer(sizer);
        panel_->set_theme_variables(theme_vars_from_current());
        panel_->set_text_selectable(true);
        panel_->on_link_click([this](const std::string& href) {
            if (href.rfind(kJumpScheme, 0) == 0) jump_ = true;
            Dismiss();
        });
        panel_->set_html(html);
        // 按内容高度收敛窗口（上限 420，超出由面板内部滚动）。
        const int height = std::clamp(static_cast<int>(panel_->core().content_height()) + 2, 60, 420);
        SetSize(wxSize(width, height));
        panel_->SetSize(wxSize(width, height));
        panel_->core().set_viewport(width, height);
        Layout();
        Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& ev) {
            if (ev.GetKeyCode() == WXK_ESCAPE) { Dismiss(); return; }
            ev.Skip();
        });
        Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent& ev) {
            if (g_popup == this) g_popup = nullptr;
            ev.Skip();
        });
    }

    ~NotePopup() override { wxEvtHandler::RemoveFilter(this); }

    void Popup(wxWindow* focus) override {
        prev_focus_ = wxWindow::FindFocus();
        wxPopupTransientWindow::Popup(focus);
        wxEvtHandler::AddFilter(this);
        // 键盘（Esc/拖选/Ctrl+C）需要焦点在本浮层；关闭时再交还原处。
        if (panel_) panel_->SetFocus();
    }

    void Dismiss() override {
        if (dismissed_) return;
        dismissed_ = true;
        wxEvtHandler::RemoveFilter(this);
        wxPopupTransientWindow::Dismiss();
        wxWindow* back = prev_focus_;
        prev_focus_ = nullptr;
        if (back && back != panel_ && wxWindow::FindFocus() == panel_) back->SetFocus();
        if (jump_ && jump_on_) {
            auto cb = jump_on_;
            jump_on_ = nullptr;
            // 链接点击回调跑在 litehtml on_mouse 调用栈里，跳转会同步重建文档；
            // 延后到事件循环，确保回到 litehtml 前旧文档还活着。
            if (wxTheApp) wxTheApp->CallAfter([cb] { cb(); });
        }
    }

    // 点浮层外部关闭（SDLK 兼容层的 wxPopupTransientWindow 不会自动消失，
    // 这里按原生弹层语义补上：外部点击只负责关闭，不再作用于正文）。
    int FilterEvent(wxEvent& ev) override {
        if (ev.m_type != wxEVT_LEFT_DOWN && ev.m_type != wxEVT_RIGHT_DOWN)
            return Event_Skip;
        if (!panel_ || !panel_->IsShown()) return Event_Skip;
        const wxPoint mouse = wxGetMousePosition();
        if (panel_->GetScreenRect().Contains(mouse)) return Event_Skip;
        Dismiss();
        return Event_Processed;
    }

    HtmlPanel* panel() const { return panel_; }

private:
    HtmlPanel*             panel_ = nullptr;
    std::function<void()>  jump_on_;
    wxWindow*              prev_focus_ = nullptr;
    bool                   jump_ = false;
    bool                   dismissed_ = false;
};

std::string escape_text(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

std::string build_document(const std::string& note_html_utf8, bool with_jump) {
    const char* title = lang::tr_or("popup.footnote", "注释");
    const char* jump = lang::tr_or("popup.footnote.jump", "跳转到注释原文");
    std::string html;
    html.reserve(note_html_utf8.size() + 900);
    html += "<html><head><meta charset=\"utf-8\"><style>";
    html += "html,body{margin:0}";
    html += "body{padding:10px 12px 12px;background:var(--sr-bg);color:var(--sr-text);";
    html += "font-size:15px;line-height:1.65}";
    html += ".fn-head{padding-bottom:6px;margin-bottom:8px;border-bottom:1px solid var(--sr-border)}";
    html += ".fn-title{font-size:13px;color:var(--sr-text2)}";
    html += ".fn-jump{float:right;font-size:12px;color:var(--sr-accent);text-decoration:none}";
    html += ".fn-body p{margin:0 0 0.55em}";
    html += ".fn-body a{color:inherit;text-decoration:none}";
    html += "</style></head><body><div class=\"fn-head\"><span class=\"fn-title\">";
    html += escape_text(title);
    html += "</span>";
    if (with_jump) {
        html += "<a class=\"fn-jump\" href=\"";
        html += kJumpScheme;
        html += "\">";
        html += escape_text(jump);
        html += "</a>";
    }
    html += "</div><div class=\"fn-body\">";
    html += note_html_utf8;
    html += "</div></body></html>";
    return html;
}

} // namespace

namespace footnoteui {

bool show(const std::string& note_html_utf8, int screen_x, int screen_y,
          std::function<void()> jump_on, void* parent_host) {
    close();
    // SDL 兼容层的 wxApp 从未登记顶层窗口（SetTopWindow 无人调用），
    // GetTopWindow() 恒为空；优先用调用方给的宿主窗口，其次退回焦点窗口。
    wxWindow* parent = static_cast<wxWindow*>(parent_host);
    if (!parent && wxTheApp) parent = wxTheApp->GetTopWindow();
    if (!parent) parent = wxWindow::FindFocus();
    if (!parent || note_html_utf8.empty()) return false;

    const std::string wrapper = build_document(note_html_utf8, static_cast<bool>(jump_on));

    int width = 440;
    int px = screen_x + 12;
    int py = screen_y + 16;
    const int displayIdx = wxDisplay::GetFromPoint(wxPoint(screen_x, screen_y));
    if (displayIdx != wxNOT_FOUND) {
        const wxRect work = wxDisplay(displayIdx).GetClientArea();
        width = std::clamp(width, 240, std::max(240, work.width - 40));
    }

    auto* popup = new NotePopup(parent, wrapper, width, std::move(jump_on));
    const wxSize size = popup->GetSize();
    if (displayIdx != wxNOT_FOUND) {
        const wxRect work = wxDisplay(displayIdx).GetClientArea();
        px = std::clamp(px, work.x + 4, work.x + work.width - size.x - 4);
        py = std::clamp(py, work.y + 4, work.y + work.height - size.y - 4);
    }
    popup->SetPosition(wxPoint(px, py));
    g_popup = popup;
    plat::debug_log("[footnote] popup shown " + std::to_string(note_html_utf8.size()) + " bytes");
    popup->Popup(nullptr);
    return true;
}

void close() {
    if (!g_popup) return;
    NotePopup* popup = g_popup;
    g_popup = nullptr;
    popup->Dismiss();
}

bool visible() { return g_popup != nullptr; }

void* popup_window() { return g_popup; }

bool popup_png(const std::string& utf8_path) {
    if (!g_popup || !g_popup->panel()) return false;
    return g_popup->panel()->core().save_png(utf8_path);
}

bool popup_text(std::string& out) {
    out.clear();
    if (!g_popup || !g_popup->panel()) return false;
    std::string all;
    if (g_popup->panel()->select_all_text()) all = g_popup->panel()->selected_text();
    g_popup->panel()->core().selection_clear();
    out = all;
    return !out.empty();
}

bool popup_select_all(std::string& out) {
    out.clear();
    if (!g_popup || !g_popup->panel()) return false;
    if (!g_popup->panel()->select_all_text()) return false;
    out = g_popup->panel()->selected_text();
    return !out.empty();
}

bool popup_drag_select(int x1, int y1, int x2, int y2, std::string& out) {
    out.clear();
    if (!g_popup || !g_popup->panel()) return false;
    auto& core = g_popup->panel()->core();
    if (!core.selection_begin(x1, y1)) return false;
    if (!core.selection_extend(x2, y2)) return false;
    core.selection_text(out);
    g_popup->panel()->Refresh(false);
    return !out.empty();
}

bool popup_metrics(int& width, int& height, int& screen_x, int& screen_y) {
    if (!g_popup || !g_popup->panel()) return false;
    const wxSize size = g_popup->panel()->GetSize();
    const wxPoint pos = g_popup->panel()->GetScreenPosition();
    width = size.x;
    height = size.y;
    screen_x = pos.x;
    screen_y = pos.y;
    return width > 0 && height > 0;
}

bool popup_has_focus() {
    return g_popup && g_popup->panel() && wxWindow::FindFocus() == g_popup->panel();
}

bool popup_jump() {
    if (!g_popup || !g_popup->panel()) return false;
    return g_popup->panel()->core().click_href(kJumpScheme);
}

} // namespace footnoteui
