// UiScrollBar.cpp —— 自绘滚动条实现（见 UiScrollBar.h）。
#include "UiScrollBar.h"

#include "../Core/Theme.h"
#include "ScrollBarPaint.h"

#include <wx/app.h>
#include <wx/bitmap.h>
#include <wx/dcbuffer.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/scrolbar.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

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

// 矩形打点用（探针一行里给 x,y,w,h，省得脚本再拼）。
std::string rect_text(const scrollbar::Rect& r)
{
    return std::to_string(r.x) + "," + std::to_string(r.y) + "," + std::to_string(r.w) + "," +
           std::to_string(r.h);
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

    // 标题完整显示：宽度以 maxW 为上限**折行**（最多两行），不再按剩余宽度把标题砍成
    // 「第 11 章 …」。两行仍放不下（极长标题）才尾部省略，且尽量保留 60% 字符。
    void set_text(const wxString& text, int maxW)
    {
        if (text == m_text && maxW == m_maxW) return;
        m_text = text;
        m_maxW = maxW;
        rewrap();
        SetSize(DoGetBestSize());
        Refresh(false);
    }

    const wxString& text() const { return m_text; }
    // 折行后的实际显示文本（空格拼接，供探针与"完整标题相等"判据比对）。
    wxString shown_text() const
    {
        wxString s;
        for (const wxString& l : m_lines) s += l;   // 原样拼接：空格本身就在行内，不额外插入
        return s;
    }
    std::size_t kept_chars() const { return m_keptChars; }
    std::size_t line_count() const { return m_lines.size(); }

    wxSize DoGetBestSize() const override
    {
        wxClientDC dc(const_cast<ScrollBarHint*>(this));
        const int lineH = line_height(dc);
        int tw = 0;
        for (const wxString& l : m_lines) {
            wxCoord x = 0, y = 0;
            dc.GetTextExtent(l, &x, &y);
            if (static_cast<int>(x) > tw) tw = static_cast<int>(x);
        }
        const int h = static_cast<int>(m_lines.size()) * lineH + 10;
        return wxSize(std::max(48, tw + 16), std::max(18, h));
    }

private:
    static int line_height(const wxDC& dc)
    {
        wxCoord w = 0, h = 0;
        dc.GetTextExtent(wxString::FromUTF8("Agy\u4E2D"), &w, &h);
        return static_cast<int>(h) + 4;   // 行高 = 文字高 + 4 DIP（Captain 口径）
    }

    // 贪心按字符折行；返回消耗掉的字符数与行表。
    std::size_t greedy_wrap(const wxString& s, std::size_t from, int maxLineW, int maxLines,
                            std::vector<wxString>& out) const
    {
        wxClientDC dc(const_cast<ScrollBarHint*>(this));
        const auto width = [&](const wxString& x) {
            wxCoord w = 0, h = 0;
            dc.GetTextExtent(x, &w, &h);
            return static_cast<int>(w);
        };
        std::size_t i = from;
        int lines = 0;
        while (i < s.length() && lines < maxLines) {
            wxString line;
            while (i < s.length()) {
                const wxString next = line + s[i];
                if (maxLineW > 0 && !line.IsEmpty() && static_cast<int>(width(next)) > maxLineW) break;
                line = next;
                ++i;
            }
            out.push_back(line);
            ++lines;
        }
        return i - from;
    }

    void rewrap()
    {
        m_lines.clear();
        m_keptChars = 0;   // 只有走省略分支才置数
        if (m_text.IsEmpty()) return;
        const int maxLineW = m_maxW > 0 ? m_maxW - 16 : 0;
        std::size_t used = greedy_wrap(m_text, 0, maxLineW, 2, m_lines);
        if (used >= m_text.length()) return;   // 两行内放得下，标题完整
        // 两行放不下：尾部省略，保留 ≥60% 字符（放不下时保留物理上最多的那一段）。
        const wxString ell = wxString::FromUTF8("\xE2\x80\xA6");
        const std::size_t total = m_text.length();
        const std::size_t want = static_cast<std::size_t>(std::ceil(total * 0.6));
        std::size_t keep = std::min(total, std::max<std::size_t>(used, want));
        for (;;) {
            std::vector<wxString> probe;
            const std::size_t got = greedy_wrap(m_text.Left(keep) + ell, 0, maxLineW, 2, probe);
            if (got >= keep + ell.length() || keep <= 1) {
                m_lines = probe;
                m_keptChars = keep;
                return;
            }
            --keep;
        }
    }

    void on_paint(wxPaintEvent&)
    {
        wxAutoBufferedPaintDC dc(this);
        const ColorRGBA8& bg = theme::current().window_bg;
        const ColorRGBA8& fg = theme::current().text_primary;
        dc.SetBackground(wxBrush(mix(bg, fg, 0.10f)));
        dc.Clear();
        const wxSize sz = GetClientSize();
        dc.SetTextForeground(rgba(fg));
        const int lineH = line_height(dc);
        int y = 5;
        for (const wxString& l : m_lines) {
            wxCoord tw = 0, th = 0;
            dc.GetTextExtent(l, &tw, &th);
            dc.DrawText(l, static_cast<int>((sz.GetWidth() - tw) / 2),
                        static_cast<int>(y + (lineH - 4 - th) / 2));
            y += lineH;
        }
    }

    wxString m_text;
    std::vector<wxString> m_lines;
    std::size_t m_keptChars = 0;   // 省略时保留了原串的前多少个字符（探针用）
    int m_maxW = 0;                // 浮层允许的最大宽度（0 = 不折行不截断）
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

scrollbar::Range UiScrollBar::range() const
{
    return scrollbar::Range{m_pos, m_thumb, m_range};
}

scrollbar::Rect UiScrollBar::area() const
{
    const wxSize sz = GetClientSize();
    return scrollbar::Rect{0, 0, sz.GetWidth(), sz.GetHeight()};
}

// 净空由宿主给（正文墨迹右缘 → 轨道左缘）；未接线时按 24（本窗是正文右侧的独立
// 窄列，16 DIP 的列宽 + 画布右留白本来就够，不会触到降级档）。
int UiScrollBar::gutter_right() const
{
    if (!m_gutterRight) return 24;
    return std::max(0, m_gutterRight());
}

scrollbar::Metrics UiScrollBar::metrics() const
{
    return scrollbar::metrics_for(gutter_right());
}

scrollbar::Geometry UiScrollBar::geometry() const
{
    return scrollbar::layout(area(), range(), metrics());
}

int UiScrollBar::text_right() const
{
    const scrollbar::Metrics m = metrics();
    return area().right() - m.rightInset - m.trackW - gutter_right();
}

// 视口段长 = 轨道长 × 视口/内容（共用布局：轨 4 / 圆角 2 / 上下留 4 / 滑块最小 28）。
int UiScrollBar::track_height() const
{
    const scrollbar::Geometry g = geometry();
    return g.visible ? g.track.h : 0;
}

int UiScrollBar::thumb_height() const
{
    const scrollbar::Geometry g = geometry();
    return g.visible ? g.thumb.h : 0;
}

int UiScrollBar::thumb_top() const
{
    const scrollbar::Geometry g = geometry();
    return g.visible ? g.thumb.y : 0;
}

// hover 判定（滑块 ± 一定余量）：视口段按真实比例可能只有几 DIP，热区仍按 12 DIP
// 给，否则厚书上一屏的段抓不到。
bool UiScrollBar::thumb_hit(int y) const
{
    const int top = thumb_top();
    const int th = thumb_height();
    if (th <= 0) return false;
    const int pad = std::max(0, (12 - th) / 2);
    return y >= top - pad && y < top + th + pad;
}

// 命中热区（spec §16）：左扩 min(8, 净空−2)、右吃满 rightInset；与正文墨迹相交面积
// 恒为 0。热区外的点击交给画布（行尾最后一个字仍然是正文的）。
bool UiScrollBar::hot_zone_hit(int x, int y) const
{
    return scrollbar::hit_test(geometry(), area(), metrics(), text_right(), x, y);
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

// 绘制全部走 ScrollBarPaint（与统计页同一段代码、同一套 token）：
// ① 一条连续轨（0.10）；② 章刻度（0.30，压在轨道上不切断它）；③ 滑块（0.36 / hover
// 0.52 / 拖动 0.68）。取色不许用 accent——彩色主题下会变成一条彩色条。
// 不可滚动（内容 ≤ 视口）时 layout 给 visible=false ⇒ 这里什么都不画，正文零位移。
void UiScrollBar::paint(wxDC& dc)
{
    const theme::ThemeTokens& tk = theme::current();
    dc.SetBackground(wxBrush(rgba(tk.window_bg)));
    dc.Clear();

    const scrollbar::Geometry g = geometry();
    if (!g.visible) return;
    uikit::Canvas cv(dc);
    scrollbar::draw(cv, g, scrollbar::State{m_hot, m_dragging}, scrollbar::palette(tk), m_marks,
                   true);
}

void UiScrollBar::on_left_down(wxMouseEvent& event)
{
    const int y = event.GetY();
    // 热区之外不接管（文字保护带以内属于画布）：本窗落在正文右侧的独立窄列里，
    // 正常情况下整窗都在热区内，只有净空被压到极窄时才会有这一小块。
    if (!hot_zone_hit(event.GetX(), y)) return;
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
        // 抓住滑块顶的偏移拖：y 换成「指针 − 抓取偏移」再交给共用换算式。
        const int next = scrollbar::pos_from_y(geometry(), range(), y, m_drag_grab);
        if (next != m_pos) {
            m_pos = next;
            Refresh(false);
            send_event(wxEVT_SCROLL_THUMBTRACK, m_pos);
        }
        return;
    }
    const bool hot = hot_zone_hit(event.GetX(), y) && thumb_hit(y);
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

void UiScrollBar::SetHintMaxWidth(std::function<int()> fn)
{
    m_hintMaxW = std::move(fn);
}

void UiScrollBar::SetGutterRight(std::function<int()> fn)
{
    m_gutterRight = std::move(fn);
    Refresh(false);
}

// 光标所在的章：mark_at 给的是「之上最近的刻度」，也就是当前阅读位置所在的章。
void UiScrollBar::update_hint(int y)
{
    if (m_dragging || m_marks.empty()) {
        hide_hint();
        return;
    }
    const scrollbar::Geometry g = geometry();
    if (!g.visible || g.track.h <= 0) {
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
    // 浮层的 parent 是**顶层窗**（wxPopupWindow 的壳层把 parent 提到 wxGetTopLevelParent），
    // 所以 SetPosition 收的是父客户坐标。旧实现把 ClientToScreen 的屏幕坐标直接递进去，
    // 整条带就按窗口原点平移一段，看上去就是「带子横到正文里、压住文字」。
    wxWindow* host = hint->GetParent();
    const auto frame_rect = [host](wxWindow* win) {
        if (!host || !win) return wxRect();
        return wxRect(host->ScreenToClient(win->ClientToScreen(wxPoint(0, 0))), win->GetSize());
    };
    const wxRect oldRect = frame_rect(hint);
    const wxPoint origin = ClientToScreen(wxPoint(0, 0));
    // 可放宽度 = 滚动条左边 4 DIP 到「正文列右缘」之间那段净空（判据 C：带子不压正文）。
    // 放不下 48 DIP 就不显示——宁可这次悬停没有带子，也不许把正文盖住。
    int maxW = 0;
    if (m_hintMaxW) {
        maxW = m_hintMaxW();   // host 给的是「净空」与「画布宽 − 32」取小，已是可用净宽
        if (maxW > 0 && maxW < 48) {
            hide_hint();
            return;
        }
    }
    hint->set_text(wxString::FromUTF8(text), maxW);
    const wxSize hs = hint->GetSize();
    // 竖直中心对准该章刻线（判据 D：与 tick 差 ≤ 8 DIP）；没有刻线时退回光标位置。
    int tick = hint_tick_y(y);
    if (tick < 0) tick = std::clamp(y, g.track.y, g.track.bottom());
    wxPoint target(origin.x - hs.GetWidth() - 4, origin.y + tick - hs.GetHeight() / 2);
    // SR_LEGACY_SBAR_HINT_POS：反证臂开关——恢复旧行为（屏幕坐标直接当父客户坐标、
    // 不补旧矩形置脏）。判据 C/D 在旧臂上必须变红，否则说明这两条判据测不到东西。
    const bool legacyPos = std::getenv("SR_LEGACY_SBAR_HINT_POS") != nullptr;
    if (host && !legacyPos) {
        target = host->ScreenToClient(target);
        const wxSize fsz = host->GetClientSize();
        // 右缘不许越过滚动条左边 4 DIP（判据 C：带子只能贴在滚动条一侧，不压正文），
        // 上下夹在窗口内。
        const int sbX = host->ScreenToClient(origin).x;
        const int maxX = (sbX - 4) - hs.GetWidth();
        target.x = std::max(0, std::min(target.x, maxX));
        target.y = std::clamp(target.y, 0, std::max(0, fsz.GetHeight() - hs.GetHeight()));
    }
    hint->SetPosition(target);
    if (!hint->IsShown()) hint->Show();
    // 旧矩形必须一起置脏：平台层 SetPosition 只 mark_dirty 新矩形，paint_toplevel 又只把
    // dirtyRect 合成进持久 surface —— 不补旧矩形，上一条带会整条留在屏幕上，肉眼就是
    // 「一次悬停冒出好几条章名带」。
    if (host && !legacyPos) {
        const wxRect newRect = frame_rect(hint);
        wxRect uni = newRect;
        if (oldRect.width > 0 && oldRect.height > 0) uni = oldRect.Union(newRect);
        host->Refresh(false, &uni);
    }
}

// 浮层文本的唯一来源：标记序号按 mark_at 取「之前最近的一条刻度」，文本形如
// 「章名 (n 章) . x%」；名称源缺失时退回「第 N 章」。探针与 update_hint 共用这一处。
int UiScrollBar::hint_mark_index(int y) const
{
    if (m_marks.empty()) return -1;
    const scrollbar::Geometry g = geometry();
    if (!g.visible || g.track.h <= 0) return -1;
    // 刻度位置的口径只在 ScrollBarPaint 里算一次：轨道顶到指针的距离 → 归一化下标。
    const int rel = std::clamp(y - g.track.y, 0, g.track.h);
    return scrollmarks::mark_at(m_marks, rel);
}

int UiScrollBar::hint_tick_y(int y) const
{
    const int index = hint_mark_index(y);
    if (index < 0) return -1;
    return scrollbar::mark_y(geometry(), m_marks[static_cast<std::size_t>(index)].norm);
}

std::string UiScrollBar::hint_text_at(int y) const
{
    const int index = hint_mark_index(y);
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
void UiScrollBar::probe_set_state(bool hover, bool drag)
{
    m_hot = hover;
    m_dragging = drag;
    Refresh(false);
    Update();
}

// 几何/命中快照一行给全：轨道、滑块、热区、净空、降级档、逐点命中结果。
// 点按**本窗客户坐标 DIP**（宿主按 top 客户坐标换算后传进来）。
// 判据「轨宽 5 设备 px」「行尾最后一字仍属正文」都靠这一行 + 取帧两个通道互相印证。
std::string UiScrollBar::geometry_line(const std::vector<wxPoint>& clientPoints) const
{
    const scrollbar::Metrics m = metrics();
    const scrollbar::Geometry g = geometry();
    const wxSize sz = GetClientSize();
    std::string line = "client=" + std::to_string(sz.GetWidth()) + "x" +
                       std::to_string(sz.GetHeight()) +
                       " visible=" + std::to_string(g.visible ? 1 : 0) +
                       " track=" + rect_text(g.track) + " thumb=" + rect_text(g.thumb) +
                       " hit=" + rect_text(scrollbar::hit_rect(area(), m, text_right())) +
                       " gutter=" + std::to_string(gutter_right()) +
                       " degraded=" + std::to_string(m.degraded ? 1 : 0) +
                       " trackW=" + std::to_string(m.trackW) +
                       " rightInset=" + std::to_string(m.rightInset) +
                       " textRight=" + std::to_string(text_right()) +
                       " pos=" + std::to_string(m_pos) + " thumbSize=" + std::to_string(m_thumb) +
                       " range=" + std::to_string(m_range) +
                       " marks=" + std::to_string(m_marks.size()) + " pts=";
    for (const wxPoint& p : clientPoints) {
        line += "[" + std::to_string(p.x) + "," + std::to_string(p.y) + ":" +
                std::to_string(hot_zone_hit(p.x, p.y) ? 1 : 0) + "]";
    }
    return line;
}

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

// 现场诊断：判「同一个浮层被反复 Move」还是「多实例同时在世」，只认对象地址与矩形，
// 不靠肉眼。所有矩形统一换算到顶层客户坐标——浮层的 parent 是顶层窗（wxPopupWindow
// 的壳层把 parent 提到 wxGetTopLevelParent），而平台层 paint/命中测试都用那一套坐标，
// 直接拿 ClientToScreen 的屏幕坐标当父客户坐标就会整体平移一段，看着像「条带跑进正文」。
std::string UiScrollBar::probe_hint_diag(int y) const
{
    auto* self = const_cast<UiScrollBar*>(this);
    wxWindow* top = wxGetTopLevelParent(self);
    int live = 0, shown = 0, emptyShown = 0;
    std::string list;
    if (top) {
        for (wxWindow* c : top->GetChildren()) {
            auto* h = dynamic_cast<ScrollBarHint*>(c);
            if (!h) continue;
            ++live;
            const bool vis = h->IsShown();
            const bool empty = h->text().IsEmpty();
            if (vis) ++shown;
            if (vis && empty) ++emptyShown;
            const wxPoint p = top->ScreenToClient(h->ClientToScreen(wxPoint(0, 0)));
            const wxSize s = h->GetSize();
            list += " [" + std::to_string(reinterpret_cast<std::uintptr_t>(h)) + " " +
                    std::to_string(p.x) + "," + std::to_string(p.y) + " " +
                    std::to_string(s.x) + "x" + std::to_string(s.y) + " " +
                    (vis ? "v" : "h") + (empty ? "e" : "") + "]";
        }
    }
    const wxPoint sbp = top ? top->ScreenToClient(self->ClientToScreen(wxPoint(0, 0)))
                            : wxPoint();
    const wxSize sbs = self->GetSize();
    const int tickRel = self->hint_tick_y(y);
    int hc = -1;
    std::string shownTxt, kept, nl;
    if (m_hint) {
        auto* h = static_cast<ScrollBarHint*>(m_hint);
        shownTxt = std::string(h->shown_text().utf8_str());
        kept = std::to_string(h->kept_chars());
        nl = std::to_string(h->line_count());
        if (top && h->IsShown()) {
            const wxPoint hp = top->ScreenToClient(h->ClientToScreen(wxPoint(0, 0)));
            hc = hp.y + h->GetSize().GetHeight() / 2;
        }
    }
    return "live=" + std::to_string(live) + " shown=" + std::to_string(shown) +
           " empty=" + std::to_string(emptyShown) + " sb=" + std::to_string(sbp.x) + "," +
           std::to_string(sbp.y) + " " + std::to_string(sbs.GetWidth()) + "x" +
           std::to_string(sbs.GetHeight()) + " tick=" +
           std::to_string(tickRel < 0 ? -1 : sbp.y + tickRel) + " hc=" + std::to_string(hc) +
           " vsh=" + std::to_string(self->IsShown() ? 1 : 0) + " vbest=" +
           std::to_string(self->GetBestSize().GetWidth()) + " vmin=" +
           std::to_string(self->GetMinSize().GetWidth()) + " marks=" +
           std::to_string(m_marks.size()) + " track=" + std::to_string(track_height()) +
           " thumb_h=" + std::to_string(thumb_height()) + " range=" + std::to_string(m_range) +
           " lines=" + nl + " kept=" + kept + " shown=[" + shownTxt + "] rects=[" + list + " ]";
}
#endif
