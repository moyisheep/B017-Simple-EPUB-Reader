// ============================================================
// HtmlPanelWx.cpp —— wxPanel 外壳实现（仅 app_wx 源集）
// 落屏链路与宿主一致：Skia 离屏 RGBA → host_image::rgba_to_wx_image →
// wxImage → wxBitmap → dc.DrawBitmap（HostContract.cpp:604/759 同款）。
// ============================================================
#include "HtmlPanelWx.h"

#include "../Core/Theme.h"
#include "HostImageUtil.h"
#include "UiScrollBar.h"

#include <wx/bitmap.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dcclient.h>
#include <wx/event.h>
#include <wx/scrolbar.h>
#include <wx/settings.h>

#include <algorithm>
#include <string>

HtmlPanel::HtmlPanel(wxWindow* parent, wxWindowID id,
                     const wxPoint& pos, const wxSize& size)
    : wxPanel(parent, id, pos, size, wxTAB_TRAVERSAL | wxNO_BORDER | wxWANTS_CHARS)
{
    core_ = std::make_unique<htmlpanel::HtmlDocumentView>(1, 1);
    vscroll_ = new UiScrollBar(this, wxID_ANY, wxDefaultPosition,
                               wxDefaultSize, wxSB_VERTICAL);

    Bind(wxEVT_PAINT, &HtmlPanel::on_paint, this);
    Bind(wxEVT_SIZE, &HtmlPanel::on_size, this);
    Bind(wxEVT_MOUSEWHEEL, &HtmlPanel::on_mouse_wheel, this);
    Bind(wxEVT_LEFT_DOWN, &HtmlPanel::on_left_down, this);
    Bind(wxEVT_LEFT_UP, &HtmlPanel::on_left_up, this);
    // 键盘：CHAR_HOOK 负责普通文本插入，CHAR 负责 IME 提交字符，
    // KEY_DOWN 负责编辑/导航键。
    Bind(wxEVT_CHAR_HOOK, &HtmlPanel::on_char_hook, this);
    Bind(wxEVT_CHAR, &HtmlPanel::on_char, this);
    Bind(wxEVT_KEY_DOWN, &HtmlPanel::on_key_down, this);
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

void HtmlPanel::set_html(const std::string& html_utf8, const std::string& base_css, bool keep_scroll)
{
    const int inner_pos = keep_scroll ? capture_inner_pos() : 0;
    if (!keep_scroll) {
        scroll_y_ = 0;
        core_->reset_scroll();          // 静默归零（不产生废弃帧）
    }
    // 先同步视口再排版：首帧（核心无文档）只记录尺寸，不产生一次废弃重排；
    // 尺寸未变时 set_viewport 直接返回，等价于零成本。
    sync_viewport();
    core_->set_html(html_utf8, base_css);   // 全程只渲染这一帧
    if (keep_scroll) {
        scroll_y_ = core_->scroll_y();   // 核心按旧位置 clamp 后的值回填
        restore_inner_pos(inner_pos);    // 文档重建后内滚动容器归零，回填旧位置
    }
    sync_scrollbar();
    rebuild_bitmap();
    Refresh(false);
}

void HtmlPanel::set_html_with_theme(const std::string& html_utf8, const std::string& base_css,
                                    bool keep_scroll)
{
    core_->set_theme_vars(theme_vars_from_current());
    set_html(html_utf8, base_css, keep_scroll);
}

void HtmlPanel::set_theme_variables(const htmlpanel::ThemeVars& vars)
{
    const int inner_pos = capture_inner_pos();
    core_->set_theme_variables(vars);
    restore_inner_pos(inner_pos);
    sync_scrollbar();
    rebuild_bitmap();
    Refresh(false);
    if (vscroll_) vscroll_->Refresh(false);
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

void HtmlPanel::set_text_change_handler(std::function<void(const std::string&, const std::string&)> handler)
{
    core_->set_text_change_handler(std::move(handler));
}

void HtmlPanel::on_paint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    if (!frame_bitmap_.IsOk()) return;
    dc.DrawBitmap(frame_bitmap_, 0, 0, false);
}

void HtmlPanel::scroll_to(int y)
{
    const int next = std::clamp(y, 0, core_->max_scroll_y());
    if (next == scroll_y_) return;
    scroll_y_ = next;
    core_->set_scroll_y(next);
    sync_scrollbar();
    rebuild_bitmap();
    Refresh(false);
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
    const wxPoint pt = event.GetPosition();
    // 文档内滚动容器优先（导航固定 + 内容滚动）；到边界后回退整页滚动。
    if (core_->scroll_content(pt.x, pt.y, step) != 0) {
        sync_scrollbar();
        rebuild_bitmap();
        Refresh(false);
        return;
    }
    const int next = std::clamp(scroll_y_ + step, 0, core_->max_scroll_y());
    if (next == scroll_y_) return;
    scroll_y_ = next;
    vscroll_->SetThumbPosition(scroll_y_);
    core_->set_scroll_y(scroll_y_);
    rebuild_bitmap();
    Refresh(false);
}

void HtmlPanel::on_left_down(wxMouseEvent& event)
{
    SetFocus();   // wxPanel 默认不主动获焦；滚动条已不可获焦，点击后焦点稳定在本面板
}

void HtmlPanel::on_left_up(wxMouseEvent& event)
{
    // 核心 hit_test 内部完成 down+up 派发（litehtml 锚点点击链 + 控件聚焦），
    // 并在末尾重绘一帧（焦点/caret/勾选态变化落到离屏目标）。
    SetFocus();   // 保证键盘焦点在本面板（wxPanel 默认不主动获焦）
    const wxPoint pt = event.GetPosition();
    core_->hit_test(pt.x, pt.y);
    // 聚焦/勾选/光标绘制都可能改变离屏帧，统一重建位图。
    refresh_after_core_change();
}

// 文本插入：CHAR_HOOK 事件在 KEY_DOWN 之后触发，携带 Unicode 字符。
// 控制字符（Tab/Enter/退格）由 KEY_DOWN 处理，这里忽略以免重复。
void HtmlPanel::on_char_hook(wxKeyEvent& event)
{
    if (!core_->has_text_focus()) { event.Skip(); return; }
    const wxUniChar ch = event.GetUnicodeKey();
    if (ch == WXK_NONE || ch < 32 || ch == 127) { event.Skip(); return; }
    // 代理区间（U+10000 以上的高位单元）不单独插入，避免产生非法 UTF-8。
    const unsigned long cp = static_cast<unsigned long>(ch.GetValue());
    if (cp >= 0xD800 && cp <= 0xDFFF) { event.Skip(); return; }

    wxString s(ch);
    const std::string utf8 = s.ToStdString(wxConvUTF8);
    if (core_->insert_text(utf8)) refresh_after_core_change();
    // 不 Skip：字符已被消费
}

// IME 提交字符：Windows 上输入法提交的字符走 WM_CHAR → wxEVT_CHAR，
// 不经过 CHAR_HOOK 管线。此处理器负责接收 IME 提交的 Unicode 字符。
void HtmlPanel::on_char(wxKeyEvent& event)
{
    if (!core_->has_text_focus()) { event.Skip(); return; }
    const wxUniChar ch = event.GetUnicodeKey();
    if (ch == WXK_NONE || ch < 32 || ch == 127) { event.Skip(); return; }
    const unsigned long cp = static_cast<unsigned long>(ch.GetValue());
    if (cp >= 0xD800 && cp <= 0xDFFF) { event.Skip(); return; }

    wxString s(ch);
    const std::string utf8 = s.ToStdString(wxConvUTF8);
    if (core_->insert_text(utf8)) refresh_after_core_change();
}

void HtmlPanel::on_key_down(wxKeyEvent& event)
{
    const int key = event.GetKeyCode();
    const bool ctrl = event.ControlDown();
    const bool shift = event.ShiftDown();
    const bool alt = event.AltDown();

    // Tab/Shift+Tab：焦点在可聚焦元素间移动（无条件吞掉，避免逃出面板）。
    if (key == WXK_TAB && !ctrl && !alt) {
        const bool moved = shift ? core_->focus_prev() : core_->focus_next();
        if (moved) refresh_after_core_change();
        return;
    }

    if (!core_->has_text_focus()) { 
        event.Skip(); 
        return; 
    }

    bool changed = false;
    if (ctrl) {
        switch (key) {
            case 'A': changed = core_->select_all(); break;
            case 'C': clipboard_copy(false); return;
            case 'X': clipboard_copy(true); return;
            case 'V': clipboard_paste(); return;
            default: 
                event.Skip(); 
                return;
        }
    } else {
        switch (key) {
            case WXK_BACK:   changed = core_->backspace(); break;
            case WXK_DELETE: changed = core_->delete_forward(); break;
            case WXK_LEFT:   changed = core_->move_caret(-1, shift); break;
            case WXK_RIGHT:  changed = core_->move_caret(1, shift); break;
            case WXK_HOME:   changed = core_->move_caret_edge(false, shift); break;
            case WXK_END:    changed = core_->move_caret_edge(true, shift); break;
            case WXK_RETURN: return;   // 吞掉：设置页无 form 提交语义
            // 小键盘数字键：NumLock 开启时应输入数字，但 wxWidgets 对小键盘的 CHAR_HOOK
            // 支持不稳定，直接在 KEY_DOWN 处理（与主键盘数字等效）。
            case WXK_NUMPAD0: case WXK_NUMPAD1: case WXK_NUMPAD2: case WXK_NUMPAD3:
            case WXK_NUMPAD4: case WXK_NUMPAD5: case WXK_NUMPAD6: case WXK_NUMPAD7:
            case WXK_NUMPAD8: case WXK_NUMPAD9:
                if (!shift && !alt) {
                    const char digit = '0' + (key - WXK_NUMPAD0);
                    const std::string utf8(1, digit);
                    if (core_->insert_text(utf8)) refresh_after_core_change();
                    return;
                }
                event.Skip();
                return;
            default: 
                // 字符键：不在此处理，交给 CHAR_HOOK（携带正确的 Unicode/IME 字符）
                // 必须 Skip()，否则 wxWidgets 不生成后续 CHAR_HOOK/CHAR 事件
                event.Skip(); 
                return;
        }
    }
    if (changed) refresh_after_core_change();
}

void HtmlPanel::clipboard_copy(bool cut)
{
    std::string sel;
    if (!core_->selected_text(sel)) return;
    if (wxTheClipboard->Open()) {
        wxTheClipboard->SetData(new wxTextDataObject(wxString::FromUTF8(sel)));
        wxTheClipboard->Close();
    }
    if (cut && core_->delete_selection()) refresh_after_core_change();
}

void HtmlPanel::clipboard_paste()
{
    std::string text;
    if (wxTheClipboard->Open()) {
        if (wxTheClipboard->IsSupported(wxDF_UNICODETEXT)) {
            wxTextDataObject data;
            if (wxTheClipboard->GetData(data))
                text = data.GetText().ToStdString(wxConvUTF8);
        }
        wxTheClipboard->Close();
    }
    if (!text.empty() && core_->insert_text(text)) refresh_after_core_change();
}

void HtmlPanel::refresh_after_core_change()
{
    // 焦点滚动可能改变核心滚动位置，先回读再同步滚动条。
    scroll_y_ = core_->scroll_y();
    sync_scrollbar();
    rebuild_bitmap();
    Refresh(false);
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
    const int next = event.GetPosition();
    if (inner_mode_) {
        const wxPoint pt = content_probe_point();
        if (core_->set_content_scroll(pt.x, pt.y, next)) {
            sync_scrollbar();
            rebuild_bitmap();
            Refresh(false);
        }
        return;
    }
    const int clamped = std::clamp(next, 0, core_->max_scroll_y());
    if (clamped == scroll_y_) return;
    scroll_y_ = clamped;
    core_->set_scroll_y(scroll_y_);
    rebuild_bitmap();
    Refresh(false);
}

wxPoint HtmlPanel::content_probe_point() const
{
    // 取客户区中心：设置/统计页的 .sr-page 是 max-width:720px 居中布局，
    // 靠右边缘的点在宽窗口下会落到页面元素之外，命中不到内滚动容器；
    // 无内滚动容器的页面（关于/错误页）自然回退外层滚动。
    const wxSize sz = GetClientSize();
    return wxPoint(std::max(1, sz.GetWidth() / 2), std::max(1, sz.GetHeight() / 2));
}

int HtmlPanel::capture_inner_pos() const
{
    int pos = 0, max = 0, by = 0, bh = 0;
    const wxPoint pt = content_probe_point();
    if (!core_->content_scroll_state(pt.x, pt.y, pos, max, by, bh)) return 0;
    return pos;
}

void HtmlPanel::restore_inner_pos(int pos)
{
    if (pos <= 0) return;
    const wxPoint pt = content_probe_point();
    core_->set_content_scroll(pt.x, pt.y, pos);
}

void HtmlPanel::sync_scrollbar()
{
    if (!vscroll_) return;
    const wxSize sz = GetClientSize();
    const int w = std::max(1, sz.GetWidth());
    const int h = std::max(1, sz.GetHeight());
    const int bar = std::max(8, wxSystemSettings::GetMetric(wxSYS_VSCROLL_X));

    int pos = 0, max = 0, by = 0, bh = 0;
    const wxPoint pt = content_probe_point();
    const bool inner = core_->content_scroll_state(pt.x, pt.y, pos, max, by, bh) && max > 0;
    inner_mode_ = inner;

    if (inner) {
        const int top = std::clamp(by - core_->scroll_y(), 0, std::max(0, h - 1));
        const int box_h = std::clamp(bh, 1, std::max(1, h - top));
        vscroll_->SetSize(w - bar, top, bar, box_h);
        vscroll_->SetScrollbar(pos, box_h, max + box_h, box_h);
    } else {
        vscroll_->SetSize(w - bar, 0, bar, h);
        const int page = std::max(1, core_->viewport_height());
        const int max_scroll = core_->max_scroll_y();
        vscroll_->SetScrollbar(std::min(scroll_y_, max_scroll), page,
                               max_scroll + page, page);
    }
}

void HtmlPanel::sync_viewport()
{
    const wxSize sz = GetClientSize();
    const int bar = std::max(8, wxSystemSettings::GetMetric(wxSYS_VSCROLL_X));
    const int content_w = std::max(1, sz.GetWidth());
    const int content_h = std::max(1, sz.GetHeight());
    // 滚动条为叠加式（自绘细条覆盖在页面右侧留白上），不挤占排版宽度。
    vscroll_->SetSize(content_w - bar, 0, bar, content_h);
    core_->set_viewport(content_w, content_h);
}

void HtmlPanel::rebuild_bitmap()
{
    const int w = core_->viewport_width();
    const int h = core_->viewport_height();
    const auto& px = core_->rgba();
    if (w <= 0 || h <= 0 ||
        px.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return;
    // 一次转换到位图并缓存：on_paint 不再每帧从 wxImage 构造 wxBitmap（整帧深拷贝）。
    frame_bitmap_ = wxBitmap(host_image::rgba_to_wx_image(px.data(), w, h));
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
