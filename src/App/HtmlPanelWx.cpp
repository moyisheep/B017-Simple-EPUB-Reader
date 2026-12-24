// ============================================================
// HtmlPanelWx.cpp —— widgets 外壳实现（仅 app_wx 源集）
// 落屏链路：Skia 离屏 RGBA → host_image::rgba_to_image → widgets::Bitmap →
// Canvas::draw_bitmap。
// ============================================================
#include "HtmlPanelWx.h"

#include "../Core/Theme.h"
#include "HostImageUtil.h"
#include "ScrollBar.h"

#include <algorithm>
#include <string>

HtmlPanel::HtmlPanel(widgets::Widget* parent, widgets::Rect geom)
    : widgets::Widget(parent, geom, widgets::kBorderNone | widgets::kWantChars)
{
    core_ = std::make_unique<htmlpanel::HtmlDocumentView>(1, 1);
    vscroll_ = new ScrollBar(this, widgets::Rect(0, 0, 12, 0));
    vscroll_->on_scroll = [this](ScrollEvent, int pos) { on_scroll(pos); };
    refresh_theme();
}

void HtmlPanel::set_html(const std::string& html_utf8, const std::string& base_css, bool keep_scroll)
{
    deactivate_editor();   // 文档重建后焦点控件失效：先收起编辑承接器
    const int inner_pos = keep_scroll ? capture_inner_pos() : 0;
    if (!keep_scroll) {
        scroll_y_ = 0;
        core_->reset_scroll();
    }
    sync_viewport();
    core_->set_html(html_utf8, base_css);
    if (keep_scroll) {
        scroll_y_ = core_->scroll_y();
        restore_inner_pos(inner_pos);
    }
    sync_scrollbar();
    rebuild_bitmap();
    invalidate();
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
    invalidate();
    if (vscroll_) vscroll_->invalidate();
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

void HtmlPanel::on_paint(widgets::Canvas& c)
{
    if (!frame_bitmap_.ok()) return;
    c.draw_bitmap(frame_bitmap_, 0, 0);
}

void HtmlPanel::scroll_to(int y)
{
    const int next = std::clamp(y, 0, core_->max_scroll_y());
    if (next == scroll_y_) return;
    scroll_y_ = next;
    core_->set_scroll_y(next);
    sync_scrollbar();
    rebuild_bitmap();
    invalidate();
    position_editor();
}

void HtmlPanel::set_text_selectable(bool on)
{
    core_->set_text_selectable(on);
}

bool HtmlPanel::select_all_text()
{
    const bool ok = core_->select_all_text();
    if (ok) { rebuild_bitmap(); invalidate(); }
    return ok;
}

std::string HtmlPanel::selected_text() const
{
    std::string text;
    core_->selection_text(text);
    return text;
}

void HtmlPanel::on_size()
{
    sync_viewport();
    sync_scrollbar();
    rebuild_bitmap();
    invalidate();
    position_editor();
}

void HtmlPanel::on_mouse_wheel(const SDL_Event& e)
{
    const float dy = e.wheel.y;
    if (dy == 0.0f) return;
    const float mx = e.wheel.mouse_x - rect().x;
    const float my = e.wheel.mouse_y - rect().y;
    // 每滚轮档 3 行 × 20px；正 y = 向上滚动。
    const int step = (dy > 0.0f ? -1 : 1) * std::max(1, static_cast<int>(std::lround(std::fabs(dy)))) * 60;
    if (core_->scroll_content(static_cast<int>(mx), static_cast<int>(my), step) != 0) {
        sync_scrollbar();
        rebuild_bitmap();
        invalidate();
        position_editor();
        return;
    }
    const int next = std::clamp(scroll_y_ + step, 0, core_->max_scroll_y());
    if (next == scroll_y_) return;
    scroll_y_ = next;
    vscroll_->SetThumbPosition(scroll_y_);
    core_->set_scroll_y(scroll_y_);
    rebuild_bitmap();
    invalidate();
    position_editor();
}

void HtmlPanel::on_left_down(const widgets::Point& pt)
{
    set_focus();
    if (!core_->text_selectable()) return;
    dragging_ = true;
    drag_moved_ = false;
    drag_origin_ = pt;
    if (core_->selection_begin(pt.x, pt.y)) {
        rebuild_bitmap();
        invalidate();
    }
}

void HtmlPanel::on_left_up(const widgets::Point& pt)
{
    set_focus();
    if (dragging_) {
        const bool dragged = drag_moved_ || std::abs(pt.x - drag_origin_.x) > 2 ||
                             std::abs(pt.y - drag_origin_.y) > 2;
        dragging_ = false;
        if (!dragged) {
            core_->selection_clear();
            core_->hit_test(pt.x, pt.y);
            refresh_after_core_change();
            if (core_->has_text_focus()) activate_editor();
            else                         deactivate_editor();
        } else {
            rebuild_bitmap();
            invalidate();
        }
        return;
    }
    core_->hit_test(pt.x, pt.y);
    refresh_after_core_change();
    if (core_->has_text_focus()) activate_editor();
    else                         deactivate_editor();
}

void HtmlPanel::on_text_input(const SDL_Event& e)
{
    if (!core_->has_text_focus()) return;
    if (!e.text.text || !*e.text.text) return;
    const std::string utf8(e.text.text);
    if (core_->insert_text(utf8)) refresh_after_core_change();
}

void HtmlPanel::on_key_down(const SDL_Event& e)
{
    const SDL_Keycode key = e.key.key;
    const bool ctrl = (e.key.mod & SDL_KMOD_CTRL) != 0;
    const bool shift = (e.key.mod & SDL_KMOD_SHIFT) != 0;
    const bool alt = (e.key.mod & SDL_KMOD_ALT) != 0;

    if (key == SDLK_TAB && !ctrl && !alt) {
        const bool moved = shift ? core_->focus_prev() : core_->focus_next();
        if (moved) refresh_after_core_change();
        return;
    }

    if (!core_->has_text_focus() && core_->text_selectable()) {
        if (ctrl && key == SDLK_A) {
            if (core_->select_all_text()) { rebuild_bitmap(); invalidate(); }
            return;
        }
        if (ctrl && key == SDLK_C) {
            std::string text;
            if (core_->selection_text(text) && !text.empty()) {
                SDL_SetClipboardText(text.c_str());
            }
            return;
        }
    }

    if (!core_->has_text_focus()) return;

    bool changed = false;
    if (ctrl) {
        switch (key) {
        case SDLK_A: changed = core_->select_all(); break;
        case SDLK_C: clipboard_copy(false); return;
        case SDLK_X: clipboard_copy(true); return;
        case SDLK_V: clipboard_paste(); return;
        default: return;
        }
    } else {
        switch (key) {
        case SDLK_BACKSPACE: changed = core_->backspace(); break;
        case SDLK_DELETE:    changed = core_->delete_forward(); break;
        case SDLK_LEFT:      changed = core_->move_caret(-1, shift); break;
        case SDLK_RIGHT:     changed = core_->move_caret(1, shift); break;
        case SDLK_HOME:      changed = core_->move_caret_edge(false, shift); break;
        case SDLK_END:       changed = core_->move_caret_edge(true, shift); break;
        case SDLK_RETURN:    return;
        case SDLK_KP_0: case SDLK_KP_1: case SDLK_KP_2: case SDLK_KP_3:
        case SDLK_KP_4: case SDLK_KP_5: case SDLK_KP_6: case SDLK_KP_7:
        case SDLK_KP_8: case SDLK_KP_9:
            if (!shift && !alt) {
                const char digit = static_cast<char>('0' + (key - SDLK_KP_0));
                if (core_->insert_text(std::string(1, digit))) refresh_after_core_change();
            }
            return;
        default:
            return;
        }
    }
    if (changed) refresh_after_core_change();
}

void HtmlPanel::clipboard_copy(bool cut)
{
    std::string sel;
    if (!core_->selected_text(sel)) return;
    SDL_SetClipboardText(sel.c_str());
    if (cut && core_->delete_selection()) refresh_after_core_change();
}

void HtmlPanel::clipboard_paste()
{
    std::string text;
    if (char* raw = SDL_GetClipboardText()) {
        text = raw;
        SDL_free(raw);
    }
    if (!text.empty() && core_->insert_text(text)) refresh_after_core_change();
}

void HtmlPanel::refresh_after_core_change()
{
    scroll_y_ = core_->scroll_y();
    sync_scrollbar();
    rebuild_bitmap();
    invalidate();
    position_editor();
}

// ============================================================
// 原生编辑承接器：焦点落在 HTML 文本控件时，用 draw::TextSink（底层 widgets::TextInput）
// 承接全部键盘与输入法，再与无头核心双向同步文本/光标/选区。
// ============================================================

void HtmlPanel::ensure_editor()
{
    if (editor_) return;
    editor_ = new draw::TextSink();
    editor_->on_change = [this] { push_editor_to_core(); };
    editor_->on_key = [this](const SDL_Event& e) { return on_editor_key(e); };
    editor_->Bind(this);
    restyle_editor();
    editor_->Hide();
}

void HtmlPanel::restyle_editor()
{
    if (!editor_) return;
    editor_->Style(widgets::Color{0, 0, 0, 255}, widgets::Color{0, 0, 0, 255}, draw::FontPx(12));
}

void HtmlPanel::position_editor()
{
    if (!editor_ || !core_) return;
    int x = 0, y = 0, w = 0, h = 0;
    if (!core_->focused_text_rect(x, y, w, h)) return;
    editor_->ShowAt(widgets::Rect(x + 2, y + 2, 1, std::max(8, h - 4)));
}

void HtmlPanel::sync_editor_from_core()
{
    if (!editor_) return;
    std::string text;
    int caret = 0, s0 = 0, s1 = 0;
    if (!core_->focused_text_state(text, caret, s0, s1)) return;
    const std::wstring val = widgets::to_wide(text);
    auto to_index = [&](int byte_off) -> long {
        if (byte_off <= 0) return 0;
        if (byte_off >= static_cast<int>(text.size())) return static_cast<long>(val.size());
        return static_cast<long>(widgets::to_wide(text.substr(0, static_cast<size_t>(byte_off))).size());
    };
    const long ip = to_index(caret);
    const long a = to_index(s0);
    const long b = to_index(s1);
    editor_sync_guard_ = true;
    editor_->SetValue(val);
    if (a != b) editor_->SetSelection(a, b);
    editor_->SetInsertion(ip);
    editor_sync_guard_ = false;
}

void HtmlPanel::push_editor_to_core()
{
    if (!editor_ || editor_sync_guard_) return;
    const std::wstring val = editor_->Value();
    const std::string utf8 = widgets::to_utf8(val);
    auto to_byte = [&](long char_idx) -> int {
        if (char_idx <= 0) return 0;
        if (char_idx >= static_cast<long>(val.size())) return static_cast<int>(utf8.size());
        return static_cast<int>(widgets::to_utf8(val.substr(0, static_cast<size_t>(char_idx))).size());
    };
    const int caret = to_byte(editor_->InsertionPoint());
    const int a = to_byte(editor_->SelFrom());
    const int b = to_byte(editor_->SelTo());
    if (core_->set_focused_text_state(utf8, caret, a, b)) refresh_after_core_change();
}

bool HtmlPanel::on_editor_key(const SDL_Event& e)
{
    if (e.type != SDL_EVENT_KEY_DOWN) return false;
    const SDL_Keycode key = e.key.key;
    const bool ctrl = (e.key.mod & SDL_KMOD_CTRL) != 0;
    const bool alt = (e.key.mod & SDL_KMOD_ALT) != 0;
    if (key == SDLK_TAB && !ctrl && !alt) {
        push_editor_to_core();
        const bool moved = (e.key.mod & SDL_KMOD_SHIFT) ? core_->focus_prev() : core_->focus_next();
        if (moved) refresh_after_core_change();
        if (core_->has_text_focus()) sync_editor_from_core();
        else                         deactivate_editor();
        return true;
    }
    if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE) {
        push_editor_to_core();
        deactivate_editor();
        return true;
    }
    return false;
}

void HtmlPanel::activate_editor()
{
    ensure_editor();
    position_editor();
    sync_editor_from_core();
    editor_->Focus();
}

void HtmlPanel::deactivate_editor()
{
    if (!editor_) return;
    editor_->Hide();
    set_focus();
}

void HtmlPanel::on_motion(const SDL_Event& e)
{
    const widgets::Point pt(static_cast<int>(e.motion.x) - rect().x,
                            static_cast<int>(e.motion.y) - rect().y);
    if (dragging_) {
        if ((e.motion.state & SDL_BUTTON_LMASK) == 0) {
            dragging_ = false;
        } else {
            if (!drag_moved_ && (std::abs(pt.x - drag_origin_.x) > 2 ||
                                 std::abs(pt.y - drag_origin_.y) > 2))
                drag_moved_ = true;
            if (drag_moved_ && core_->selection_extend(pt.x, pt.y)) {
                rebuild_bitmap();
                invalidate();
            }
            return;
        }
    }
    if (core_->mouse_over(pt.x, pt.y)) {
        rebuild_bitmap();
        invalidate();
    }
}

void HtmlPanel::on_leave_window()
{
    if (core_->mouse_leave()) {
        rebuild_bitmap();
        invalidate();
    }
}

void HtmlPanel::on_scroll(int next)
{
    if (inner_mode_) {
        const widgets::Point pt = content_probe_point();
        if (core_->set_content_scroll(pt.x, pt.y, next)) {
            sync_scrollbar();
            rebuild_bitmap();
            invalidate();
        }
        return;
    }
    const int clamped = std::clamp(next, 0, core_->max_scroll_y());
    if (clamped == scroll_y_) return;
    scroll_y_ = clamped;
    core_->set_scroll_y(scroll_y_);
    rebuild_bitmap();
    invalidate();
}

widgets::Point HtmlPanel::content_probe_point() const
{
    const widgets::Size sz = client_size();
    return widgets::Point(std::max(1, sz.x / 2), std::max(1, sz.y / 2));
}

int HtmlPanel::capture_inner_pos() const
{
    int pos = 0, max = 0, by = 0, bh = 0;
    const widgets::Point pt = content_probe_point();
    if (!core_->content_scroll_state(pt.x, pt.y, pos, max, by, bh)) return 0;
    return pos;
}

void HtmlPanel::restore_inner_pos(int pos)
{
    if (pos <= 0) return;
    const widgets::Point pt = content_probe_point();
    core_->set_content_scroll(pt.x, pt.y, pos);
}

void HtmlPanel::sync_scrollbar()
{
    if (!vscroll_) return;
    const widgets::Size sz = client_size();
    const int w = std::max(1, sz.x);
    const int h = std::max(1, sz.y);
    const int bar = 12;

    int pos = 0, max = 0, by = 0, bh = 0;
    const widgets::Point pt = content_probe_point();
    const bool inner = core_->content_scroll_state(pt.x, pt.y, pos, max, by, bh) && max > 0;
    inner_mode_ = inner;

    if (inner) {
        const int top = std::clamp(by - core_->scroll_y(), 0, std::max(0, h - 1));
        const int box_h = std::clamp(bh, 1, std::max(1, h - top));
        vscroll_->set_rect(widgets::Rect(w - bar, top, bar, box_h));
        vscroll_->SetScrollbar(pos, box_h, max + box_h, box_h);
    } else {
        vscroll_->set_rect(widgets::Rect(w - bar, 0, bar, h));
        const int page = std::max(1, core_->viewport_height());
        const int max_scroll = core_->max_scroll_y();
        vscroll_->SetScrollbar(std::min(scroll_y_, max_scroll), page, max_scroll + page, page);
    }
}

void HtmlPanel::sync_viewport()
{
    const widgets::Size sz = client_size();
    const int bar = 12;
    const int content_w = std::max(1, sz.x);
    const int content_h = std::max(1, sz.y);
    vscroll_->set_rect(widgets::Rect(content_w - bar, 0, bar, content_h));
    core_->set_viewport(content_w, content_h);
}

void HtmlPanel::rebuild_bitmap()
{
    const int w = core_->viewport_width();
    const int h = core_->viewport_height();
    const auto& px = core_->rgba();
    if (w <= 0 || h <= 0 ||
        px.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return;
    frame_bitmap_ = widgets::Bitmap(host_image::rgba_to_image(px.data(), w, h));
}

bool HtmlPanel::on_event(const SDL_Event& e)
{
    switch (e.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT) {
            on_left_down(widgets::Point(static_cast<int>(e.button.x) - rect().x,
                                        static_cast<int>(e.button.y) - rect().y));
            return true;
        }
        return false;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT) {
            on_left_up(widgets::Point(static_cast<int>(e.button.x) - rect().x,
                                      static_cast<int>(e.button.y) - rect().y));
            return true;
        }
        return false;
    case SDL_EVENT_MOUSE_MOTION:
        on_motion(e);
        return false;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        on_leave_window();
        return false;
    case SDL_EVENT_MOUSE_WHEEL:
        on_mouse_wheel(e);
        return true;
    case SDL_EVENT_WINDOW_RESIZED:
        on_size();
        return false;
    case SDL_EVENT_TEXT_INPUT:
        on_text_input(e);
        return true;
    case SDL_EVENT_KEY_DOWN:
        on_key_down(e);
        return true;
    default:
        return false;
    }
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
