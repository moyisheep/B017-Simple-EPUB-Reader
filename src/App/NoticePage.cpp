// NoticePage.cpp —— 错误页 / 空章页自绘实现（见 NoticePage.height）。
#include "NoticePage.h"

#include "HostInternal.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace notice {

namespace {

// ---- 设计常量（设计 DIP，spec §8 / §21 + ui-consistency-plan）----
constexpr int kColMaxW      = 420;
constexpr int kPadSide      = 24;
constexpr int kRingSize     = 40;
constexpr double kRingStroke = 1.5;
constexpr int kGapRingTitle = 16;
constexpr int kGapRow       = 8;
constexpr int kGapTitleBody = 16;
constexpr int kGapBodyPath  = 12;
constexpr int kGapActions   = 24;
constexpr int kBtnH         = 36;
constexpr int kBtnPadX      = 20;
constexpr int kBtnGapX      = 8;
constexpr int kBtnGapY      = 8;
constexpr int kGapHint      = 12;
constexpr int kBottomSlack  = 24;

double px(double design_px) { return design_px * 0.75; }   // 1 px = 0.75 pt @ 96dpi

widgets::Font weight_font(double design_px, int weight)
{
    widgets::Font f = draw::FontPx(static_cast<int>(design_px + 0.5));
    f.weight = weight;
    return f;
}

struct Fonts {
    widgets::Font eyebrow, title, body, file, btn, hint;
};

Fonts make_fonts()
{
    Fonts f;
    f.eyebrow = weight_font(12, 600);
    f.title   = weight_font(20, 600);
    f.body    = weight_font(13, 400);
    f.file    = weight_font(12, 400);
    f.btn     = weight_font(14, 500);
    f.hint    = weight_font(12, 400);
    return f;
}

struct Skin {
    widgets::Color page;    // content_bg
    widgets::Color ink1, ink2, ink3;
    widgets::Color accent, onAccent, hover, borderControl, focusRing;
};

unsigned char to8(float v)
{
    return static_cast<unsigned char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

Skin make_skin()
{
    const theme::ThemeTokens& t = theme::current();
    Skin s;
    s.page     = widgets::rgb(to8(t.content_bg.r), to8(t.content_bg.g), to8(t.content_bg.b));
    s.ink1     = draw::Col(t.text_primary);
    s.ink2     = draw::Col(t.text_secondary);
    s.ink3     = draw::Col(t.text_muted);
    s.accent   = draw::Col(t.accent);
    s.onAccent = s.page;
    s.hover    = draw::Col(t.hover_bg);
    s.borderControl = draw::Col(t.border_control);
    s.focusRing = draw::Col(t.focus_ring);
    return s;
}

int line_h(draw::Canvas& cv, const widgets::Font& f, double scale)
{
    const int phys = cv.Measure(L"Ag", f).y;
    return static_cast<int>(std::lround(phys / std::max(0.05, scale)));
}

bool inside(const widgets::Rect& r, double x, double y)
{
    return r.width > 0 && r.height > 0 &&
           x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

// ---- 折行：与旧 HTML 页等效的口径（CJK↔拉丁可断、'/' '\' 可断、超长词强断）----
struct CodePt {
    std::string bytes;
    unsigned cp = 0;
};

std::vector<CodePt> split_codepoints(const std::string& s)
{
    std::vector<CodePt> out;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char lead = static_cast<unsigned char>(s[i]);
        std::size_t width = 1;
        if (lead >= 0xF0) width = 4;
        else if (lead >= 0xE0) width = 3;
        else if (lead >= 0xC0) width = 2;
        if (i + width > s.size()) width = s.size() - i;
        unsigned cp = lead;
        if (width == 2) cp = ((lead & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
        else if (width == 3)
            cp = ((lead & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
        else if (width == 4)
            cp = ((lead & 0x07u) << 18) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
        out.push_back({ s.substr(i, width), cp });
        i += width;
    }
    return out;
}

bool is_cjk_cp(unsigned cp)
{
    return (cp >= 0x2E80 && cp <= 0x9FFF) ||    // CJK 部首/符号/假名/统一表意
           (cp >= 0xAC00 && cp <= 0xD7AF) ||    // 韩文音节
           (cp >= 0xF900 && cp <= 0xFAFF) ||    // 兼容表意
           (cp >= 0xFE30 && cp <= 0xFE4F) ||    // 竖排标点
           (cp >= 0xFF00 && cp <= 0xFFEF) ||    // 全角
           (cp >= 0x20000 && cp <= 0x3FFFF);    // 扩展区
}

bool break_allowed(unsigned a, unsigned b)
{
    if (a == ' ' || b == ' ') return true;
    if (a == '/' || a == '\\' || b == '/' || b == '\\') return true;
    if (a == '-' || b == '-') return true;
    if ((a >= 0x2000 && a <= 0x206F) || (b >= 0x2000 && b <= 0x206F)) return true;
    return is_cjk_cp(a) || is_cjk_cp(b);
}

std::string join_range(const std::vector<CodePt>& v, std::size_t from, std::size_t to)
{
    std::string s;
    for (std::size_t i = from; i < to; ++i) s += v[i].bytes;
    return s;
}

// width_of 以设计 DIP 返回测量宽度；返回值按「能塞进 maxW 才算不溢出」判。
std::vector<std::string> wrap_lines(const std::string& text, int maxW,
                                    const std::function<int(const std::string&)>& width_of)
{
    std::vector<std::string> out;
    if (text.empty()) return out;
    const std::vector<CodePt> cps = split_codepoints(text);
    std::vector<CodePt> cur;
    auto emit = [&](std::size_t n) {
        out.push_back(join_range(cur, 0, n));
        cur.erase(cur.begin(), cur.begin() + static_cast<std::ptrdiff_t>(n));
    };
    for (const CodePt& cp : cps) {
        if (cp.cp == '\n') {
            if (!cur.empty()) emit(cur.size());
            continue;
        }
        cur.push_back(cp);
        while (cur.size() > 1 && width_of(join_range(cur, 0, cur.size())) > maxW) {
            std::size_t split = 0;
            for (std::size_t k = cur.size() - 1; k >= 1; --k) {
                if (break_allowed(cur[k - 1].cp, cur[k].cp)) {
                    split = k;
                    break;
                }
            }
            if (split == 0) split = cur.size() - 1;   // 超长词强断：至少留一个字符
            emit(split);
        }
    }
    if (!cur.empty()) emit(cur.size());
    return out;
}

} // namespace

Panel& panel()
{
    static Panel p;
    return p;
}

void Panel::SetData(Data data)
{
    m_data = std::move(data);
    m_built = false;
    m_hover = -1;
    m_focus = m_data.actions.empty() ? -1 : 0;
}

int Panel::Measure(int width, int height, double scale)
{
    SDL_Surface* scratch = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
    widgets::Canvas mc(scratch, 1.0);
    draw::Canvas cv(mc);
    Layout(cv, width, height, 1.0, scale > 0.0 ? scale : 1.0);
    if (scratch) SDL_DestroySurface(scratch);
    return m_contentH;
}

void Panel::Paint(widgets::Canvas& dc, const widgets::Rect& area, float scroll, double scale)
{
    draw::Canvas cv(dc);
    const bool dip_dc = true;
    const double s_draw = dip_dc ? 1.0 : (scale > 0.0 ? scale : 1.0);
    const int w_dip = dip_dc ? area.width
                             : static_cast<int>(std::lround(area.width / s_draw));
    const int h_dip = dip_dc ? area.height
                             : static_cast<int>(std::lround(area.height / s_draw));
    if (!m_built || m_viewW != w_dip || m_viewH != h_dip || m_scale != s_draw)
        Layout(cv, w_dip, h_dip, s_draw, s_draw);
    const Skin s = make_skin();
    cv.Rect(area, s.page);
    const int dy = area.y - static_cast<int>(std::lround(std::max(0.0f, scroll) * m_scale));
    Draw(cv, area.x, dy);
}

void Panel::Layout(draw::Canvas& cv, int width, int height, double draw_scale,
                   double metrics_scale)
{
    m_scale = draw_scale > 0.0 ? draw_scale : 1.0;
    m_viewW = width;
    m_viewH = height;
    m_built = true;
    const double ms = metrics_scale > 0.0 ? metrics_scale : 1.0;
    const Fonts f = make_fonts();

    m_colW = std::max(80, std::min(kColMaxW, width - 2 * kPadSide));
    m_x0 = (width - m_colW) / 2;

    auto phys_w = [&](const std::string& t, const widgets::Font& fo) {
        return static_cast<int>(std::lround(cv.Measure(draw::U8(t), fo).x / ms));
    };
    const auto wrap = [&](const std::string& text, const widgets::Font& fo) {
        return wrap_lines(text, m_colW, [&](const std::string& t) { return phys_w(t, fo); });
    };

    const int lhEyebrow = line_h(cv, f.eyebrow, ms);
    const int lhTitle = line_h(cv, f.title, ms);
    const int lhBody = line_h(cv, f.body, ms);
    const int lhFile = line_h(cv, f.file, ms);
    const int lhHint = line_h(cv, f.hint, ms);

    m_bodyWrapped = wrap(m_data.body, f.body);
    m_causeWrapped = m_data.cause.empty() ? std::vector<std::string>() : wrap(m_data.cause, f.body);
    std::string pathLine;
    if (!m_data.filePath.empty())
        pathLine = (m_data.fileLabel.empty() ? std::string() : m_data.fileLabel + "：") + m_data.filePath;
    m_pathWrapped = pathLine.empty() ? std::vector<std::string>() : wrap(pathLine, f.file);
    m_bodyLines = static_cast<int>(m_bodyWrapped.size());
    m_causeLines = static_cast<int>(m_causeWrapped.size());
    m_pathLines = static_cast<int>(m_pathWrapped.size());

    // 按钮行：先量宽再排（宽度落在版式盒里，Hit 读同一份）。
    const int nAct = static_cast<int>(m_data.actions.size());
    std::vector<int> actW(static_cast<size_t>(std::max(0, nAct)), 0);
    for (int i = 0; i < nAct; ++i)
        actW[static_cast<size_t>(i)] = phys_w(m_data.actions[static_cast<size_t>(i)].label, f.btn) + 2 * kBtnPadX;
    int rows = 0;
    {
        int x = 0;
        for (int i = 0; i < nAct; ++i) {
            if (x > 0 && x + actW[static_cast<size_t>(i)] > m_colW) {
                ++rows;
                x = 0;
            }
            if (x == 0) ++rows;
            x += actW[static_cast<size_t>(i)] + (x > 0 ? kBtnGapX : 0);
        }
    }
    const int actH = rows > 0 ? rows * kBtnH + (rows - 1) * kBtnGapY : 0;

    // ---- 整块高度（与旧 HTML 页同序：环/眉题/标题/原因/可能原因/文件/动作/提示）----
    const int eyebrowH = m_data.eyebrow.empty() ? 0 : lhEyebrow + kGapRow;
    const int titleH = m_data.title.empty() ? 0 : lhTitle + kGapTitleBody;
    const int bodyH = m_bodyLines > 0 ? m_bodyLines * lhBody : 0;
    const int causeH = m_causeLines > 0 ? kGapRow + m_causeLines * lhBody : 0;
    const int pathH = m_pathLines > 0 ? kGapBodyPath + m_pathLines * lhFile : 0;
    const int actBlockH = actH > 0 ? kGapActions + actH : 0;
    const int hintH = m_data.hint.empty() ? 0 : kGapHint + lhHint;
    const int blockH = kRingSize + kGapRingTitle + eyebrowH + titleH + bodyH + causeH + pathH +
                       actBlockH + hintH;

    int top = static_cast<int>(std::lround((height - blockH) * 0.5 - kBottomSlack));
    top = std::clamp(top, 16, std::max(16, static_cast<int>(height * 0.4)));

    int y = top;
    m_ring = widgets::Rect(m_x0 + (m_colW - kRingSize) / 2, y, kRingSize, kRingSize);
    y += kRingSize + kGapRingTitle;

    if (!m_data.eyebrow.empty()) {
        m_eyebrow = widgets::Rect(m_x0, y, m_colW, lhEyebrow);
        y += lhEyebrow + kGapRow;
    } else {
        m_eyebrow = widgets::Rect();
    }
    if (!m_data.title.empty()) {
        m_title = widgets::Rect(m_x0, y, m_colW, lhTitle);
        y += lhTitle + kGapTitleBody;
    } else {
        m_title = widgets::Rect();
    }
    if (m_bodyLines > 0) {
        m_body = widgets::Rect(m_x0, y, m_colW, m_bodyLines * lhBody);
        y += m_bodyLines * lhBody;
    } else {
        m_body = widgets::Rect();
    }
    if (m_causeLines > 0) {
        y += kGapRow;
        m_cause = widgets::Rect(m_x0, y, m_colW, m_causeLines * lhBody);
        y += m_causeLines * lhBody;
    } else {
        m_cause = widgets::Rect();
    }
    if (m_pathLines > 0) {
        y += kGapBodyPath;
        m_path = widgets::Rect(m_x0, y, m_colW, m_pathLines * lhFile);
        y += m_pathLines * lhFile;
    } else {
        m_path = widgets::Rect();
    }

    m_actions.assign(static_cast<size_t>(std::max(0, nAct)), widgets::Rect());
    if (nAct > 0) {
        y += kGapActions;
        int rowStart = 0;
        int rowW = 0;
        auto flush_row = [&](int rowStartIdx, int rowEndIdx, int rowTop, int widthSum) {
            int x = m_x0 + (m_colW - widthSum) / 2;
            for (int i = rowStartIdx; i < rowEndIdx; ++i) {
                const int w = actW[static_cast<size_t>(i)];
                m_actions[static_cast<size_t>(i)] = widgets::Rect(x, rowTop, w, kBtnH);
                x += w + kBtnGapX;
            }
        };
        for (int i = 0; i < nAct; ++i) {
            const int w = actW[static_cast<size_t>(i)];
            if (rowW > 0 && rowW + kBtnGapX + w > m_colW) {
                flush_row(rowStart, i, y, rowW);
                y += kBtnH + kBtnGapY;
                rowStart = i;
                rowW = 0;
            }
            if (rowW > 0) rowW += kBtnGapX;
            rowW += w;
        }
        flush_row(rowStart, nAct, y, rowW);
        y += kBtnH;
    } else {
        m_actions.clear();
    }

    if (!m_data.hint.empty()) {
        y += kGapHint;
        m_hint = widgets::Rect(m_x0, y, m_colW, lhHint);
        y += lhHint;
    } else {
        m_hint = widgets::Rect();
    }

    const int naturalH = y + kBottomSlack;
    const int viewH = static_cast<int>(std::lround(static_cast<double>(height)));
    m_contentH = std::max(naturalH, viewH);
}

void Panel::Draw(draw::Canvas& cv, int dx, int dy) const
{
    const Data& d = m_data;
    const Skin s = make_skin();
    const Fonts f = make_fonts();
    const double sc = m_scale;

    auto X = [&](double v) { return static_cast<int>(std::lround(v * sc)) + dx; };
    auto Y = [&](double v) { return static_cast<int>(std::lround(v * sc)) + dy; };
    auto W = [&](double v) { return static_cast<int>(std::lround(v * sc)); };
    auto R = [&](const widgets::Rect& r) { return widgets::Rect(X(r.x), Y(r.y), W(r.width), W(r.height)); };

    auto put = [&](const std::wstring& t, const widgets::Font& fo, const widgets::Color& c,
                   const widgets::Rect& r, int align) {
        const widgets::Size m = cv.Measure(t, fo);
        int x = X(r.x);
        if (align == 1) x = X(r.x) + (W(r.width) - m.x) / 2;
        else if (align == 2) x = X(r.x + r.width) - m.x;
        cv.Text(t, x, Y(r.y) + (W(r.height) - m.y) / 2, fo, c);
    };

    // ---- 圆环 40（描边 1.5）+ `!`（错误页）----
    {
        const int cx = X(m_ring.x) + W(m_ring.width) / 2;
        const int cy = Y(m_ring.y) + W(m_ring.height) / 2;
        const double stroke = kRingStroke * sc;
        const double radius = (W(kRingSize) - W(kRingStroke)) / 2.0;
        cv.CircleStroke(cx, cy, static_cast<int>(std::lround(radius)), s.focusRing, stroke);
        if (d.kind == kPageError) {
            const std::wstring bang = widgets::to_wide("!");
            const widgets::Size bm = cv.Measure(bang, f.title);
            cv.Text(bang, cx - bm.x / 2, cy - bm.y / 2, f.title, s.focusRing);
        }
    }

    if (m_eyebrow.height > 0) put(draw::U8(d.eyebrow), f.eyebrow, s.ink3, m_eyebrow, 1);
    if (m_title.height > 0) put(draw::Ellipsize(cv, draw::U8(d.title), f.title, W(m_title.width)),
                                f.title, s.ink1, m_title, 1);
    {
        const int lh = m_bodyLines > 0 ? m_body.height / m_bodyLines : 0;
        for (int i = 0; i < m_bodyLines; ++i) {
            const widgets::Rect row(m_body.x, m_body.y + i * lh, m_body.width, lh);
            put(draw::U8(m_bodyWrapped[static_cast<size_t>(i)]), f.body, s.ink2, row, 1);
        }
    }
    {
        const int lh = m_causeLines > 0 ? m_cause.height / m_causeLines : 0;
        for (int i = 0; i < m_causeLines; ++i) {
            const widgets::Rect row(m_cause.x, m_cause.y + i * lh, m_cause.width, lh);
            put(draw::U8(m_causeWrapped[static_cast<size_t>(i)]), f.body, s.ink2, row, 1);
        }
    }
    {
        const int lh = m_pathLines > 0 ? m_path.height / m_pathLines : 0;
        for (int i = 0; i < m_pathLines; ++i) {
            const widgets::Rect row(m_path.x, m_path.y + i * lh, m_path.width, lh);
            put(draw::U8(m_pathWrapped[static_cast<size_t>(i)]), f.file, s.ink3, row, 1);
        }
    }

    // ---- 动作按钮（唯一主按钮 accent 填充；其余描边走 border_control）----
    for (int i = 0; i < static_cast<int>(m_actions.size()) && i < static_cast<int>(d.actions.size()); ++i) {
        const Action& a = d.actions[static_cast<size_t>(i)];
        const widgets::Rect box = m_actions[static_cast<size_t>(i)];
        const widgets::Rect r = R(box);
        const double radius = r.height / 2.0;
        if (a.primary) {
            cv.Round(r, radius, m_hover == i ? s.ink1 : s.accent);
            put(draw::U8(a.label), f.btn, s.onAccent, box, 1);
        } else {
            if (m_hover == i) cv.Round(r, radius, s.hover);
            cv.RoundStroke(r, radius, s.borderControl, W(1));
            put(draw::U8(a.label), f.btn, s.ink1, box, 1);
        }
        if (m_focus == i) {
            draw::FocusRing ring;
            ring.color = s.focusRing;
            ring.width = 2.0 * sc;
            ring.insetLeft = ring.insetTop = ring.insetRight = W(1);
            ring.insetBottom = 0;
            ring.radius = radius + W(1);
            draw::DrawFocusRing(cv.canvas(), r, ring);
        }
    }

    if (m_hint.height > 0) put(draw::U8(d.hint), f.hint, s.ink3, m_hint, 1);
}

int Panel::Hit(int x, int y) const
{
    if (!m_built || m_scale <= 0.0) return -1;
    const double px_ = static_cast<double>(x) / m_scale;
    const double py_ = static_cast<double>(y) / m_scale;
    for (int i = 0; i < static_cast<int>(m_actions.size()); ++i) {
        if (inside(m_actions[static_cast<size_t>(i)], px_, py_)) return i;
    }
    return -1;
}

void Panel::SetHover(int idx) { m_hover = idx; }

void Panel::SetFocus(int idx)
{
    const int n = static_cast<int>(m_data.actions.size());
    m_focus = (n <= 0 || idx < 0) ? -1 : std::clamp(idx, 0, n - 1);
}

int Panel::StepFocus(int step)
{
    const int n = static_cast<int>(m_data.actions.size());
    if (n <= 0) return -1;
    if (m_focus < 0) m_focus = step > 0 ? 0 : n - 1;
    else m_focus = ((m_focus + step) % n + n) % n;
    return m_focus;
}

void activate(int action_index)
{
    const Data& d = panel().data();
    if (action_index < 0 || action_index >= static_cast<int>(d.actions.size())) return;
    const std::string href = d.actions[static_cast<size_t>(action_index)].href;
    if (href.empty()) return;
    // 空章页的上一章/下一章：自绘页没有文档，page_delta 不适用，直接按 spine 前进/后退。
    if ((href == "sr://prev" || href == "sr://next") && ui_portable::g_host.active &&
        ui_portable::g_host.active->book) {
        const auto& spine = ui_portable::g_host.active->book->get_spine();
        const int n = static_cast<int>(spine.size());
        const int next = ui_portable::g_host.active->cur_spine + (href == "sr://next" ? 1 : -1);
        if (next >= 0 && next < n) {
            ui_portable::g_host.active->cur_spine = next;
            ui_portable::g_host.active->scroll_y = 0.0f;
            ui_portable::render_current_chapter();
        }
        return;
    }
    ui_portable::navigate_link(href);
}

} // namespace notice
