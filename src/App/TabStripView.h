// TabStripView.height —— 自绘标签条（SDL3 原生控件）。
//
// 口径：单行分段标签，激活 = 主文字加粗 + 2px accent 底部脊；悬停 = hover_bg；
// 每个标签右侧 × 关闭热点（仅多标签时出现）；底部 1px hairline；溢出时水平
// 裁剪并保证激活标签可见。颜色全取 theme::current()；零平台特定 API。
#pragma once

#include "../Widgets/Widgets.h"

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "../Core/Theme.h"
#include "Draw.h"
#include "WidgetState.h"

class TabStripView : public widgets::Widget {
public:
    std::function<void(int)> OnSelect;                                  // 点击标签
    std::function<void(int)> OnClose;                                   // 点击 ×
    std::function<void(int, const widgets::Point&)> OnContextMenu;      // 右键（屏幕坐标）

    explicit TabStripView(widgets::Widget* parent)
        : widgets::Widget(parent, widgets::Rect(0, 0, 0, 34),
                          widgets::kBorderNone | widgets::kWantChars)
    {
    }

    void SetTabs(std::vector<std::wstring> titles, int active)
    {
        m_titles = std::move(titles);
        m_active = active;
        m_scroll = 0;
        {
            widgets::Canvas& c = scratch_canvas();
            c.set_font(base_font());
            LayoutTabs(c);
        }
        EnsureActiveVisible();
        invalidate();
    }

    int Active() const { return m_active; }
    int HitTab(const widgets::Point& p) const
    {
        for (int i = 0; i < static_cast<int>(m_rects.size()); ++i)
            if (m_rects[static_cast<size_t>(i)].contains(p)) return i;
        return -1;
    }

    void on_paint(widgets::Canvas& c) override;
    bool on_event(const SDL_Event& e) override;

private:
    static widgets::Color col(const ColorRGBA8& v) { return widgets::rgb(v.r, v.g, v.b, v.a); }

    widgets::Font base_font() const;
    widgets::Canvas& scratch_canvas() const;

    int CloseZoneW() const { return 20; }
    int TabPadX() const { return 12; }
    int MaxTabW() const { return 220; }

    void LayoutTabs(widgets::Canvas& c)
    {
        m_rects.assign(m_titles.size(), widgets::Rect());
        int x = 8 - m_scroll;
        for (size_t i = 0; i < m_titles.size(); ++i) {
            const int textW = c.measure_text(m_titles[i]).x;
            int w = std::max(96, textW + TabPadX() * 2);
            w = std::min(MaxTabW(), w + (m_titles.size() > 1 ? CloseZoneW() : 0));
            m_rects[i] = widgets::Rect(x, 0, w, std::max(1, client_size().y - 1));
            x += w + 4;
        }
    }

    void EnsureActiveVisible()
    {
        if (m_active < 0 || m_rects.empty()) return;
        const int viewW = client_size().x;
        const widgets::Rect& r = m_rects[static_cast<size_t>(m_active)];
        if (r.x - m_scroll < 0) m_scroll = r.x;
        else if (r.x - m_scroll + r.width > viewW) m_scroll = r.x + r.width - viewW;
        if (m_scroll < 0) m_scroll = 0;
    }

    void OnDown(const widgets::Point& p);
    void OnUp();
    void OnRight(const widgets::Point& p);
    void OnMotion(const widgets::Point& p);

    std::vector<std::wstring> m_titles;
    mutable std::vector<widgets::Rect> m_rects;
    int m_active = -1;
    int m_hover = -1;
    int m_pressed = -1;
    bool m_hoverClose = false;
    int m_scroll = 0;
};
