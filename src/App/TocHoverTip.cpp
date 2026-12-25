// TocHoverTip.cpp —— 目录悬浮全名提示（单行横向延伸出目录栏）。
#include "TocHoverTip.h"
#include "../Widgets/ScreenCoords.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

bool TocHoverTip::TipWindow::on_event(const SDL_Event& e)
{
    if (e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
        if (on_leave) on_leave();
        return false;
    }
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        if (on_dismiss) on_dismiss();
        return true;
    }
    return false;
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
    m_win->on_leave = m_onLeave;
    m_win->on_dismiss = m_onDismiss;
}

void TocHoverTip::SetCallbacks(std::function<void()> onLeave, std::function<void()> onDismiss)
{
    m_onLeave = std::move(onLeave);
    m_onDismiss = std::move(onDismiss);
    if (m_win) {
        m_win->on_leave = m_onLeave;
        m_win->on_dismiss = m_onDismiss;
    }
}

bool TocHoverTip::Visible() const { return m_visible && m_win && m_win->visible(); }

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
    widgets::Rect bounds;
    SDL_Window* owin = owner ? owner->sdl_window() : nullptr;
    const SDL_DisplayID disp = owin ? SDL_GetDisplayForWindow(owin) : SDL_GetPrimaryDisplay();
    const bool have_screen = widgets::display_bounds_dip(disp, &bounds);
    // 左缘恒固定在 anchor.x - kPadX（文字与行内逐像素对齐、绝不左移），
    // 可用宽度 = 从该左缘到屏幕右缘（留 8px）的距离。
    const int maxW = have_screen && bounds.w > 0
        ? std::max(32, (bounds.x + bounds.w - 8) - (anchor.x - kPadX)) : 0;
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
        if (y + m_h > bounds.y + bounds.h) y = bounds.y + bounds.h - m_h;
        if (y < bounds.y) y = bounds.y;
    }

    m_win->text = m_text;
    m_win->font = m_font;
    m_win->bg = m_bg;
    m_win->border = m_border;
    m_win->ink = m_ink;
    m_win->set_rect(widgets::Rect(x, y, w, m_h));
    // 先画后显：先同步画一帧，再显示窗口。否则 show 之后要等主循环下一次
    // paint_top 才画，其间窗口表面还是上一次的旧内容（复用窗）或未初始化的空帧，
    // 用户会看到「先闪一下其他内容」。
    m_win->invalidate();
    widgets::paint_now(m_win);
    if (!m_win->visible()) {
        m_win->show(true);
        // 隐藏态可能还拿不到窗口表面（paint_now 早退）：显示后立刻补画一帧。
        m_win->invalidate();
        widgets::paint_now(m_win);
    }
#ifdef _WIN32
    // 鼠标穿透：提示带直接盖在原行上，若拦截鼠标会让目录立刻收到 MOUSE_LEAVE、
    // 点击也落在提示窗上，造成闪烁/偶发不显示。穿透后鼠标始终留在目录行内。
    if (SDL_Window* sw = m_win->sdl_window()) {
        const SDL_PropertiesID props = SDL_GetWindowProperties(sw);
        HWND hwnd = props ? static_cast<HWND>(
            SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)) : nullptr;
        if (hwnd) {
            const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if (!(ex & WS_EX_TRANSPARENT)) {
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | WS_EX_TRANSPARENT | WS_EX_LAYERED);
                SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
            }
        }
    }
#endif
    m_win->invalidate();
    m_visible = m_win->visible();
}

void TocHoverTip::Hide()
{
    if (!m_win) return;
    if (m_win->visible()) m_win->show(false);
    m_visible = false;
}
