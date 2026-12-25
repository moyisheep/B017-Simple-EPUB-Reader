// TabStripView.cpp —— 自绘标签条（见 TabStripView.height）。
#include "TabStripView.h"
#include "../Widgets/ScreenCoords.h"

namespace {

struct Scratch {
    SDL_Surface* surface = nullptr;
    widgets::Canvas* canvas = nullptr;
    Scratch()
    {
        surface = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
        canvas = new widgets::Canvas(surface, 1.0);
    }
    ~Scratch()
    {
        delete canvas;
        if (surface) SDL_DestroySurface(surface);
    }
};

} // namespace

widgets::Font TabStripView::base_font() const
{
    widgets::Font f;
    f.px = 12;
    return f;
}

widgets::Canvas& TabStripView::scratch_canvas() const
{
    return draw::ScratchCanvas();   // 与目录栏共用同一份离屏草稿画布
}

void TabStripView::on_paint(widgets::Canvas& c)
{
    const theme::ThemeTokens& tk = theme::current();
    const widgets::Size sz = client_size();
    c.clear(col(tk.window_bg));

    widgets::Font base = base_font();
    widgets::Font bold = base;
    bold.weight = 700;

    c.set_font(base);
    LayoutTabs(c);

    const int textH = c.measure_text(L"\u4e2d").y;
    for (int i = 0; i < static_cast<int>(m_titles.size()); ++i) {
        widgets::Rect r = m_rects[static_cast<size_t>(i)];
        if (r.x + r.width < 0 || r.x > sz.x) continue;
        const bool active = i == m_active;
        const bool hover = i == m_hover;

        // 状态一律走 §12.1 的矩阵：选中(selected)与指针态正交，按下优先于悬停。
        ui_state::WidgetState st = ui_state::WidgetState::normal;
        if (i == m_pressed) st = ui_state::WidgetState::pressed;
        else if (hover) st = ui_state::WidgetState::hover;
        const ui_state::WidgetStyle sty =
            ui_state::style_for(st, ui_state::WidgetRole::tab, tk, active);

        const widgets::Rect pill(r.x + 3, 4, std::max(0, r.width - 6), std::max(0, sz.y - 11));
        if (active) {
            c.set_brush(col(tk.bg_elevated));
            c.fill_round(pill, 6);
            c.set_pen(col(tk.border), 1);
            c.stroke_round(pill, 6);
            const int indW = std::min(pill.width - 12, 28);
            if (indW > 4) {
                c.set_brush(col(tk.accent));
                c.fill_round(widgets::Rect(pill.x + (pill.width - indW) / 2, sz.y - 4, indW, 2), 1);
            }
        } else if (st == ui_state::WidgetState::pressed || st == ui_state::WidgetState::hover) {
            c.set_brush(col(st == ui_state::WidgetState::pressed ? tk.bg_row_active : tk.hover_bg));
            c.fill_round(pill, 6);
        }

        c.set_clip(r);
        c.set_font(active ? bold : base);
        c.set_text_color(col(active ? tk.text_primary : tk.text_secondary));
        int closeW = m_titles.size() > 1 ? CloseZoneW() : 0;
        const std::wstring label = draw::Ellipsize(
            c, m_titles[static_cast<size_t>(i)], std::max(10, r.width - TabPadX() * 2 - closeW));
        c.draw_text(label, r.x + TabPadX(), pill.y + (pill.height - textH) / 2);

        if (closeW > 0) {
            const int cx = r.x + r.width - TabPadX() - closeW / 2;
            const int cy = pill.y + pill.height / 2;
            if (hover && m_hoverClose) {
                c.set_brush(col(tk.bg_row_active));
                c.fill_round(widgets::Rect(cx - 8, cy - 8, 16, 16), 8);
            }
            c.set_pen(col(hover && m_hoverClose ? tk.text_primary : tk.text_secondary), 1);
            const int arm = 3;
            c.line(cx - arm, cy - arm, cx + arm, cy + arm);
            c.line(cx - arm, cy + arm, cx + arm, cy - arm);
        }
        c.clear_clip();
    }

    c.set_pen(col(tk.border), 1);
    c.line(0, sz.y - 1, sz.x, sz.y - 1);
}

bool TabStripView::on_event(const SDL_Event& e)
{
    switch (e.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        const widgets::Point p(static_cast<int>(e.button.x),
                               static_cast<int>(e.button.y));
        if (e.button.button == SDL_BUTTON_LEFT) OnDown(p);
        else if (e.button.button == SDL_BUTTON_RIGHT) OnRight(p);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT) OnUp();
        return true;
    case SDL_EVENT_MOUSE_MOTION: {
        const widgets::Point p(static_cast<int>(e.motion.x),
                               static_cast<int>(e.motion.y));
        OnMotion(p);
        return false;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        m_hover = -1;
        m_hoverClose = false;
        invalidate();
        return false;
    case SDL_EVENT_WINDOW_RESIZED:
        invalidate();
        return false;
    default:
        return false;
    }
}

void TabStripView::OnDown(const widgets::Point& p)
{
    const int tab = HitTab(p);
    m_pressed = tab;
    invalidate();
    if (tab < 0) return;
    const widgets::Rect& r = m_rects[static_cast<size_t>(tab)];
    const bool onClose = m_titles.size() > 1 && p.x >= r.x + r.width - TabPadX() - CloseZoneW() + 4;
    if (onClose) {
        if (OnClose) OnClose(tab);
        return;
    }
    if (OnSelect) OnSelect(tab);
}

void TabStripView::OnUp()
{
    if (m_pressed >= 0) {
        m_pressed = -1;
        invalidate();
    }
}

void TabStripView::OnRight(const widgets::Point& p)
{
    const int tab = HitTab(p);
    if (OnContextMenu) {
        widgets::Point screen(p);
        for (widgets::Widget* q = this; q && q->parent(); q = q->parent()) {
            screen.x += q->rect().x;
            screen.y += q->rect().y;
        }
        if (SDL_Window* w = sdl_window()) {
            const widgets::Point wp = widgets::window_position_dip(w);
            screen.x += wp.x;
            screen.y += wp.y;
        }
        OnContextMenu(tab, screen);
    }
}

void TabStripView::OnMotion(const widgets::Point& p)
{
    const int tab = HitTab(p);
    bool onClose = false;
    if (tab >= 0 && m_titles.size() > 1) {
        const widgets::Rect& r = m_rects[static_cast<size_t>(tab)];
        onClose = p.x >= r.x + r.width - TabPadX() - CloseZoneW() + 4;
    }
    if (m_pressed >= 0 && tab != m_pressed) {
        m_pressed = -1;
        invalidate();
    }
    if (tab != m_hover || onClose != m_hoverClose) {
        m_hover = tab;
        m_hoverClose = onClose;
        invalidate();
    }
}
