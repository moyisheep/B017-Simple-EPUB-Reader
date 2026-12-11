// ============================================================
// HtmlPanelWx.cpp —— wxPanel 外壳实现（仅 app_wx 源集）
// 落屏链路与宿主一致：Skia 离屏 RGBA → host_image::rgba_to_wx_image →
// wxImage → wxBitmap → dc.DrawBitmap（HostContract.cpp:604/759 同款）。
// ============================================================
#include "HtmlPanelWx.h"

#include "../Core/Theme.h"
#include "HostImageUtil.h"

#include <wx/bitmap.h>
#include <wx/dcclient.h>
#include <wx/event.h>
#include <wx/scrolbar.h>
#include <wx/settings.h>

#include <algorithm>

HtmlPanel::HtmlPanel(wxWindow* parent, wxWindowID id,
                     const wxPoint& pos, const wxSize& size)
    : wxPanel(parent, id, pos, size, wxTAB_TRAVERSAL | wxNO_BORDER)
{
    core_ = std::make_unique<htmlpanel::HtmlDocumentView>(1, 1);
    vscroll_ = new wxScrollBar(this, wxID_ANY, wxDefaultPosition,
                               wxDefaultSize, wxSB_VERTICAL);

    Bind(wxEVT_PAINT, &HtmlPanel::on_paint, this);
    Bind(wxEVT_SIZE, &HtmlPanel::on_size, this);
    Bind(wxEVT_MOUSEWHEEL, &HtmlPanel::on_mouse_wheel, this);
    Bind(wxEVT_LEFT_DOWN, &HtmlPanel::on_left_down, this);
    Bind(wxEVT_LEFT_UP, &HtmlPanel::on_left_up, this);
    // 悬停：派发 litehtml on_mouse_over，:hover 伪类才有机会生效
    // （此前无 MOTION 绑定，展示页的 :hover 永远不触发）。
    Bind(wxEVT_MOTION, &HtmlPanel::on_motion, this);
    Bind(wxEVT_LEAVE_WINDOW, &HtmlPanel::on_leave_window, this);

    vscroll_->Bind(wxEVT_SCROLL_TOP, &HtmlPanel::on_scroll, this);
    vscroll_->Bind(wxEVT_SCROLL_BOTTOM, &HtmlPanel::on_scroll, this);
    vscroll_->Bind(wxEVT_SCROLL_LINEUP, &HtmlPanel::on_scroll, this);
    vscroll_->Bind(wxEVT_SCROLL_LINEDOWN, &HtmlPanel::on_scroll, this);
    vscroll_->Bind(wxEVT_SCROLL_PAGEUP, &HtmlPanel::on_scroll, this);
    vscroll_->Bind(wxEVT_SCROLL_PAGEDOWN, &HtmlPanel::on_scroll, this);
    vscroll_->Bind(wxEVT_SCROLL_THUMBTRACK, &HtmlPanel::on_scroll, this);
    vscroll_->Bind(wxEVT_SCROLL_CHANGED, &HtmlPanel::on_scroll, this);

    refresh_theme();
}

void HtmlPanel::set_html(const std::string& html_utf8, const std::string& base_css)
{
    core_->set_html(html_utf8, base_css);
    core_->set_scroll_y(0);
    scroll_y_ = 0;
    sync_viewport();
    sync_scrollbar();
    rebuild_bitmap();
    Refresh(false);
}

void HtmlPanel::set_theme_variables(const htmlpanel::ThemeVars& vars)
{
    core_->set_theme_variables(vars);
    rebuild_bitmap();
    Refresh(false);
}

void HtmlPanel::refresh_theme()
{
    set_theme_variables(theme_vars_from_current());
}

void HtmlPanel::on_link_click(LinkClickHandler handler)
{
    core_->set_link_click_handler(std::move(handler));
}

void HtmlPanel::set_form_change_handler(std::function<void(const std::string&, bool)> handler)
{
    core_->set_form_change_handler(std::move(handler));
}

void HtmlPanel::on_paint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    if (!frame_.IsOk()) return;
    dc.DrawBitmap(wxBitmap(frame_), 0, 0, false);
}

void HtmlPanel::on_size(wxSizeEvent&)
{
    sync_viewport();
    sync_scrollbar();
    rebuild_bitmap();
    Refresh(false);
}

void HtmlPanel::on_mouse_wheel(wxMouseEvent& event)
{
    const int delta = event.GetWheelRotation();
    const int unit = event.GetWheelDelta();
    if (unit == 0 || delta == 0) return;
    // 每滚轮档 3 行 × 20px；负 rotation = 向下滚动。
    const int step = (delta > 0 ? -1 : 1) * static_cast<int>(std::abs(delta / unit)) * 60;
    const int next = std::clamp(scroll_y_ + step, 0, core_->max_scroll_y());
    if (next == scroll_y_) return;
    scroll_y_ = next;
    vscroll_->SetThumbPosition(scroll_y_);
    core_->set_scroll_y(scroll_y_);
    rebuild_bitmap();
    Refresh(false);
}

void HtmlPanel::on_left_down(wxMouseEvent&)
{
    SetFocus();
}

void HtmlPanel::on_left_up(wxMouseEvent& event)
{
    // 核心 hit_test 内部完成 down+up 派发（litehtml 锚点点击链）。
    const wxPoint pt = event.GetPosition();
    core_->hit_test(pt.x, pt.y);
}

void HtmlPanel::on_motion(wxMouseEvent& event)
{
    const wxPoint pt = event.GetPosition();
    // 样式变化时核心已重绘离屏帧 → 重建位图并落屏。
    if (core_->mouse_over(pt.x, pt.y)) {
        rebuild_bitmap();
        Refresh(false);
    }
}

void HtmlPanel::on_leave_window(wxMouseEvent&)
{
    // 离开面板：清除 :hover 伪类，避免悬停态残留。
    if (core_->mouse_leave()) {
        rebuild_bitmap();
        Refresh(false);
    }
}

void HtmlPanel::on_scroll(wxScrollEvent& event)
{
    const int next = std::clamp(event.GetPosition(), 0, core_->max_scroll_y());
    if (next == scroll_y_) return;
    scroll_y_ = next;
    core_->set_scroll_y(scroll_y_);
    rebuild_bitmap();
    Refresh(false);
}

void HtmlPanel::sync_scrollbar()
{
    if (!vscroll_) return;
    const int page = std::max(1, core_->viewport_height());
    const int max_scroll = core_->max_scroll_y();
    vscroll_->SetScrollbar(std::min(scroll_y_, max_scroll), page,
                           max_scroll + page, page, true);
}

void HtmlPanel::sync_viewport()
{
    const wxSize sz = GetClientSize();
    const int sb_w = wxSystemSettings::GetMetric(wxSYS_VSCROLL_X);
    const int bar = std::max(1, sb_w);
    const int content_w = std::max(1, sz.GetWidth() - bar);
    const int content_h = std::max(1, sz.GetHeight());
    vscroll_->SetSize(content_w, 0, bar, content_h);
    core_->set_viewport(content_w, content_h);
}

void HtmlPanel::rebuild_bitmap()
{
    const int w = core_->viewport_width();
    const int h = core_->viewport_height();
    const auto& px = core_->rgba();
    if (w <= 0 || h <= 0 ||
        px.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return;
    frame_ = host_image::rgba_to_wx_image(px.data(), w, h);
}

htmlpanel::ThemeVars theme_vars_from_current()
{
    const theme::ThemeTokens& t = theme::current();
    htmlpanel::ThemeVars v;
    v.bg     = htmlpanel::hex8_rgba(t.window_bg.a, t.window_bg.r, t.window_bg.g, t.window_bg.b);
    v.text   = htmlpanel::hex8_rgba(t.text_primary.a, t.text_primary.r, t.text_primary.g, t.text_primary.b);
    v.text2  = htmlpanel::hex8_rgba(t.text_secondary.a, t.text_secondary.r, t.text_secondary.g, t.text_secondary.b);
    v.accent = htmlpanel::hex8_rgba(t.accent.a, t.accent.r, t.accent.g, t.accent.b);
    v.border = htmlpanel::hex8_rgba(t.border.a, t.border.r, t.border.g, t.border.b);
    v.card   = htmlpanel::hex4f(t.content_bg.r, t.content_bg.g, t.content_bg.b, t.content_bg.a);
    v.inset  = htmlpanel::hex8_rgba(t.status_bg.a, t.status_bg.r, t.status_bg.g, t.status_bg.b);
    v.accent_soft = htmlpanel::hex8_rgba(t.accent_soft.a, t.accent_soft.r, t.accent_soft.g, t.accent_soft.b);
    v.track_bg    = htmlpanel::hex8_rgba(t.track_bg.a, t.track_bg.r, t.track_bg.g, t.track_bg.b);
    v.hover  = htmlpanel::hex8_rgba(t.hover_bg.a, t.hover_bg.r, t.hover_bg.g, t.hover_bg.b);
    return v;
}
