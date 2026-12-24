// ScrollBar.cpp —— 自绘滚动条实现（见 ScrollBar.height）。
#include "ScrollBar.h"

#include "../Core/Theme.h"
#include "ScrollBarPaint.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace {

widgets::Color rgba(const ColorRGBA8& c)
{
    return widgets::rgb(c.r, c.g, c.b, c.a);
}

// 矩形打点用（探针一行里给 x,y,w,h，省得脚本再拼）。
std::string rect_text(const scrollbar::Rect& r)
{
    return std::to_string(r.x) + "," + std::to_string(r.y) + "," + std::to_string(r.width) + "," +
           std::to_string(r.height);
}

// 离屏量文本用的一次性画布（1x1 表面即可，量测不落屏）。
struct ScratchCanvas {
    SDL_Surface* surface = nullptr;
    widgets::Canvas* canvas = nullptr;
    ScratchCanvas()
    {
        surface = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
        canvas = new widgets::Canvas(surface, 1.0);
    }
    ~ScratchCanvas()
    {
        delete canvas;
        if (surface) SDL_DestroySurface(surface);
    }
};

widgets::Font hint_font()
{
    widgets::Font f;
    f.px = 12;
    return f;
}

// 控件在屏幕坐标系里的原点（顶层窗口位置 + 逐级 rect 偏移）。
widgets::Point widget_screen_origin(widgets::Widget* w)
{
    int x = 0, y = 0;
    for (widgets::Widget* p = w; p; p = p->parent()) {
        x += p->rect().x;
        y += p->rect().y;
    }
    if (w) {
        if (SDL_Window* win = w->sdl_window()) {
            int wx = 0, wy = 0;
            SDL_GetWindowPosition(win, &wx, &wy);
            x += wx;
            y += wy;
        }
    }
    return widgets::Point(x, y);
}

} // namespace

// 章节提示：光标停在轨道上时在条左侧浮一小块「第 N 章 · x%」。
// 独立弹层而非在条内画：细轨只有 ~10px，任何文字都放不下。
class ScrollBar::HintWindow : public widgets::Widget
{
public:
    HintWindow()
        : widgets::Widget(nullptr, widgets::Rect(0, 0, 1, 1),
                          widgets::kBorderNone | widgets::kPopup | widgets::kTopLevel)
    {
        show(false);
    }

    // 标题完整显示：宽度以 maxW 为上限**折行**（最多两行），不再按剩余宽度把标题砍成
    // 「第 11 章 …」。两行仍放不下（极长标题）才尾部省略，且尽量保留 60% 字符。
    void set_text(const std::wstring& text, int maxW)
    {
        if (text == m_text && maxW == m_maxW) return;
        m_text = text;
        m_maxW = maxW;
        rewrap();
        set_size(best_size());
        invalidate();
    }

    const std::wstring& text() const { return m_text; }
    // 折行后的实际显示文本（原样拼接，供探针与「完整标题相等」判据比对）。
    std::wstring shown_text() const
    {
        std::wstring s;
        for (const std::wstring& l : m_lines) s += l;
        return s;
    }
    std::size_t kept_chars() const { return m_keptChars; }
    std::size_t line_count() const { return m_lines.size(); }

    widgets::Size best_size() const
    {
        ScratchCanvas sc;
        sc.canvas->set_font(hint_font());
        const int lineH = line_height(*sc.canvas);
        int tw = 0;
        for (const std::wstring& l : m_lines) {
            const int w = sc.canvas->measure_text(l).x;
            if (w > tw) tw = w;
        }
        const int h = static_cast<int>(m_lines.size()) * lineH + 10;
        return widgets::Size(std::max(48, tw + 16), std::max(18, h));
    }

    void on_paint(widgets::Canvas& c) override
    {
        const ColorRGBA8& bg = theme::current().window_bg;
        const ColorRGBA8& fg = theme::current().text_primary;
        c.clear(rgba(theme::mix_rgb(bg, fg, 0.10f)));
        const widgets::Size sz = client_size();
        c.set_font(hint_font());
        c.set_text_color(rgba(fg));
        const int lineH = line_height(c);
        int y = 5;
        for (const std::wstring& l : m_lines) {
            const widgets::Size ts = c.measure_text(l);
            c.draw_text(l, (sz.x - ts.x) / 2, static_cast<int>(y + (lineH - 4 - ts.y) / 2));
            y += lineH;
        }
    }

private:
    static int line_height(const widgets::Canvas& c)
    {
        return c.measure_text(L"Agy\u4E2D").y + 4;   // 行高 = 文字高 + 4 DIP（Captain 口径）
    }

    // 贪心按字符折行；返回消耗掉的字符数与行表。
    std::size_t greedy_wrap(const std::wstring& s, std::size_t from, int maxLineW, int maxLines,
                            std::vector<std::wstring>& out) const
    {
        ScratchCanvas sc;
        sc.canvas->set_font(hint_font());
        const auto width = [&](const std::wstring& x) { return sc.canvas->measure_text(x).x; };
        std::size_t i = from;
        int lines = 0;
        while (i < s.size() && lines < maxLines) {
            std::wstring line;
            while (i < s.size()) {
                const std::wstring next = line + s[i];
                if (maxLineW > 0 && !line.empty() && width(next) > maxLineW) break;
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
        if (m_text.empty()) return;
        const int maxLineW = m_maxW > 0 ? m_maxW - 16 : 0;
        std::size_t used = greedy_wrap(m_text, 0, maxLineW, 2, m_lines);
        if (used >= m_text.size()) return;   // 两行内放得下，标题完整
        // 两行放不下：尾部省略，保留 ≥60% 字符（放不下时保留物理上最多的那一段）。
        const std::wstring ell(1, wchar_t(0x2026));
        const std::size_t total = m_text.size();
        const std::size_t want = static_cast<std::size_t>(std::ceil(total * 0.6));
        std::size_t keep = std::min(total, std::max<std::size_t>(used, want));
        for (;;) {
            std::vector<std::wstring> probe;
            const std::size_t got = greedy_wrap(m_text.substr(0, keep) + ell, 0, maxLineW, 2, probe);
            if (got >= keep + ell.size() || keep <= 1) {
                m_lines = probe;
                m_keptChars = keep;
                return;
            }
            --keep;
        }
    }

    std::wstring m_text;
    std::vector<std::wstring> m_lines;
    std::size_t m_keptChars = 0;   // 省略时保留了原串的前多少个字符（探针用）
    int m_maxW = 0;                // 浮层允许的最大宽度（0 = 不折行不截断）
};

ScrollBar::ScrollBar(widgets::Widget* parent, widgets::Rect geom)
    : widgets::Widget(parent, geom, widgets::kWantChars | widgets::kBorderNone)
{
    if (rect().width <= 0 || rect().height <= 0) set_size(16, 96);
}

int ScrollBar::max_pos() const
{
    return std::max(0, m_range - m_thumb);
}

scrollbar::Range ScrollBar::range() const
{
    return scrollbar::Range{m_pos, m_thumb, m_range};
}

scrollbar::Rect ScrollBar::area() const
{
    const widgets::Size sz = client_size();
    return scrollbar::Rect{0, 0, sz.x, sz.y};
}

// 净空由宿主给（正文墨迹右缘 → 轨道左缘）；未接线时按 24（本窗是正文右侧的独立
// 窄列，16 DIP 的列宽 + 画布右留白本来就够，不会触到降级档）。
int ScrollBar::gutter_right() const
{
    if (!m_gutterRight) return 24;
    return std::max(0, m_gutterRight());
}

scrollbar::Metrics ScrollBar::metrics() const
{
    return scrollbar::metrics_for(gutter_right());
}

scrollbar::Geometry ScrollBar::geometry() const
{
    return scrollbar::layout(area(), range(), metrics());
}

int ScrollBar::text_right() const
{
    const scrollbar::Metrics m = metrics();
    return area().right() - m.rightInset - m.trackW - gutter_right();
}

// 视口段长 = 轨道长 × 视口/内容（共用布局：轨 4 / 圆角 2 / 上下留 4 / 滑块最小 28）。
int ScrollBar::track_height() const
{
    const scrollbar::Geometry g = geometry();
    return g.visible ? g.track.height : 0;
}

int ScrollBar::thumb_height() const
{
    const scrollbar::Geometry g = geometry();
    return g.visible ? g.thumb.height : 0;
}

int ScrollBar::thumb_top() const
{
    const scrollbar::Geometry g = geometry();
    return g.visible ? g.thumb.y : 0;
}

// hover 判定（滑块 ± 一定余量）：视口段按真实比例可能只有几 DIP，热区仍按 12 DIP
// 给，否则厚书上一屏的段抓不到。
bool ScrollBar::thumb_hit(int y) const
{
    const int top = thumb_top();
    const int th = thumb_height();
    if (th <= 0) return false;
    const int pad = std::max(0, (12 - th) / 2);
    return y >= top - pad && y < top + th + pad;
}

// 命中热区（spec §16）：左扩 min(8, 净空−2)、右吃满 rightInset；与正文墨迹相交面积
// 恒为 0。热区外的点击交给画布（行尾最后一个字仍然是正文的）。
bool ScrollBar::hot_zone_hit(int x, int y) const
{
    return scrollbar::hit_test(geometry(), area(), metrics(), text_right(), x, y);
}

void ScrollBar::SetScrollbar(int position, int thumbSize, int range, int pageSize, bool refresh)
{
    m_thumb = std::max(1, thumbSize);
    m_range = std::max(0, range);
    m_page = std::max(1, pageSize);
    m_pos = std::clamp(position, 0, max_pos());
    if (refresh) invalidate();
}

void ScrollBar::SetThumbPosition(int viewStart)
{
    const int next = std::clamp(viewStart, 0, max_pos());
    if (next == m_pos) return;
    m_pos = next;
    invalidate();
}

void ScrollBar::send_event(ScrollEvent ev, int position)
{
    if (on_scroll) on_scroll(ev, position);
}

bool ScrollBar::on_event(const SDL_Event& e)
{
    switch (e.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT) return on_left_down(e);
        return false;
    case SDL_EVENT_MOUSE_MOTION:
        return on_motion(e);
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT) return on_left_up(e);
        return false;
    case SDL_EVENT_MOUSE_WHEEL:
        return on_mouse_wheel(e);
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        return on_leave();
    default:
        return false;
    }
}

void ScrollBar::on_paint(widgets::Canvas& c)
{
    paint(c);
}

// 绘制全部走 ScrollBarPaint（与统计页同一段代码、同一套 token）：
// ① 一条连续轨（0.10）；② 章刻度（0.30，压在轨道上不切断它）；③ 滑块（0.36 / hover
// 0.52 / 拖动 0.68）。取色不许用 accent——彩色主题下会变成一条彩色条。
// 不可滚动（内容 ≤ 视口）时 layout 给 visible=false ⇒ 这里什么都不画，正文零位移。
void ScrollBar::paint(widgets::Canvas& c)
{
    const theme::ThemeTokens& tk = theme::current();
    c.clear(rgba(tk.window_bg));

    const scrollbar::Geometry g = geometry();
    if (!g.visible) return;
    draw::Canvas cv(c);
    scrollbar::draw(cv, g, scrollbar::State{m_hot, m_dragging}, scrollbar::palette(tk), m_marks,
                   true);
}

bool ScrollBar::on_left_down(const SDL_Event& e)
{
    const int x = static_cast<int>(e.button.x) - rect().x;
    const int y = static_cast<int>(e.button.y) - rect().y;
    // 热区之外不接管（文字保护带以内属于画布）：本窗落在正文右侧的独立窄列里，
    // 正常情况下整窗都在热区内，只有净空被压到极窄时才会有这一小块。
    if (!hot_zone_hit(x, y)) return false;
    if (thumb_hit(y)) {
        m_dragging = true;
        m_drag_grab = y - thumb_top();
        if (widgets::Widget::capture_widget() != this) capture_mouse();
        return true;
    }
    // 轨道空白：按页翻（上/下），并同步自身位置。
    const int dir = (y < thumb_top()) ? -1 : 1;
    const int next = std::clamp(m_pos + dir * m_page, 0, max_pos());
    if (next == m_pos) return true;
    m_pos = next;
    invalidate();
    send_event(dir < 0 ? ScrollEvent::kPageUp : ScrollEvent::kPageDown, m_pos);
    return true;
}

bool ScrollBar::on_motion(const SDL_Event& e)
{
    const int x = static_cast<int>(e.motion.x) - rect().x;
    const int y = static_cast<int>(e.motion.y) - rect().y;
    if (m_dragging) {
        // 抓住滑块顶的偏移拖：y 换成「指针 − 抓取偏移」再交给共用换算式。
        const int next = scrollbar::pos_from_y(geometry(), range(), y, m_drag_grab);
        if (next != m_pos) {
            m_pos = next;
            invalidate();
            send_event(ScrollEvent::kThumbTrack, m_pos);
        }
        return true;
    }
    const bool hot = hot_zone_hit(x, y) && thumb_hit(y);
    if (hot != m_hot) {
        m_hot = hot;
        invalidate();
    }
    update_hint(y);
    return false;
}

bool ScrollBar::on_left_up(const SDL_Event&)
{
    if (!m_dragging) return false;
    m_dragging = false;
    if (widgets::Widget::capture_widget() == this) release_mouse();
    send_event(ScrollEvent::kThumbRelease, m_pos);
    send_event(ScrollEvent::kChanged, m_pos);
    return true;
}

bool ScrollBar::on_leave()
{
    if (!m_dragging && m_hot) {
        m_hot = false;
        invalidate();
    }
    hide_hint();
    return false;
}

bool ScrollBar::on_mouse_wheel(const SDL_Event& e)
{
    const float dy = e.wheel.y;
    if (dy == 0.0f) return false;
    const int lines = std::max(1, static_cast<int>(std::lround(std::fabs(dy))));
    const int dir = (dy > 0.0f) ? -1 : 1;
    const int next = std::clamp(m_pos + dir * lines * m_line, 0, max_pos());
    if (next == m_pos) return false;
    m_pos = next;
    invalidate();
    send_event(dir < 0 ? ScrollEvent::kLineUp : ScrollEvent::kLineDown, m_pos);
    return true;
}

void ScrollBar::SetChapterMarks(std::vector<scrollmarks::Mark> marks)
{
    m_marks = std::move(marks);
    invalidate();
}

void ScrollBar::SetChapterNameSource(std::function<std::string(int)> fn)
{
    m_chapterName = std::move(fn);
}

void ScrollBar::SetHintMaxWidth(std::function<int()> fn)
{
    m_hintMaxW = std::move(fn);
}

void ScrollBar::SetGutterRight(std::function<int()> fn)
{
    m_gutterRight = std::move(fn);
    invalidate();
}

// 光标所在的章：mark_at 给的是「之上最近的刻度」，也就是当前阅读位置所在的章。
void ScrollBar::update_hint(int y)
{
    if (m_dragging || m_marks.empty()) {
        hide_hint();
        return;
    }
    const scrollbar::Geometry g = geometry();
    if (!g.visible || g.track.height <= 0) {
        hide_hint();
        return;
    }
    const std::string text = hint_text_at(y);
    if (text.empty()) {
        hide_hint();
        return;
    }
    if (!m_hint) m_hint = new HintWindow();
    HintWindow* hint = m_hint;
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
    hint->set_text(widgets::to_wide(text), maxW);
    const widgets::Size hs = hint->rect().size();
    // 竖直中心对准该章刻线（判据 D：与 tick 差 ≤ 8 DIP）；没有刻线时退回光标位置。
    int tick = hint_tick_y(y);
    if (tick < 0) tick = std::clamp(y, g.track.y, g.track.bottom());

    const widgets::Point origin = widget_screen_origin(this);
    widgets::Point target(origin.x - hs.x - 4, origin.y + tick - hs.y / 2);

    // 右缘不许越过滚动条左边 4 DIP（判据 C：带子只能贴在滚动条一侧，不压正文），
    // 上下夹在窗口内。
    {
        const int topH = top_level() ? top_level()->rect().h : 0;
        const int maxX = (origin.x - 4) - hs.x;
        target.x = std::max(0, std::min(target.x, maxX));
        target.y = std::clamp(target.y, 0, std::max(0, topH - hs.y));
    }
    hint->set_rect(widgets::Rect(target.x, target.y, hs.x, hs.y));
    if (!hint->visible()) hint->show(true);
    hint->invalidate();
}

// 浮层文本的唯一来源：标记序号按 mark_at 取「之前最近的一条刻度」，文本形如
// 「章名 (n 章) . x%」；名称源缺失时退回「第 N 章」。探针与 update_hint 共用这一处。
int ScrollBar::hint_mark_index(int y) const
{
    if (m_marks.empty()) return -1;
    const scrollbar::Geometry g = geometry();
    if (!g.visible || g.track.height <= 0) return -1;
    // 刻度位置的口径只在 ScrollBarPaint 里算一次：轨道顶到指针的距离 → 归一化下标。
    const int rel = std::clamp(y - g.track.y, 0, g.track.height);
    return scrollmarks::mark_at(m_marks, rel);
}

int ScrollBar::hint_tick_y(int y) const
{
    const int index = hint_mark_index(y);
    if (index < 0) return -1;
    return scrollbar::mark_y(geometry(), m_marks[static_cast<std::size_t>(index)].norm);
}

std::string ScrollBar::hint_text_at(int y) const
{
    const int index = hint_mark_index(y);
    if (index < 0) return std::string();
    const scrollmarks::Mark& mark = m_marks[static_cast<std::size_t>(index)];
    std::string name;
    if (m_chapterName) name = m_chapterName(mark.spine);
    const int percent = static_cast<int>(std::lround(mark.norm * 100.0));
    std::string text = name.empty() ? ("第 " + std::to_string(mark.spine + 1) + " 章") : name;
    if (mark.count > 1) text += " (" + std::to_string(mark.count) + " 章)";
    text += " · " + std::to_string(percent) + "%";
    return text;
}

void ScrollBar::hide_hint()
{
    if (m_hint && m_hint->visible()) m_hint->show(false);
}

#ifdef SR_ENABLE_TEST_HOOKS
void ScrollBar::probe_set_state(bool hover, bool drag)
{
    m_hot = hover;
    m_dragging = drag;
    invalidate();
    invalidate_now();
}

// 几何/命中快照一行给全：轨道、滑块、热区、净空、降级档、逐点命中结果。
std::string ScrollBar::geometry_line(const std::vector<widgets::Point>& clientPoints) const
{
    const scrollbar::Metrics m = metrics();
    const scrollbar::Geometry g = geometry();
    const widgets::Size sz = client_size();
    std::string line = "client=" + std::to_string(sz.x) + "x" + std::to_string(sz.y) +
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
    for (const widgets::Point& p : clientPoints) {
        line += "[" + std::to_string(p.x) + "," + std::to_string(p.y) + ":" +
                std::to_string(hot_zone_hit(p.x, p.y) ? 1 : 0) + "]";
    }
    return line;
}

// 探针：合成一次 hover 并让浮层保持可见，好让脚本接着抓图。
std::string ScrollBar::probe_hover(int y, const std::string& pngPath)
{
    m_hot = thumb_hit(y);
    update_hint(y);
    invalidate();
    invalidate_now();
    widgets::App::instance().yield();
    const std::string text = hint_text_at(y);
    if (!pngPath.empty() && m_hint && m_hint->sdl_window()) {
        SDL_Surface* s = SDL_GetWindowSurface(m_hint->sdl_window());
        const widgets::Size hs = m_hint->client_size();
        if (s && hs.x > 0 && hs.y > 0) {
            widgets::Image img(hs.x, hs.y);
            if (img.ok() && SDL_ConvertPixels(hs.x, hs.y, s->format, s->pixels, s->pitch,
                                              SDL_PIXELFORMAT_RGBA32, img.data(), hs.x * 4)) {
                img.save_png(pngPath);
            }
        }
    }
    return text;
}

// 现场诊断：判「同一个浮层被反复 Move」还是「多实例同时在世」，只认对象地址与矩形。
std::string ScrollBar::probe_hint_diag(int y) const
{
    auto* self = const_cast<ScrollBar*>(this);
    const int live = m_hint ? 1 : 0;
    const bool vis = m_hint && m_hint->visible();
    const int shown = vis ? 1 : 0;
    const bool empty = m_hint && m_hint->text().empty();
    const int emptyShown = (vis && empty) ? 1 : 0;
    std::string list;
    if (m_hint) {
        const widgets::Rect r = m_hint->rect();
        list += " [" + std::to_string(reinterpret_cast<std::uintptr_t>(m_hint)) + " " +
                std::to_string(r.x) + "," + std::to_string(r.y) + " " + std::to_string(r.width) + "x" +
                std::to_string(r.height) + " " + (vis ? "v" : "h") + (empty ? "e" : "") + "]";
    }
    const widgets::Point sbp = widget_screen_origin(self);
    const widgets::Size sbs = self->rect().size();
    const int tickRel = self->hint_tick_y(y);
    int hc = -1;
    std::string shownTxt, kept, nl;
    if (m_hint) {
        shownTxt = widgets::to_utf8(m_hint->shown_text());
        kept = std::to_string(m_hint->kept_chars());
        nl = std::to_string(m_hint->line_count());
        if (m_hint->visible()) hc = m_hint->rect().y + m_hint->rect().height / 2;
    }
    return "live=" + std::to_string(live) + " shown=" + std::to_string(shown) +
           " empty=" + std::to_string(emptyShown) + " sb=" + std::to_string(sbp.x) + "," +
           std::to_string(sbp.y) + " " + std::to_string(sbs.x) + "x" + std::to_string(sbs.y) +
           " tick=" + std::to_string(tickRel < 0 ? -1 : sbp.y + tickRel) + " hc=" +
           std::to_string(hc) + " vsh=" + std::to_string(self->visible() ? 1 : 0) +
           " vbest=" + std::to_string(16) + " vmin=" + std::to_string(16) +
           " marks=" + std::to_string(m_marks.size()) + " track=" + std::to_string(track_height()) +
           " thumb_h=" + std::to_string(thumb_height()) + " range=" + std::to_string(m_range) +
           " lines=" + nl + " kept=" + kept + " shown=[" + shownTxt + "] rects=[" + list + " ]";
}
#endif
