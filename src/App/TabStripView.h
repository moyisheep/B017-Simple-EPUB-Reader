// TabStripView.h —— 自绘标签条（静墨 UI：替代 wxNotebook 原生页签）。
//
// 口径：单行分段标签，激活 = 主文字加粗 + 2px accent 底部脊；悬停 = hover_bg；
// 每个标签右侧 × 关闭热点（仅多标签时出现）；底部 1px hairline；溢出时水平
// 裁剪并保证激活标签可见。颜色全取 theme::current()；零平台特定 API。
#pragma once

#include <wx/wx.h>
#include <wx/dcbuffer.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "../Core/Theme.h"
#include "WidgetState.h"

class TabStripView : public wxPanel {
public:
    std::function<void(int)> OnSelect;                              // 点击标签
    std::function<void(int)> OnClose;                               // 点击 ×
    std::function<void(int, const wxPoint&)> OnContextMenu;         // 右键（屏幕坐标）

    explicit TabStripView(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                  wxBORDER_NONE | wxWANTS_CHARS)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(wxSize(-1, FromDIP(34)));
        Bind(wxEVT_PAINT, &TabStripView::OnPaint, this);
        Bind(wxEVT_LEFT_DOWN, &TabStripView::OnDown, this);
        Bind(wxEVT_RIGHT_DOWN, &TabStripView::OnRight, this);
        Bind(wxEVT_MOTION, &TabStripView::OnMotion, this);
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) {
            m_hover = -1;
            m_hoverClose = false;
            Refresh(false);
        });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { Refresh(false); e.Skip(); });
    }

    void SetTabs(std::vector<wxString> titles, int active)
    {
        m_titles = std::move(titles);
        m_active = active;
        m_scroll = 0;
        {
            wxClientDC dc(this);
            dc.SetFont(GetFont());
            LayoutTabs(dc);
        }
        EnsureActiveVisible();
        Refresh(false);
    }

    int Active() const { return m_active; }
    int HitTab(const wxPoint& p) const
    {
        for (int i = 0; i < static_cast<int>(m_rects.size()); ++i)
            if (m_rects[static_cast<size_t>(i)].Contains(p)) return i;
        return -1;
    }

private:
    template <typename C>
    static wxColour col(const C& c) { return wxColour(c.r, c.g, c.b, c.a); }

    int CloseZoneW() const { return FromDIP(20); }
    int TabPadX() const { return FromDIP(12); }
    int MaxTabW() const { return FromDIP(220); }

    void LayoutTabs(wxDC& dc)
    {
        m_rects.assign(m_titles.size(), wxRect());
        int x = FromDIP(8) - m_scroll;
        for (size_t i = 0; i < m_titles.size(); ++i) {
            const int textW = dc.GetTextExtent(m_titles[i]).x;
            int w = std::min(MaxTabW(), textW + TabPadX() * 2);
            if (m_titles.size() > 1) w += CloseZoneW();
            m_rects[i] = wxRect(x, 0, w,
                std::max(1, GetClientSize().GetHeight() - 1));
            x += w + FromDIP(2);
        }
    }

    void EnsureActiveVisible()
    {
        if (m_active < 0 || m_rects.empty()) return;
        const int viewW = GetClientSize().GetWidth();
        const wxRect& r = m_rects[static_cast<size_t>(m_active)];
        if (r.x - m_scroll < 0) m_scroll = r.x;
        else if (r.x - m_scroll + r.width > viewW)
            m_scroll = r.x + r.width - viewW;
        if (m_scroll < 0) m_scroll = 0;
    }

    void OnPaint(wxPaintEvent&)
    {
        wxAutoBufferedPaintDC dc(this);
        const theme::ThemeTokens& tk = theme::current();
        const wxSize sz = GetClientSize();
        dc.SetBackground(wxBrush(col(tk.window_bg)));
        dc.Clear();

        wxFont base = GetFont();
        wxFont bold = base;
        bold.MakeBold();

        dc.SetFont(base);
        LayoutTabs(dc);

        const int textH = dc.GetCharHeight();
        for (int i = 0; i < static_cast<int>(m_titles.size()); ++i) {
            wxRect r = m_rects[static_cast<size_t>(i)];
            if (r.GetRight() < 0 || r.x > sz.x) continue;
            const bool active = i == m_active;
            const bool hover = i == m_hover;

            // 状态一律走 §12.1 的矩阵：选中(selected)与指针态正交，按下优先于悬停。
            ui_state::WidgetState st = ui_state::WidgetState::normal;
            if (i == m_pressed) st = ui_state::WidgetState::pressed;
            else if (hover) st = ui_state::WidgetState::hover;
            const ui_state::WidgetStyle sty =
                ui_state::style_for(st, ui_state::WidgetRole::tab, tk, active);

            if (active) {
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(col(tk.accent_soft)));
                dc.DrawRectangle(r.x, 0, r.width, r.height);
                dc.SetBrush(wxBrush(col(tk.accent)));
                dc.DrawRectangle(r.x, r.height - 2, r.width, 2);
            } else if (st == ui_state::WidgetState::pressed ||
                       st == ui_state::WidgetState::hover) {
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(col(sty.fill)));
                dc.DrawRectangle(r.x, 0, r.width, r.height);
            }

            dc.SetClippingRegion(r);
            dc.SetFont(active ? bold : base);
            dc.SetTextForeground(col(active ? tk.text_primary : sty.text));
            int closeW = m_titles.size() > 1 ? CloseZoneW() : 0;
            const wxString label = wxControlBase::Ellipsize(
                m_titles[static_cast<size_t>(i)], dc, wxELLIPSIZE_END,
                std::max(10, r.width - TabPadX() * 2 - closeW));
            dc.DrawText(label, r.x + TabPadX(), (r.height - textH) / 2);

            if (closeW > 0) {
                const int cx = r.x + r.width - TabPadX() - closeW / 2;
                const int cy = r.height / 2;
                dc.SetPen(wxPen(col(hover && m_hoverClose ? tk.text_primary
                                                         : tk.text_secondary), 1));
                const int arm = FromDIP(3);
                dc.DrawLine(cx - arm, cy - arm, cx + arm, cy + arm);
                dc.DrawLine(cx - arm, cy + arm, cx + arm, cy - arm);
            }
            dc.DestroyClippingRegion();
        }

        dc.SetPen(wxPen(col(tk.border), 1));
        dc.DrawLine(0, sz.y - 1, sz.x, sz.y - 1);
    }

    void OnDown(wxMouseEvent& e)
    {
        const wxPoint p = e.GetPosition();
        const int tab = HitTab(p);
        m_pressed = tab;
        Refresh(false);
        if (tab < 0) return;
        const wxRect& r = m_rects[static_cast<size_t>(tab)];
        const bool onClose = m_titles.size() > 1 &&
            p.x >= r.GetRight() - TabPadX() - CloseZoneW() + 4;
        if (onClose) {
            if (OnClose) OnClose(tab);
            return;
        }
        if (OnSelect) OnSelect(tab);
    }

    void OnUp(wxMouseEvent& e)
    {
        if (m_pressed >= 0) {
            m_pressed = -1;
            Refresh(false);
        }
        e.Skip();
    }

    void OnRight(wxMouseEvent& e)
    {
        const int tab = HitTab(e.GetPosition());
        if (OnContextMenu) OnContextMenu(tab, ClientToScreen(e.GetPosition()));
    }

    void OnMotion(wxMouseEvent& e)
    {
        const wxPoint p = e.GetPosition();
        const int tab = HitTab(p);
        bool onClose = false;
        if (tab >= 0 && m_titles.size() > 1) {
            const wxRect& r = m_rects[static_cast<size_t>(tab)];
            onClose = p.x >= r.GetRight() - TabPadX() - CloseZoneW() + 4;
        }
        if (m_pressed >= 0 && tab != m_pressed) {
            m_pressed = -1;
            Refresh(false);
        }
        if (tab != m_hover || onClose != m_hoverClose) {
            m_hover = tab;
            m_hoverClose = onClose;
            Refresh(false);
        }
        e.Skip();
    }

    std::vector<wxString> m_titles;
    mutable std::vector<wxRect> m_rects;
    int m_active = -1;
    int m_hover = -1;
    int m_pressed = -1;
    bool m_hoverClose = false;
    int m_scroll = 0;
};
