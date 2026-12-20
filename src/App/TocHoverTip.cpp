// TocHoverTip.cpp —— 目录悬浮全名提示（单行横向延伸出目录栏）。
#include "TocHoverTip.h"

#include <wx/dcbuffer.h>
#include <wx/dcscreen.h>

#include <algorithm>

namespace {
// 提示窗左右各留的内边距：让文字不贴边；显示时位置要减回去，保证文字起点与行内对齐。
constexpr int kPadX = 2;
}

TocHoverTip::~TocHoverTip()
{
    if (m_frame) {
        m_frame->Destroy();
        m_frame = nullptr;
    }
}

void TocHoverTip::Ensure(wxWindow* owner)
{
    if (m_frame || !owner) return;
    m_frame = new wxFrame(owner, wxID_ANY, wxString(), wxDefaultPosition, wxDefaultSize,
                          wxFRAME_NO_TASKBAR | wxSTAY_ON_TOP | wxBORDER_NONE);
    m_frame->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_frame->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(m_frame);
        dc.SetBackground(wxBrush(m_bg));
        dc.Clear();
        dc.SetPen(wxPen(m_border, 1));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        const wxSize sz = m_frame->GetClientSize();
        dc.DrawRectangle(0, 0, sz.x - 1, sz.y - 1);
        dc.SetFont(m_font);
        dc.SetTextForeground(m_ink);
        const int textH = dc.GetCharHeight();
        dc.DrawText(m_text, kPadX, (sz.y - textH) / 2);
    });
}

bool TocHoverTip::Visible() const { return m_frame && m_frame->IsShown(); }

void TocHoverTip::Show(wxWindow* owner, const wxString& text, const wxFont& font, const wxColour& bg,
                       const wxColour& border, const wxColour& ink, const wxPoint& anchor, int rowPx)
{
    if (text.empty() || rowPx <= 0) return;
    m_text = text;
    m_font = font;
    m_bg = bg;
    m_border = border;
    m_ink = ink;
    m_h = rowPx;

    wxScreenDC dc;
    dc.SetFont(font);
    m_textW = dc.GetTextExtent(text).x;
    const int w = std::max(8, m_textW + kPadX * 2);

    Ensure(owner);

    // 右端放不下就整体左移（仍是单行），左端越界就贴边。
    const wxRect screen = wxDisplay(wxDisplay().GetFromPoint(anchor)).GetGeometry();
    int x = anchor.x - kPadX;
    int y = anchor.y;
    if (screen.width > 0 && x + w > screen.GetRight()) x = screen.GetRight() - w;
    if (x < screen.GetLeft()) x = screen.GetLeft();
    if (y + m_h > screen.GetBottom()) y = screen.GetBottom() - m_h;
    if (y < screen.GetTop()) y = screen.GetTop();

    m_frame->SetSize(wxRect(x, y, w, m_h));
    m_frame->Refresh(false);
    m_frame->Update();
    if (!m_frame->IsShown()) m_frame->ShowWithoutActivating();
}

void TocHoverTip::Hide()
{
    if (!m_frame) return;
    if (m_frame->IsShown()) m_frame->Hide();
}
