// UiScrollBar.cpp —— 自绘滚动条实现（见 UiScrollBar.h）。
#include "UiScrollBar.h"

#include "../Core/Theme.h"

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

int UiScrollBar::track_height() const
{
    return std::max(0, GetClientSize().GetHeight() - 4);
}

// 视口段长 = 轨道长 × 视口/内容：按真实比例画（判据 D：与比例差 ≤ 2 px）。
// 旧实现有 24 px 地板，厚书上一屏的视口会画成 24 px，比例失真；地板降到 3 px
// 只为「细到看不见」，拖拽手感改用加宽后的热区（thumb_hit）保证，不再靠画粗。
int UiScrollBar::thumb_height() const
{
    const int track = track_height();
    if (track <= 0 || m_range <= 0) return 0;
    const int h = static_cast<int>(
        static_cast<long long>(track) * std::max(1, m_thumb) / m_range);
    return std::clamp(h, std::min(track, 3), track);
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

// 视口段按真实比例可能只有几 px，热区仍给到 12 DIP（Fitts：鼠标 20 DIP 是整条
// 轨道的口径，滑块本身只需要「抓得住」），否则厚书上一屏的段抓不到。
bool UiScrollBar::thumb_hit(int y) const
{
    const int top = thumb_top();
    const int th = thumb_height();
    const int pad = std::max(0, (12 - th) / 2);
    return y >= top - pad && y < top + th + pad;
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

// 三段式：① 一条连续细轨（判据 A 的「非底色连续段数 == 1」由它保证）；
// ② 轨道上按章位置画刻度短横（比轨道深一档，压在同一列上，不会把轨道切断）；
// ③ 当前视口用一段加宽加深的区段表示（判据 D 的长度 = 视口/全书比例 × 轨道长）。
// 旧实现没有轨道：「章刻度 + 滑块」两组各自长短不一、彼此断开，读起来像碎片。
void UiScrollBar::paint(wxDC& dc)
{
    const ColorRGBA8& bg = theme::current().window_bg;
    dc.SetBackground(wxBrush(rgba(bg)));
    dc.Clear();

    const int th = thumb_height();
    if (th <= 0 || max_pos() <= 0) return;

    const wxSize sz = GetClientSize();
    const int w = sz.GetWidth();
    const int h = sz.GetHeight();
    const ColorRGBA8& text = theme::current().text_primary;
    const int track = track_height();
    if (track <= 0) return;
    // 轨道宽 3 DIP（判据 B）；canvas 已按界面倍率缩放，这里只写 DIP。
    const int trackW = 3;
    // 右缘距窗口右边 4 DIP（判据 C）；轨道整体贴在滚动条靠正文的一侧。
    const int right = std::max(trackW + 4, w - 4);
    const int left = right - trackW;
    const int top = 2;
    const int bot = std::max(top + 1, h - 2);
    const double cx = (left + right) / 2.0;

    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(mix(bg, text, 0.16f)));
    dc.DrawRoundedRectangle(left, top, trackW, bot - top, trackW / 2);

    // 刻度：7 DIP 短横，居中压在轨道上（不打断连续性），颜色比轨道深一档。
    if (!m_marks.empty()) {
        dc.SetPen(wxPen(mix(bg, text, 0.34f), 1));
        const int half = 3;   // 7 DIP = 2×3 + 1
        for (const scrollmarks::Mark& m : m_marks) {
            const int y = 2 + std::clamp(static_cast<int>(std::lround(m.norm * track)), 0, track - 1);
            dc.DrawLine(static_cast<int>(cx) - half, y, static_cast<int>(cx) - half + 6, y);
        }
    }

    // 视口段：比轨道宽 1 DIP、颜色深一档，看得出「这一段是当前可见范围」。
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(mix(bg, text, m_hot ? 0.62f : 0.46f)));
    const int segW = trackW + 1;
    const int segX = static_cast<int>(std::lround(cx - segW / 2.0));
    dc.DrawRoundedRectangle(segX, thumb_top(), segW, th, segW / 2);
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

void UiScrollBar::SetHintMaxWidth(std::function<int()> fn)
{
    m_hintMaxW = std::move(fn);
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
    if (tick < 0) tick = std::clamp(y - 2, 0, track);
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
    const int track = track_height();
    if (track <= 0) return -1;
    const int rel = std::clamp(y - 2, 0, track);
    return scrollmarks::mark_at(m_marks, rel);
}

int UiScrollBar::hint_tick_y(int y) const
{
    const int index = hint_mark_index(y);
    if (index < 0) return -1;
    const int track = track_height();
    if (track <= 0) return -1;
    return 2 + std::clamp(static_cast<int>(std::lround(
                              m_marks[static_cast<std::size_t>(index)].norm * track)),
                          0, track - 1);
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
