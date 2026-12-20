// UiScrollBar.cpp —— 自绘滚动条实现（见 UiScrollBar.h）。
#include "UiScrollBar.h"

#include "../Core/Theme.h"
#include "ChromeFade.h"

#include <wx/app.h>
#include <wx/bitmap.h>
#include <wx/dcbuffer.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/scrolbar.h>

#include <algorithm>
#include <cmath>

namespace {

wxColour rgba(const ColorRGBA8& c)
{
    return wxColour(c.r, c.g, c.b);
}

// 按 t∈[0,1] 在 a→b 间线性混色（不透明输出；自绘条无需 alpha）。
// mix 的 ColorRGBA8 版本：chrome 淡出只能作用在 ColorRGBA8 上（wxColour 无读通道）。
// 逐字段赋值，不碰 (a,r,g,b) 构造顺序那个坑。
ColorRGBA8 mix_rgba(const ColorRGBA8& a, const ColorRGBA8& b, float t)
{
    ColorRGBA8 out = a;
    const auto lerp = [t](std::uint8_t x, std::uint8_t y) -> std::uint8_t {
        return static_cast<std::uint8_t>(x + (y - x) * t + 0.5f);
    };
    out.r = lerp(a.r, b.r);
    out.g = lerp(a.g, b.g);
    out.b = lerp(a.b, b.b);
    return out;
}

wxColour mix(const ColorRGBA8& a, const ColorRGBA8& b, float t)
{
    const auto lerp = [t](std::uint8_t x, std::uint8_t y) -> std::uint8_t {
        return static_cast<std::uint8_t>(x + (y - x) * t + 0.5f);
    };
    return wxColour(lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b));
}

// 章节提示：光标停在轨道上时在条左侧浮一小块「第 N 章 · x%」。
// 独立弹窗而非在条内画：细轨只有 ~10px，任何文字都放不下。
class ScrollBarHint : public wxPopupWindow
{
public:
    explicit ScrollBarHint(wxWindow* parent)
        : wxPopupWindow(parent, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetBackgroundColour(mix(theme::current().window_bg, theme::current().text_primary, 0.10f));
        Bind(wxEVT_PAINT, &ScrollBarHint::on_paint, this);
    }

    void set_text(const wxString& text)
    {
        if (text == m_text) return;
        m_text = text;
        const wxSize best = DoGetBestSize();
        SetSize(best);
        Refresh(false);
    }

    wxSize DoGetBestSize() const override
    {
        int w = 64;
        int h = 22;
        {
            wxClientDC dc(const_cast<ScrollBarHint*>(this));
            wxCoord tw = 0, th = 0;
            dc.GetTextExtent(m_text, &tw, &th);
            w = static_cast<int>(tw) + 16;
            h = static_cast<int>(th) + 10;
        }
        return wxSize(std::max(48, w), std::max(18, h));
    }

private:
    void on_paint(wxPaintEvent&)
    {
        wxAutoBufferedPaintDC dc(this);
        const ColorRGBA8& bg = theme::current().window_bg;
        const ColorRGBA8& fg = theme::current().text_primary;
        dc.SetBackground(wxBrush(mix(bg, fg, 0.10f)));
        dc.Clear();
        const wxSize sz = GetClientSize();
        dc.SetTextForeground(rgba(fg));
        wxCoord tw = 0, th = 0;
        dc.GetTextExtent(m_text, &tw, &th);
        dc.DrawText(m_text, static_cast<int>((sz.GetWidth() - tw) / 2),
                    static_cast<int>((sz.GetHeight() - th) / 2));
    }

    wxString m_text;
};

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
    dc.SetBackground(wxBrush(chrome::fade(bg)));
    dc.Clear();

    const int th = thumb_height();
    if (th <= 0 || max_pos() <= 0) return;

    const wxSize sz = GetClientSize();
    const int w = sz.GetWidth();
    const int inset = std::max(3, w / 4);
    const int bar_w = std::max(4, w - inset * 2);
    const ColorRGBA8& text = theme::current().text_primary;
    // 章节分隔刻度：只画轨道上的 1px 细线，位置 = norm × 轨道高（单一口径，
    // 条高变化时自动跟随，不需要重算 marks）。画在滑块之前，滑块压住轨道。
    const int track = track_height();
    if (!m_marks.empty() && track > 0) {
        const ColorRGBA8& fg = theme::current().text_primary;
        dc.SetPen(wxPen(chrome::fade(mix_rgba(bg, fg, 0.34f)), 1));
        for (const scrollmarks::Mark& m : m_marks) {
            const int y = 2 + std::clamp(static_cast<int>(std::lround(m.norm * track)), 0, track - 1);
            dc.DrawLine(inset, y, inset + bar_w, y);
        }
    }
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(chrome::fade(mix_rgba(bg, text, m_hot ? 0.40f : 0.24f))));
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
    update_hint(y);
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
    hide_hint();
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

void UiScrollBar::SetChapterMarks(std::vector<scrollmarks::Mark> marks)
{
    m_marks = std::move(marks);
    Refresh(false);
}

void UiScrollBar::SetChapterNameSource(std::function<std::string(int)> fn)
{
    m_chapterName = std::move(fn);
}

// 光标所在的章：mark_at 给的是「之上最近的刻度」，也就是当前阅读位置所在的章。
void UiScrollBar::update_hint(int y)
{
    if (m_dragging || m_marks.empty()) {
        hide_hint();
        return;
    }
    const int track = track_height();
    if (track <= 0) {
        hide_hint();
        return;
    }
    const std::string text = hint_text_at(y);
    if (text.empty()) {
        hide_hint();
        return;
    }
    if (!m_hint) m_hint = new ScrollBarHint(this);
    auto* hint = static_cast<ScrollBarHint*>(m_hint);
    hint->set_text(wxString::FromUTF8(text));
    const wxSize hs = hint->GetSize();
    const wxPoint origin = ClientToScreen(wxPoint(0, 0));
    hint->SetPosition(wxPoint(origin.x - hs.GetWidth() - 4,
                              origin.y + std::clamp(y - hs.GetHeight() / 2, 0,
                                                     std::max(0, track))));
    if (!hint->IsShown()) hint->Show();
}

// 浮层文本的唯一来源：标记序号按 mark_at 取「之前最近的一条刻度」，文本形如
// 「章名 (n 章) . x%」；名称源缺失时退回「第 N 章」。探针与 update_hint 共用这一处。
std::string UiScrollBar::hint_text_at(int y) const
{
    if (m_marks.empty()) return std::string();
    const int track = track_height();
    if (track <= 0) return std::string();
    const int rel = std::clamp(y - 2, 0, track);
    const int index = scrollmarks::mark_at(m_marks, rel);
    if (index < 0) return std::string();
    const scrollmarks::Mark& mark = m_marks[static_cast<std::size_t>(index)];
    std::string name;
    if (m_chapterName) name = m_chapterName(mark.spine);
    const int percent = static_cast<int>(std::lround(mark.norm * 100.0));
    std::string text = name.empty() ? ("第 " + std::to_string(mark.spine + 1) + " 章")
                                    : name;
    if (mark.count > 1) text += " (" + std::to_string(mark.count) + " 章)";
    text += " · " + std::to_string(percent) + "%";
    return text;
}

void UiScrollBar::hide_hint()
{
    if (m_hint && m_hint->IsShown()) m_hint->Hide();
}

#ifdef SR_ENABLE_TEST_HOOKS
// 探针：合成一次 hover 并让浮层保持可见，好让脚本接着抓图；浮层是独立 popup 窗口，
// 整窗截图不包括它，所以这里把浮层自己的像素另存一张 PNG。
std::string UiScrollBar::probe_hover(int y, const std::string& pngPath)
{
    m_hot = thumb_hit(y);
    update_hint(y);
    Refresh(false);
    Update();
    if (wxTheApp) wxTheApp->Yield(true);
    const std::string text = hint_text_at(y);
    if (!pngPath.empty() && m_hint) {
        const wxSize hs = m_hint->GetClientSize();
        if (hs.x > 0 && hs.y > 0) {
            wxBitmap bmp(hs.x, hs.y, 24);
            {
                wxMemoryDC mem(bmp);
                { wxClientDC dc(m_hint); mem.Blit(wxPoint(0, 0), hs, &dc, wxPoint(0, 0)); }
                mem.SelectObject(wxNullBitmap);
            }
            bmp.SaveFile(wxString::FromUTF8(pngPath.c_str()), wxBITMAP_TYPE_PNG);
        }
    }
    return text;
}
#endif
