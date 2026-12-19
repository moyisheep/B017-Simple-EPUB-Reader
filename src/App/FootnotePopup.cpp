// FootnotePopup.cpp — 见 FootnotePopup.h。
#include "FootnotePopup.h"

#include "HtmlPanelWx.h"
#include "../Platform/DebugLog.h"

#include <wx/app.h>
#include <wx/display.h>
#include <wx/popupwin.h>
#include <wx/sizer.h>
#include <wx/window.h>

#include <algorithm>
#include <string>

namespace {

class NotePopup;

NotePopup* g_popup = nullptr;

class NotePopup : public wxPopupTransientWindow {
public:
    NotePopup(wxWindow* parent, const std::string& html, int width)
        : wxPopupTransientWindow(parent, wxBORDER_SIMPLE) {
        panel_ = new HtmlPanel(this, wxID_ANY, wxPoint(0, 0), wxSize(width, 200));
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        sizer->Add(panel_, 1, wxEXPAND);
        SetSizer(sizer);
        panel_->set_theme_variables(theme_vars_from_current());
        panel_->on_link_click([this](const std::string&) { Dismiss(); });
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

private:
    HtmlPanel* panel_ = nullptr;
};

} // namespace

namespace footnoteui {

bool show(const std::string& note_html_utf8, int screen_x, int screen_y) {
    close();
    wxWindow* parent = (wxTheApp ? wxTheApp->GetTopWindow() : nullptr);
    if (!parent || note_html_utf8.empty()) return false;

    const std::string wrapper =
        "<html><head><meta charset=\"utf-8\"></head><body style=\"margin:0;padding:12px;"
        "background:var(--sr-bg);color:var(--sr-text);font-size:15px;line-height:1.6\">" +
        note_html_utf8 + "</body></html>";

    int width = 440;
    int px = screen_x + 12;
    int py = screen_y + 16;
    const int displayIdx = wxDisplay::GetFromPoint(wxPoint(screen_x, screen_y));
    if (displayIdx != wxNOT_FOUND) {
        const wxRect work = wxDisplay(displayIdx).GetClientArea();
        width = std::clamp(width, 240, std::max(240, work.width - 40));
    }

    auto* popup = new NotePopup(parent, wrapper, width);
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

} // namespace footnoteui
