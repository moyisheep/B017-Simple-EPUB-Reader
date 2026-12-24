// GotoBar.cpp —— Ctrl+G 快速跳转条（自绘行 + SDL3 文本输入承接）。
#include "GotoBar.h"

#include "../Core/Lang.h"
#include "../Core/Theme.h"

#include <algorithm>
#include <string>

namespace {

widgets::Color theme_colour(const ColorRGBA8& c) { return widgets::rgb(c.r, c.g, c.b, c.a); }

} // namespace

GotoBar::GotoBar(widgets::Widget* parent)
    : widgets::Widget(parent, widgets::Rect(0, 0, 0, 0), widgets::kWantChars | widgets::kBorderNone)
    , m_caretBlink([this] {
        if (visible()) invalidate();
    })
{
    m_sink.Bind(this);
    m_sink.on_change = [this] {
        m_caret = static_cast<int>(m_sink.InsertionPoint());
        if (OnChange) OnChange();
        m_caretBlink.Kick();
        invalidate();
    };
    m_sink.on_key = [this](const SDL_Event& e) {
        if (e.type != SDL_EVENT_KEY_DOWN) {
            m_caretBlink.Kick();
            return false;
        }
        switch (e.key.key) {
        case SDLK_ESCAPE:
            if (OnCancel) OnCancel();
            return true;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (OnSubmit) OnSubmit();
            return true;
        case SDLK_UP:
            MoveSelection(-1);
            return true;
        case SDLK_DOWN:
            MoveSelection(+1);
            return true;
        case SDLK_TAB:
            return true;   // 不把焦点交给别处：Esc 才关
        default:
            break;
        }
        m_caretBlink.Kick();
        return false;
    };
}

bool GotoBar::on_event(const SDL_Event& e)
{
    switch (e.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        if (e.button.button != SDL_BUTTON_LEFT) return false;
        const widgets::Point p(static_cast<int>(e.button.x) - rect().x,
                               static_cast<int>(e.button.y) - rect().y);
        const int row = HitRow(p);
        if (row >= 0) {
            SelectRow(row);
            if (OnActivate) OnActivate(row);
        } else {
            FocusInput();
        }
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        const widgets::Point p(static_cast<int>(e.motion.x) - rect().x,
                               static_cast<int>(e.motion.y) - rect().y);
        const int row = HitRow(p);
        if (row != m_hover) {
            m_hover = row;
            invalidate();
        }
        return false;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (m_hover != -1) {
            m_hover = -1;
            invalidate();
        }
        return false;
    case SDL_EVENT_WINDOW_RESIZED:
        Relayout();
        return false;
    default:
        return false;
    }
}

int GotoBar::Em() const { return 15; }   // v8：正文 15px 档

int GotoBar::PadX() const { return std::max(10, static_cast<int>(Em() * 0.8 + 0.5)); }

int GotoBar::InputH() const { return std::max(30, Em() * 2); }

int GotoBar::RowH() const { return std::max(26, static_cast<int>(Em() * 1.87 + 0.5)); }

void GotoBar::SetRows(std::vector<Row> rows, const std::string& emptyHint)
{
    m_rows = std::move(rows);
    m_emptyHint = emptyHint;
    m_sel = m_rows.empty() ? -1 : 0;
    m_hover = -1;
    Relayout();
    invalidate();
}

void GotoBar::Relayout()
{
    const int hintRows = m_rows.empty() ? (m_emptyHint.empty() ? 0 : 1) : static_cast<int>(m_rows.size());
    const int h = InputH() + 1 + hintRows * RowH() + (hintRows > 0 ? static_cast<int>(Em() * 0.5) : 0);
    const widgets::Size par = parent() ? parent()->client_size() : client_size();
    const int w = std::min(std::max(320, static_cast<int>(Em() * 26)), std::max(240, par.x - 24));
    set_rect(widgets::Rect(static_cast<int>((par.x - w) / 2),
                           std::max(8, static_cast<int>(Em() * 0.8)), w, h));
    m_sink.ShowAt(widgets::Rect(2, 2, 1, 1));
}

void GotoBar::SelectRow(int row)
{
    if (row < 0 || row >= static_cast<int>(m_rows.size())) return;
    m_sel = row;
    invalidate();
}

void GotoBar::MoveSelection(int delta)
{
    if (m_rows.empty()) return;
    m_sel = std::clamp(m_sel + delta, 0, static_cast<int>(m_rows.size()) - 1);
    invalidate();
}

std::string GotoBar::Input() const { return widgets::to_utf8(m_sink.Value()); }

void GotoBar::SetInput(const std::string& utf8)
{
    m_sink.SetValue(widgets::to_wide(utf8));
    m_caret = static_cast<int>(m_sink.InsertionPoint());
    m_caretBlink.Kick();
    invalidate();
}

void GotoBar::FocusInput()
{
    m_sink.Focus();
    m_caretBlink.SetActive(true);
    invalidate();
}

bool GotoBar::InputFocused() const { return m_sink.IsFocused(); }

int GotoBar::HitRow(const widgets::Point& p) const
{
    const int top = InputH() + 1;
    if (p.y < top || m_rows.empty()) return -1;
    const int row = (p.y - top) / RowH();
    return row >= 0 && row < static_cast<int>(m_rows.size()) ? row : -1;
}

void GotoBar::DrawInputRow(widgets::Canvas& c, const widgets::Rect& area)
{
    const theme::ThemeTokens& t = theme::current();
    widgets::Font f;
    f.px = Em();
    c.set_font(f);
    const int charH = c.measure_text(L"\u4e2d").y;
    c.set_text_color(theme_colour(t.text_primary));
    std::wstring shown = m_sink.Value();
    if (shown.empty()) {   // 空输入时把格式提示当占位符显示（输入框一直有焦点，不能让这一行空着）
        c.set_text_color(theme_colour(t.text_secondary));
        shown = widgets::to_wide(std::string(lang::tr("ui.goto.hint")));
    }
    const int pad = PadX();
    const int cy = area.y + (area.height - charH) / 2;
    c.draw_text(shown, pad, cy);
    if (InputFocused() && m_caretBlink.Visible()) {
        const std::wstring val = m_sink.Value();
        const int caret = std::clamp(m_caret, 0, static_cast<int>(val.size()));
        const int cx = pad + c.measure_text(val.substr(0, static_cast<size_t>(caret))).x;
        c.set_pen(theme_colour(t.accent), 1);
        c.line(cx, cy, cx, cy + charH);
    }
}

void GotoBar::on_paint(widgets::Canvas& c)
{
    const theme::ThemeTokens& t = theme::current();
    const widgets::Size sz = client_size();
    c.clear(theme_colour(t.find_popup_bg));
    // 输入行与候选行之间一条 hairline（与目录分组行同一套分隔口径）。
    const int inputH = InputH();
    c.set_pen(theme_colour(t.border), 1);
    c.line(0, inputH, sz.x, inputH);
    DrawInputRow(c, widgets::Rect(0, 0, sz.x, inputH));

    const int pad = PadX();
    widgets::Font primary;
    primary.px = Em();
    widgets::Font secondary = primary;
    secondary.px = std::max(10, static_cast<int>(Em() * 0.93 + 0.5));

    if (m_rows.empty()) {
        if (!m_emptyHint.empty()) {
            c.set_font(secondary);
            c.set_text_color(theme_colour(t.text_secondary));
            const int h2 = c.measure_text(L"\u4e2d").y;
            c.draw_text(widgets::to_wide(m_emptyHint), pad, inputH + 1 + (RowH() - h2) / 2);
        }
        return;
    }

    const int rowH = RowH();
    for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
        const int y = inputH + 1 + i * rowH;
        if (y >= sz.y) break;
        const bool sel = i == m_sel;
        const bool hot = !sel && i == m_hover;
        if (sel) {
            c.set_brush(theme_colour(t.accent_soft));
            c.fill_rect(widgets::Rect(0, y, sz.x, rowH));
        } else if (hot) {
            c.set_brush(theme_colour(t.hover_bg));
            c.fill_rect(widgets::Rect(0, y, sz.x, rowH));
        }
        // 左边界恒定：主行与次行都从同一个 pad 起，次行接在主行之后。
        c.set_font(primary);
        c.set_text_color(theme_colour(t.text_primary));
        const std::wstring label = widgets::to_wide(m_rows[static_cast<size_t>(i)].label);
        const int charH = c.measure_text(L"\u4e2d").y;
        const int cy = y + (rowH - charH) / 2;
        c.draw_text(label, pad, cy);
        int x = pad + c.measure_text(label).x + static_cast<int>(Em() * 0.6);
        if (!m_rows[static_cast<size_t>(i)].hint.empty()) {
            c.set_font(secondary);
            c.set_text_color(theme_colour(t.text_secondary));
            c.draw_text(widgets::to_wide(m_rows[static_cast<size_t>(i)].hint), x, cy);
        }
    }
}
