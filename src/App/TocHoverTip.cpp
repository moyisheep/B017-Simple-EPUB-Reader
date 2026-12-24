// TocHoverTip.cpp —— 目录悬浮全名提示（单行横向延伸出目录栏）。
#include "TocHoverTip.h"

#include <algorithm>

namespace {
// 提示窗左右各留 8px 内边距（用户定稿：带宽 = 完整标题实测宽 + 左右各 8px，
// 下限是目录栏行宽；不许出现文字之后的空白拖尾）。显示位置要减回去，
// 保证文字起点与行内文字对齐。
constexpr int kPadX = 8;
}

TocHoverTip::TipWindow::TipWindow()
    : widgets::Widget(nullptr, widgets::Rect(0, 0, 1, 1),
                      widgets::kBorderNone | widgets::kPopup | widgets::kTopLevel)
{
    show(false);
}

void TocHoverTip::TipWindow::on_paint(widgets::Canvas& c)
{
    c.clear(bg);
    // 只描右缘与下缘：左侧与行内文字接续、上缘贴着本行，两条线会把提示框变成卡片。
    const widgets::Size sz = client_size();
    c.set_pen(border, 1);
    c.line(sz.x - 1, 0, sz.x - 1, sz.y - 1);
    c.line(0, sz.y - 1, sz.x - 1, sz.y - 1);
    c.set_font(font);
    c.set_text_color(ink);
    const int textH = c.measure_text(L"\u4e2d").y;
    // 永远左对齐到 kPadX：band 左缘在行标题起点前 8px，于是文字与行内标题严格同 x，
    // hover 时文字不横移；行宽下限生效时右侧剩下的就是栏自身的留白，不是拖尾。
    c.draw_text(text, kPadX, (sz.y - textH) / 2);
}

TocHoverTip::~TocHoverTip()
{
    if (m_win) {
        delete m_win;
        m_win = nullptr;
    }
}

void TocHoverTip::Ensure(widgets::Widget* owner)
{
    if (m_win || !owner) return;
    m_win = new TipWindow();
}

bool TocHoverTip::Visible() const { return m_visible; }

widgets::Rect TocHoverTip::ScreenRect() const
{
    return m_win ? m_win->rect() : widgets::Rect();
}

int TocHoverTip::PadPx() const { return kPadX; }

// 墨迹宽：先用排版推进宽估一块画布，把文字画上去，再取最右的墨迹列。
// 只在 Show 时算一次（每次 hover 一次，不在绘制路径上），换来宽度口径与视觉一致。
int TocHoverTip::MeasureInkWidth(const std::wstring& text, const widgets::Font& font, int* advOut)
{
    SDL_Surface* scratch = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
    widgets::Canvas cv(scratch, 1.0);
    cv.set_font(font);
    const widgets::Size adv = cv.measure_text(text);
    const widgets::Size ink = cv.measure_ink(text);
    if (scratch) SDL_DestroySurface(scratch);
    if (advOut) *advOut = adv.x;
    if (adv.x <= 0 || adv.y <= 0) return adv.x;
    if (ink.x <= 0) return adv.x;   // 没墨迹（空串/全空白）：退回推进会
    return ink.x;
}

bool TocHoverTip::FrameShown() const { return m_win && m_win->visible(); }

void TocHoverTip::Show(widgets::Widget* owner, const std::wstring& text, const widgets::Font& font,
                       const widgets::Color& bg, const widgets::Color& border,
                       const widgets::Color& ink, const widgets::Point& anchor, int bandPx,
                       int minWidth)
{
    if (text.empty() || bandPx <= 0) return;
    m_text = text;
    m_font = font;
    // 底必须完全不透明：设计稿里覆盖层压在正文上透出底下的字，两层字摞在一起比截断更糟。
    m_bg = widgets::rgb(bg.r, bg.g, bg.b);
    m_border = widgets::rgb(border.r, border.g, border.b);
    m_ink = ink;
    m_h = bandPx;

    m_minW = minWidth;
    // 宽度 = 完整标题实测墨迹宽 + 左右各 8px；下限是目录栏行宽（短标题也不许比行短），
    // 上限是「屏宽 − 16px」：一屏装不下的标题**收口 + 尾部省略号**，绝不把结尾甩到屏幕外。
    SDL_Rect bounds{};
    const SDL_Point pt{anchor.x, anchor.y};
    const SDL_DisplayID disp = SDL_GetDisplayForPoint(&pt);
    const bool have_screen = disp != 0 && SDL_GetDisplayBounds(disp, &bounds);
    const int maxW = have_screen && bounds.w > 0 ? std::max(32, bounds.w - kPadX * 2) : 0;
    m_textW = MeasureInkWidth(text, font, &m_textAdv);
    int want = std::max(std::max(8, m_textW + kPadX * 2), minWidth);
    m_clipped = false;
    if (maxW > 0 && want > maxW) {
        // 超一屏：按字符边界截断（CJK 不能切半个字），再接省略号；宽度按截断后的墨迹收口。
        m_clipped = true;
        const std::wstring ell(1, wchar_t(0x2026));   // U+2026 省略号
        const int ellW = MeasureInkWidth(ell, font, nullptr);
        const int budget = std::max(1, maxW - kPadX * 2 - ellW);
        std::wstring cut = text;
        int lo = 1;
        int hi = static_cast<int>(cut.size());
        while (lo < hi) {   // 二分找「能放下的最长前缀」
            const int mid = (lo + hi + 1) / 2;
            if (MeasureInkWidth(cut.substr(0, static_cast<size_t>(mid)), font, nullptr) <= budget) lo = mid;
            else hi = mid - 1;
        }
        size_t n = static_cast<size_t>(lo);
        // 退到字符边界：低位代理/高低位配对处不能切断
        if (n > 1 && n < cut.size() && (cut[n] & 0xFC00) == 0xDC00) --n;
        m_text = cut.substr(0, n) + ell;
        m_textW = MeasureInkWidth(m_text, font, &m_textAdv);
        want = m_textW + kPadX * 2;
    }
    const int w = maxW > 0 ? std::min(want, maxW) : want;
    m_reqW = w;

    Ensure(owner);

    // 右端放不下就整体左移（仍是单行），左端越界就贴边。w ≤ 屏宽 − 16 时两条 clamp 一定收敛。
    int x = anchor.x - kPadX;
    int y = anchor.y;
    if (have_screen) {
        if (x + w > bounds.x + bounds.w) x = bounds.x + bounds.w - w;
        if (x < bounds.x) x = bounds.x;
        if (y + m_h > bounds.y + bounds.h) y = bounds.y + bounds.h - m_h;
        if (y < bounds.y) y = bounds.y;
    }

    m_win->text = m_text;
    m_win->font = m_font;
    m_win->bg = m_bg;
    m_win->border = m_border;
    m_win->ink = m_ink;
    m_win->set_rect(widgets::Rect(x, y, w, m_h));
    if (!m_win->visible()) m_win->show(true);
    m_win->invalidate();
    m_visible = m_win->visible();
}

void TocHoverTip::Hide()
{
    if (!m_win) return;
    if (m_win->visible()) m_win->show(false);
    m_visible = false;
}
