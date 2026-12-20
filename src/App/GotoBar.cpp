// GotoBar.cpp —— Ctrl+G 快速跳转条（自绘行 + 1px 原生编辑框承接输入）。
#include "GotoBar.h"

#include "../Core/Lang.h"
#include "../Core/Theme.h"

#include <algorithm>
#include <string>

namespace {

wxColour theme_colour(const ColorRGBA8& c) { return wxColour(c.r, c.g, c.b); }

} // namespace

GotoBar::GotoBar(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxWANTS_CHARS)
    , m_caretBlink([this] {
        if (IsShown()) Refresh(false);
    })
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_sink.Bind(this);
    m_sink.on_change = [this] {
        m_caret = static_cast<int>(m_sink.InsertionPoint());
        if (OnChange) OnChange();
        m_caretBlink.Kick();
        Refresh(false);
    };
    m_sink.on_key = [this](wxKeyEvent& e) {
        switch (e.GetKeyCode()) {
        case WXK_ESCAPE:
            if (OnCancel) OnCancel();
            return true;
        case WXK_RETURN:
        case WXK_NUMPAD_ENTER:
            if (OnSubmit) OnSubmit();
            return true;
        case WXK_UP:
            MoveSelection(-1);
            return true;
        case WXK_DOWN:
            MoveSelection(+1);
            return true;
        case WXK_TAB:
            return true;   // 不把焦点交给别处：Esc 才关
        default:
            break;
        }
        m_caretBlink.Kick();
        return false;
    };
    Bind(wxEVT_PAINT, &GotoBar::OnPaint, this);
    Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
        const int row = HitRow(e.GetPosition());
        if (row >= 0) {
            SelectRow(row);
            if (OnActivate) OnActivate(row);
        } else {
            FocusInput();
        }
    });
    Bind(wxEVT_MOTION, [this](wxMouseEvent& e) {
        const int row = HitRow(e.GetPosition());
        if (row != m_hover) {
            m_hover = row;
            Refresh(false);
        }
        e.Skip();
    });
    Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) {
        if (m_hover != -1) {
            m_hover = -1;
            Refresh(false);
        }
    });
    Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
        Relayout();
        e.Skip();
    });
}

int GotoBar::Em() const
{
    const wxFont f = GetFont();
    const int px = f.GetPixelSize().y;
    const int em = px > 0 ? px : static_cast<int>(f.GetFractionalPointSize() * 96.0 / 72.0 + 0.5);
    return std::max(12, em);   // v8：正文 15px 档
}

int GotoBar::PadX() const { return std::max(10, static_cast<int>(Em() * 0.8 + 0.5)); }

int GotoBar::InputH() const { return std::max(30, Em() * 2); }

int GotoBar::RowH() const { return std::max(26, static_cast<int>(Em() * 1.87 + 0.5)); }

void GotoBar::SetRows(std::vector<Row> rows, const std::string& emptyHint)
{
    m_rows = std::move(rows);
    m_emptyHint = emptyHint;
    m_sel = m_rows.empty() ? -1 : 0;
    m_hover = -1;
    Relayout();
    Refresh(false);
}

void GotoBar::Relayout()
{
    const int hintRows = m_rows.empty() ? (m_emptyHint.empty() ? 0 : 1) : static_cast<int>(m_rows.size());
    const int h = InputH() + 1 + hintRows * RowH() + (hintRows > 0 ? static_cast<int>(Em() * 0.5) : 0);
    const wxSize parent = GetParent() ? GetParent()->GetClientSize() : GetClientSize();
    const int w = std::min(std::max(320, static_cast<int>(Em() * 26)), std::max(240, parent.x - 24));
    SetSize(static_cast<int>((parent.x - w) / 2), std::max(8, static_cast<int>(Em() * 0.8)), w, h);
    m_sink.ShowAt(wxRect(2, 2, 1, 1));
}

void GotoBar::SelectRow(int row)
{
    if (row < 0 || row >= static_cast<int>(m_rows.size())) return;
    m_sel = row;
    Refresh(false);
}

void GotoBar::MoveSelection(int delta)
{
    if (m_rows.empty()) return;
    m_sel = std::clamp(m_sel + delta, 0, static_cast<int>(m_rows.size()) - 1);
    Refresh(false);
}

std::string GotoBar::Input() const { return std::string(m_sink.Value().utf8_str()); }

void GotoBar::SetInput(const std::string& utf8)
{
    m_sink.SetValue(wxString::FromUTF8(utf8.c_str()));
    m_caret = static_cast<int>(m_sink.InsertionPoint());
    m_caretBlink.Kick();
    Refresh(false);
}

void GotoBar::FocusInput()
{
    m_sink.Focus();
    m_caretBlink.SetActive(true);
    Refresh(false);
}

bool GotoBar::InputFocused() const { return m_sink.IsFocused(); }

int GotoBar::HitRow(const wxPoint& p) const
{
    const int top = InputH() + 1;
    if (p.y < top || m_rows.empty()) return -1;
    const int row = (p.y - top) / RowH();
    return row >= 0 && row < static_cast<int>(m_rows.size()) ? row : -1;
}

void GotoBar::DrawInputRow(wxDC& dc, const wxRect& area)
{
    const theme::ThemeTokens& t = theme::current();
    dc.SetFont(GetFont());
    dc.SetTextForeground(theme_colour(t.text_primary));
    wxString shown = m_sink.Value();
    if (shown.empty()) {   // 空输入时把格式提示当占位符显示（输入框一直有焦点，不能让这一行空着）
        dc.SetTextForeground(theme_colour(t.text_secondary));
        shown = wxString::FromUTF8(std::string(lang::tr("ui.goto.hint")).c_str());
    }
    const int pad = PadX();
    const int cy = area.y + (area.height - dc.GetCharHeight()) / 2;
    dc.DrawText(shown, pad, cy);
    if (InputFocused() && m_caretBlink.Visible()) {
        const int caret = std::clamp(m_caret, 0, static_cast<int>(m_sink.Value().length()));
        const wxString head = m_sink.Value().Left(static_cast<size_t>(caret));
        const int cx = pad + dc.GetTextExtent(head).x;
        dc.SetPen(wxPen(theme_colour(t.accent), 1));
        dc.DrawLine(cx, cy, cx, cy + dc.GetCharHeight());
    }
}

void GotoBar::OnPaint(wxPaintEvent&)
{
    wxAutoBufferedPaintDC dc(this);
    const theme::ThemeTokens& t = theme::current();
    const wxSize sz = GetClientSize();
    dc.SetBackground(wxBrush(theme_colour(t.find_popup_bg)));
    dc.Clear();
    // 输入行与候选行之间一条 hairline（与目录分组行同一套分隔口径）。
    const int inputH = InputH();
    dc.SetPen(wxPen(theme_colour(t.border), 1));
    dc.DrawLine(0, inputH, sz.x, inputH);
    DrawInputRow(dc, wxRect(0, 0, sz.x, inputH));

    const int pad = PadX();
    const wxFont primary = GetFont();
    wxFont secondary = primary;
    secondary.SetPixelSize(wxSize(0, std::max(10, static_cast<int>(Em() * 0.93 + 0.5))));

    if (m_rows.empty()) {
        if (!m_emptyHint.empty()) {
            dc.SetFont(secondary);
            dc.SetTextForeground(theme_colour(t.text_secondary));
            const wxString msg = wxString::FromUTF8(m_emptyHint.c_str());
            dc.DrawText(msg, pad, inputH + 1 + (RowH() - dc.GetCharHeight()) / 2);
        }
        return;
    }

    const int rowH = RowH();
    for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
        const int y = inputH + 1 + i * rowH;
        if (y >= sz.y) break;
        const bool sel = i == m_sel;
        const bool hot = !sel && i == m_hover;
        if (sel) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(theme_colour(t.accent_soft)));
            dc.DrawRectangle(0, y, sz.x, rowH);
        } else if (hot) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(theme_colour(t.hover_bg)));
            dc.DrawRectangle(0, y, sz.x, rowH);
        }
        // 左边界恒定：主行与次行都从同一个 pad 起，次行接在主行之后。
        dc.SetFont(primary);
        dc.SetTextForeground(theme_colour(t.text_primary));
        const wxString label = wxString::FromUTF8(m_rows[static_cast<size_t>(i)].label.c_str());
        const int cy = y + (rowH - dc.GetCharHeight()) / 2;
        dc.DrawText(label, pad, cy);
        int x = pad + dc.GetTextExtent(label).x + static_cast<int>(Em() * 0.6);
        if (!m_rows[static_cast<size_t>(i)].hint.empty()) {
            dc.SetFont(secondary);
            dc.SetTextForeground(theme_colour(t.text_secondary));
            dc.DrawText(wxString::FromUTF8(m_rows[static_cast<size_t>(i)].hint.c_str()), x, cy);
        }
    }
}
