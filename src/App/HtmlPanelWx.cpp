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
#include <wx/font.h>
#include <wx/scrolbar.h>
#include <wx/settings.h>
#include <wx/strconv.h>
#include <wx/textctrl.h>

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
    // 键盘：CHAR_HOOK 负责普通文本插入；KEY_DOWN 负责编辑/导航键。
    // 文本控件获得焦点后，键盘会转交叠放的 wxTextCtrl（承接 IME/输入法），
    // 这几条绑定仅作面板自身聚焦时的后备。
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
    deactivate_editor();   // 文档重建后焦点控件失效：先收起原生编辑面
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
    last_vars_ = theme_vars_from_current();
    has_last_vars_ = true;
    core_->set_theme_vars(last_vars_);
    set_html(html_utf8, base_css, keep_scroll);
}

void HtmlPanel::set_theme_variables(const htmlpanel::ThemeVars& vars)
{
    last_vars_ = vars;
    has_last_vars_ = true;
    const int inner_pos = capture_inner_pos();
    core_->set_theme_variables(vars);
    restore_inner_pos(inner_pos);
    sync_scrollbar();
    rebuild_bitmap();
    Refresh(false);
    if (vscroll_) vscroll_->Refresh(false);
    restyle_editor();
    position_editor();
}

void HtmlPanel::refresh_theme()
{
    htmlpanel::ThemeVars vars = theme_vars_from_current();
    if (has_last_vars_ && vars.bg == last_vars_.bg && vars.text == last_vars_.text &&
        vars.text2 == last_vars_.text2 && vars.accent == last_vars_.accent &&
        vars.border == last_vars_.border && vars.card == last_vars_.card &&
        vars.inset == last_vars_.inset && vars.accent_soft == last_vars_.accent_soft &&
        vars.track_bg == last_vars_.track_bg && vars.hover == last_vars_.hover)
        return;
    set_theme_variables(vars);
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
    position_editor();
}

void HtmlPanel::set_text_selectable(bool on)
{
    core_->set_text_selectable(on);
}

bool HtmlPanel::select_all_text()
{
    const bool ok = core_->select_all_text();
    if (ok) { rebuild_bitmap(); Refresh(false); }
    return ok;
}

std::string HtmlPanel::selected_text() const
{
    std::string text;
    core_->selection_text(text);
    return text;
}

void HtmlPanel::on_size(wxSizeEvent&)
{
    sync_viewport();
    sync_scrollbar();
    rebuild_bitmap();
    Refresh(false);
    position_editor();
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
        position_editor();
        return;
    }
    const int next = std::clamp(scroll_y_ + step, 0, core_->max_scroll_y());
    if (next == scroll_y_) return;
    scroll_y_ = next;
    vscroll_->SetThumbPosition(scroll_y_);
    core_->set_scroll_y(scroll_y_);
    rebuild_bitmap();
    Refresh(false);
    position_editor();
}

void HtmlPanel::on_left_down(wxMouseEvent& event)
{
    SetFocus();   // wxPanel 默认不主动获焦；滚动条已不可获焦，点击后焦点稳定在本面板
    if (!core_->text_selectable()) return;
    const wxPoint pt = event.GetPosition();
    dragging_ = true;
    drag_moved_ = false;
    drag_origin_ = pt;
    if (core_->selection_begin(pt.x, pt.y)) {
        rebuild_bitmap();
        Refresh(false);
    }
}

void HtmlPanel::on_left_up(wxMouseEvent& event)
{
    SetFocus();   // 保证键盘焦点在本面板（wxPanel 默认不主动获焦）
    const wxPoint pt = event.GetPosition();
    if (dragging_) {
        const bool dragged = drag_moved_ ||
            std::abs(pt.x - drag_origin_.x) > 2 || std::abs(pt.y - drag_origin_.y) > 2;
        dragging_ = false;
        if (!dragged) {
            // 单击（无拖动）：仍是链接/控件命中，清掉按下时开出的空选区。
            core_->selection_clear();
            core_->hit_test(pt.x, pt.y);
            refresh_after_core_change();
            if (core_->has_text_focus()) activate_editor();
            else                         deactivate_editor();
        } else {
            rebuild_bitmap();
            Refresh(false);
        }
        return;
    }
    core_->hit_test(pt.x, pt.y);
    // 聚焦/勾选/光标绘制都可能改变离屏帧，统一重建位图。
    refresh_after_core_change();
    // 命中文本控件 → 把编辑面交给原生 wxTextCtrl（IME）；否则收起。
    if (core_->has_text_focus()) activate_editor();
    else                         deactivate_editor();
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

// 防御性后备：文本控件获得焦点后键盘转交 wxTextCtrl 编辑面，本回调仅在面板
// 自身聚焦时兜底，保证不丢字符。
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

    // 只读页的正文选区：未落在文本控件上时接管全选/复制。
    if (!core_->has_text_focus() && core_->text_selectable()) {
        if (ctrl && key == 'A') {
            if (core_->select_all_text()) { rebuild_bitmap(); Refresh(false); }
            return;
        }
        if (ctrl && key == 'C') {
            std::string text;
            if (core_->selection_text(text) && !text.empty() && wxTheClipboard->Open()) {
                wxTheClipboard->SetData(new wxTextDataObject(wxString::FromUTF8(text)));
                wxTheClipboard->Close();
            }
            return;
        }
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
    position_editor();
}

// ============================================================
// 原生编辑面：焦点落在 HTML 文本控件时，用 wxTextCtrl 叠放在控件矩形上，
// 承接全部键盘与输入法（通用 wxWindow 收不到原生 IME 提交，只有原生 EDIT
// 控件能承接），再与无头核心双向同步文本/光标/选区；显示仍由核心渲染，
// 配置回调仍经核心 text_change 触发。
// ============================================================

void HtmlPanel::ensure_editor()
{
    if (editor_) return;
    editor_ = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition,
                             wxDefaultSize, wxTE_PROCESS_ENTER | wxTE_PROCESS_TAB | wxNO_BORDER);
    editor_->Bind(wxEVT_TEXT, &HtmlPanel::on_editor_edit, this);
    // 光标/选区变化（方向键、Shift 扩选、鼠标点击/拖选）也回写，但不改变文本。
    editor_->Bind(wxEVT_KEY_UP,
                  [this](wxKeyEvent& e) { e.Skip(); push_editor_to_core(); });
    editor_->Bind(wxEVT_LEFT_UP,
                  [this](wxMouseEvent& e) { e.Skip(); push_editor_to_core(); });
    editor_->Bind(wxEVT_KEY_DOWN, &HtmlPanel::on_editor_key, this);
    editor_->Bind(wxEVT_KILL_FOCUS, &HtmlPanel::on_editor_kill_focus, this);
    restyle_editor();
    editor_->Hide();
}

void HtmlPanel::restyle_editor()
{
    if (!editor_) return;
    // 不可见输入承接器：仅承接键盘/IME，不参与页面呈现，配色字号无需匹配风格。
    wxFont f = editor_->GetFont();
    f.SetPixelSize(wxSize(12, 16));
    editor_->SetFont(f);
}

void HtmlPanel::position_editor()
{
    if (!editor_ || !core_) return;
    int x = 0, y = 0, w = 0, h = 0;
    if (!core_->focused_text_rect(x, y, w, h)) return;
    // 1px 宽、贴字段左缘的不可见承接器：页面仍由核心自绘，仅用原生 EDIT 接住 IME。
    editor_->SetPosition(wxPoint(x + 2, y + 2));
    editor_->SetSize(wxSize(1, std::max(8, h - 4)));
}

void HtmlPanel::sync_editor_from_core()
{
    if (!editor_) return;
    std::string text;
    int caret = 0, s0 = 0, s1 = 0;
    if (!core_->focused_text_state(text, caret, s0, s1)) return;
    const wxString val = wxString::FromUTF8(text);
    auto to_wx_index = [&](int byte_off) -> long {
        if (byte_off <= 0) return 0;
        if (byte_off >= static_cast<int>(text.size())) return static_cast<long>(val.length());
        return static_cast<long>(
            wxString::FromUTF8(text.substr(0, static_cast<size_t>(byte_off))).length());
    };
    const long ip = to_wx_index(caret);
    const long a = to_wx_index(s0);
    const long b = to_wx_index(s1);
    editor_sync_guard_ = true;
    editor_->ChangeValue(val);
    if (a != b) editor_->SetSelection(a, b);
    editor_->SetInsertionPoint(ip);
    editor_sync_guard_ = false;
}

void HtmlPanel::push_editor_to_core()
{
    if (!editor_ || editor_sync_guard_) return;
    const wxString val = editor_->GetValue();
    const std::string utf8 = val.ToStdString(wxConvUTF8);
    auto to_byte = [&](long char_idx) -> int {
        if (char_idx <= 0) return 0;
        if (char_idx >= static_cast<long>(val.length())) return static_cast<int>(utf8.size());
        return static_cast<int>(
            val.Left(static_cast<size_t>(char_idx)).ToStdString(wxConvUTF8).size());
    };
    long s0 = 0, s1 = 0;
    editor_->GetSelection(&s0, &s1);
    const int caret = to_byte(editor_->GetInsertionPoint());
    const int a = to_byte(s0);
    const int b = to_byte(s1);
    if (core_->set_focused_text_state(utf8, caret, a, b))
        refresh_after_core_change();
}

void HtmlPanel::on_editor_edit(wxCommandEvent&)
{
    push_editor_to_core();
}

void HtmlPanel::on_editor_key(wxKeyEvent& event)
{
    const int key = event.GetKeyCode();
    if (key == WXK_TAB && !event.ControlDown() && !event.AltDown()) {
        push_editor_to_core();
        const bool moved = event.ShiftDown() ? core_->focus_prev() : core_->focus_next();
        if (moved) refresh_after_core_change();
        if (core_->has_text_focus()) sync_editor_from_core();
        else                         deactivate_editor();
        return;
    }
    if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER || key == WXK_ESCAPE) {
        push_editor_to_core();
        deactivate_editor();
        return;
    }
    event.Skip();   // 其余（含 IME、方向键、选中等）交由原生编辑控件处理
}

void HtmlPanel::on_editor_kill_focus(wxFocusEvent& event)
{
    event.Skip();
    // 焦点离开编辑器（点到别处/切窗）：收起；再次点击字段会重新激活。
    CallAfter([this] {
        if (editor_ && wxWindow::FindFocus() != editor_) editor_->Hide();
    });
}

void HtmlPanel::activate_editor()
{
    ensure_editor();
    position_editor();
    sync_editor_from_core();
    editor_->Show();
    editor_->Raise();
    editor_->SetFocus();
}

void HtmlPanel::deactivate_editor()
{
    if (!editor_ || !editor_->IsShown()) return;
    editor_->Hide();
    SetFocus();   // 交还焦点给面板，后续键盘走 CHAR_HOOK/KEY_DOWN 后备路径
}

void HtmlPanel::on_motion(wxMouseEvent& event)
{
    const wxPoint pt = event.GetPosition();
    if (dragging_) {
        if (!event.LeftIsDown()) {
            dragging_ = false;
        } else {
            if (!drag_moved_ && (std::abs(pt.x - drag_origin_.x) > 2 ||
                                 std::abs(pt.y - drag_origin_.y) > 2))
                drag_moved_ = true;
            if (drag_moved_ && core_->selection_extend(pt.x, pt.y)) {
                rebuild_bitmap();
                Refresh(false);
            }
            return;
        }
    }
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
