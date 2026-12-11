// UiScrollBar.cpp —— 自绘滚动条实现（见 UiScrollBar.h）。
#include "UiScrollBar.h"

#include "../Core/Theme.h"

#include <wx/dcbuffer.h>
#include <wx/dcclient.h>
#include <wx/scrolbar.h>

#include <algorithm>

namespace {

wxColour rgba(const ColorRGBA8& c)
{
    return wxColour(c.r, c.g, c.b);
}

// 按 t∈[0,1] 在 a→b 间线性混色（不透明输出；自绘条无需 alpha）。
wxColour mix(const ColorRGBA8& a, const ColorRGBA8& b, float t)
{
    const auto lerp = [t](std::uint8_t x, std::uint8_t y) -> std::uint8_t {
        return static_cast<std::uint8_t>(x + (y - x) * t + 0.5f);
    };
    return wxColour(lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b));
}

} // namespace

UiScrollBar::UiScrollBar(wxWindow* parent, wxWindowID id, const wxPoint& pos,
                         const wxSize& size, long /*style*/)
    : wxWindow(parent, id, pos, size, wxNO_BORDER | wxWANTS_CHARS)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetMinSize(wxSize(16, 16));
    Bind(wxEVT_PAINT, &UiScrollBar::on_paint, this);
    Bind(wxEVT_LEFT_DOWN, &UiScrollBar::on_left_down, this);
    Bind(wxEVT_MOTION, &UiScrollBar::on_motion, this);
    Bind(wxEVT_LEFT_UP, &UiScrollBar::on_left_up, this);
    Bind(wxEVT_LEAVE_WINDOW, &UiScrollBar::on_leave, this);
    Bind(wxEVT_MOUSEWHEEL, &UiScrollBar::on_mouse_wheel, this);
}

wxSize UiScrollBar::DoGetBestSize() const
{
    return wxSize(16, 96);
}

int UiScrollBar::max_pos() const
{
    return std::max(0, m_range - m_thumb);
}

int UiScrollBar::track_height() const
{
    return std::max(0, GetClientSize().GetHeight() - 4);
}

int UiScrollBar::thumb_height() const
{
    const int track = track_height();
    if (track <= 0 || m_range <= 0) return 0;
    const int h = static_cast<int>(
        static_cast<long long>(track) * std::max(1, m_thumb) / m_range);
    return std::clamp(h, std::min(track, 24), track);
}

int UiScrollBar::thumb_top() const
{
    const int track = track_height();
    const int th = thumb_height();
    const int maxp = max_pos();
    if (track <= th || maxp <= 0) return 2;
    return 2 + static_cast<int>(static_cast<long long>(track - th) * m_pos / maxp);
}

int UiScrollBar::pos_from_y(int y) const
{
    const int track = track_height();
    const int th = thumb_height();
    const int maxp = max_pos();
    if (track <= th || maxp <= 0) return 0;
    const int top = std::clamp(y - 2 - th / 2, 0, track - th);
    return static_cast<int>(static_cast<long long>(maxp) * top / (track - th));
}

bool UiScrollBar::thumb_hit(int y) const
{
    const int top = thumb_top();
    return y >= top && y < top + thumb_height();
}

void UiScrollBar::SetScrollbar(int position, int thumbSize, int range,
                               int pageSize, bool refresh)
{
    m_thumb = std::max(1, thumbSize);
    m_range = std::max(0, range);
    m_page = std::max(1, pageSize);
    m_pos = std::clamp(position, 0, max_pos());
    if (refresh) Refresh(false);
}

void UiScrollBar::SetThumbPosition(int viewStart)
{
    const int next = std::clamp(viewStart, 0, max_pos());
    if (next == m_pos) return;
    m_pos = next;
    Refresh(false);
}

void UiScrollBar::send_event(const wxEventType& type, int position)
{
    wxScrollEvent evt(type, GetId(), position, wxVERTICAL);
    evt.SetEventObject(this);
    GetEventHandler()->ProcessEvent(evt);
}

void UiScrollBar::on_paint(wxPaintEvent&)
{
    wxAutoBufferedPaintDC dc(this);
    paint(dc);
}

void UiScrollBar::paint(wxDC& dc)
{
    const ColorRGBA8& bg = theme::current().window_bg;
    dc.SetBackground(wxBrush(rgba(bg)));
    dc.Clear();

    const int th = thumb_height();
    if (th <= 0 || max_pos() <= 0) return;

    const wxSize sz = GetClientSize();
    const int w = sz.GetWidth();
    const int inset = std::max(3, w / 4);
    const int bar_w = std::max(4, w - inset * 2);
    const ColorRGBA8& text = theme::current().text_primary;
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(mix(bg, text, m_hot ? 0.40f : 0.24f)));
    dc.DrawRoundedRectangle(inset, thumb_top(), bar_w, th, bar_w / 2);
}

void UiScrollBar::on_left_down(wxMouseEvent& event)
{
    const int y = event.GetY();
    if (thumb_hit(y)) {
        m_dragging = true;
        m_drag_grab = y - thumb_top();
        if (!HasCapture()) CaptureMouse();
        return;
    }
    // 轨道空白：按页翻（上/下），并同步自身位置。
    const int dir = (y < thumb_top()) ? -1 : 1;
    const int next = std::clamp(m_pos + dir * m_page, 0, max_pos());
    if (next == m_pos) return;
    m_pos = next;
    Refresh(false);
    send_event(dir < 0 ? wxEVT_SCROLL_PAGEUP : wxEVT_SCROLL_PAGEDOWN, m_pos);
}

void UiScrollBar::on_motion(wxMouseEvent& event)
{
    const int y = event.GetY();
    if (m_dragging) {
        const int next = pos_from_y(y - m_drag_grab + thumb_height() / 2);
        if (next != m_pos) {
            m_pos = next;
            Refresh(false);
            send_event(wxEVT_SCROLL_THUMBTRACK, m_pos);
        }
        return;
    }
    const bool hot = thumb_hit(y);
    if (hot != m_hot) {
        m_hot = hot;
        Refresh(false);
    }
}

void UiScrollBar::on_left_up(wxMouseEvent&)
{
    if (!m_dragging) return;
    m_dragging = false;
    if (HasCapture()) ReleaseMouse();
    send_event(wxEVT_SCROLL_THUMBRELEASE, m_pos);
    send_event(wxEVT_SCROLL_CHANGED, m_pos);
}

void UiScrollBar::on_leave(wxMouseEvent&)
{
    if (!m_dragging && m_hot) {
        m_hot = false;
        Refresh(false);
    }
}

void UiScrollBar::on_mouse_wheel(wxMouseEvent& event)
{
    const int unit = event.GetWheelDelta();
    const int rot = event.GetWheelRotation();
    if (unit == 0 || rot == 0) return;
    const int lines = std::max(1, std::abs(rot / unit));
    const int dir = (rot > 0) ? -1 : 1;
    const int next = std::clamp(m_pos + dir * lines * m_line, 0, max_pos());
    if (next == m_pos) return;
    m_pos = next;
    Refresh(false);
    send_event(dir < 0 ? wxEVT_SCROLL_LINEUP : wxEVT_SCROLL_LINEDOWN, m_pos);
}
