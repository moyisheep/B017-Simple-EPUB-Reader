// FootnotePopup.cpp — 见 FootnotePopup.height。
#include "FootnotePopup.h"

#include "ChromeMetrics.h"
#include "HtmlPanelWx.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Platform/DebugLog.h"

#include "../Widgets/Widgets.h"
#include "../Widgets/ScreenCoords.h"

#include <algorithm>
#include <string>

namespace {

// 「跳转到注释原文」入口的伪 scheme：由浮层拦下，不交给正文导航。
const char* const kJumpScheme = "sr-footnote-jump:";

class NotePopup;

NotePopup* g_popup = nullptr;

class NotePopup final : public widgets::Widget {
public:
    NotePopup(const std::string& html, int width, std::function<void()> jump_on)
        : widgets::Widget(nullptr, widgets::Rect(0, 0, width, 200),
                          widgets::kBorderNone | widgets::kPopup | widgets::kTopLevel)
        , jump_on_(std::move(jump_on))
    {
        panel_ = new HtmlPanel(this, widgets::Rect(1, 1, width - 2, 198));
        panel_->set_theme_variables(theme_vars_from_current());
        panel_->set_text_selectable(true);
        panel_->on_link_click([this](const std::string& href) {
            if (href.rfind(kJumpScheme, 0) == 0) jump_ = true;
            Dismiss();
        });
        panel_->set_html(html);
        // 按内容高度收敛窗口（上限 420，超出由面板内部滚动）。
        const int height = std::clamp(static_cast<int>(panel_->core().content_height()) + 2, 60, 420);
        set_size(width, height);
        panel_->set_rect(widgets::Rect(1, 1, width - 2, height - 2));
        panel_->core().set_viewport(width - 2, height - 2);
    }

    void Popup(widgets::Widget* focus)
    {
        prev_focus_ = focus ? focus : widgets::Widget::focus_widget();
        show(true);
        if (panel_) panel_->set_focus();
    }

    ~NotePopup() override
    {
        if (g_popup == this) g_popup = nullptr;
        // ~Widget 不删子控件：面板连同它的 litehtml 文档在这里显式释放。
        delete panel_;
        panel_ = nullptr;
    }

    void Dismiss()
    {
        if (dismissed_) return;
        dismissed_ = true;
        if (g_popup == this) g_popup = nullptr;
        show(false);
        widgets::Widget* back = prev_focus_;
        prev_focus_ = nullptr;
        if (back && back != panel_ && widgets::Widget::focus_widget() == panel_) back->set_focus();
        // 与 CloseChain 同理：Dismiss 可能来自 litehtml 链接回调或 ESC 事件栈，延后析构。
        // 此前每次打开脚注都 new 一个顶层窗+HtmlPanel 而从不 delete。
        widgets::App::instance().post([this] { delete this; });
        if (jump_ && jump_on_) {
            auto cb = jump_on_;
            jump_on_ = nullptr;
            // 链接点击回调跑在 litehtml on_mouse 调用栈里，跳转会同步重建文档；
            // 延后到事件循环，确保回到 litehtml 前旧文档还活着。
            widgets::App::instance().post([cb] { cb(); });
        }
    }

    void on_paint(widgets::Canvas& c) override
    {
        const theme::ThemeTokens& tk = theme::current();
        const widgets::Size sz = client_size();
        c.set_pen(widgets::rgb(tk.border.r, tk.border.g, tk.border.b), 1);
        c.set_brush(widgets::rgb(tk.window_bg.r, tk.window_bg.g, tk.window_bg.b));
        c.fill_round(widgets::Rect(0, 0, sz.x, sz.y), chrome_metrics::popup_corner_dip);
        c.stroke_round(widgets::Rect(0, 0, sz.x, sz.y), chrome_metrics::popup_corner_dip);
    }

    bool on_event(const SDL_Event& e) override
    {
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) {
            Dismiss();
            return true;
        }
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            // 点浮层外部关闭（弹层不自动消失，这里按原生弹层语义补上）。
            const int mx = static_cast<int>(e.button.x);
            const int my = static_cast<int>(e.button.y);
            if (mx < 0 || my < 0 || mx >= client_size().width || my >= client_size().height) {
                Dismiss();
                return true;
            }
        }
        return false;
    }

    HtmlPanel* panel() const { return panel_; }

private:
    HtmlPanel*             panel_ = nullptr;
    std::function<void()>  jump_on_;
    widgets::Widget*       prev_focus_ = nullptr;
    bool                   jump_ = false;
    bool                   dismissed_ = false;
};

std::string escape_text(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

std::string build_document(const std::string& note_html_utf8, bool with_jump) {
    const char* title = lang::tr_or("popup.footnote", "注释");
    const char* jump = lang::tr_or("popup.footnote.jump", "跳转到注释原文");
    std::string html;
    html.reserve(note_html_utf8.size() + 900);
    html += "<html><head><meta charset=\"utf-8\"><style>";
    html += "html,body{margin:0}";
    html += "body{padding:10px 12px 12px;background:var(--sr-bg);color:var(--sr-text);";
    html += "font-size:15px;line-height:1.65}";
    html += ".fn-head{padding-bottom:6px;margin-bottom:8px;border-bottom:1px solid var(--sr-border)}";
    html += ".fn-title{font-size:13px;color:var(--sr-text2)}";
    html += ".fn-jump{float:right;font-size:12px;color:var(--sr-accent);text-decoration:none}";
    html += ".fn-body p{margin:0 0 0.55em}";
    html += ".fn-body a{color:inherit;text-decoration:none}";
    html += "</style></head><body><div class=\"fn-head\"><span class=\"fn-title\">";
    html += escape_text(title);
    html += "</span>";
    if (with_jump) {
        html += "<a class=\"fn-jump\" href=\"";
        html += kJumpScheme;
        html += "\">";
        html += escape_text(jump);
        html += "</a>";
    }
    html += "</div><div class=\"fn-body\">";
    html += note_html_utf8;
    html += "</div></body></html>";
    return html;
}

} // namespace

namespace footnoteui {

bool show(const std::string& note_html_utf8, int screen_x, int screen_y,
          std::function<void()> jump_on, void* parent_host) {
    close();
    widgets::Widget* parent = static_cast<widgets::Widget*>(parent_host);
    if (!parent) parent = widgets::Widget::focus_widget();
    if (!parent || note_html_utf8.empty()) return false;

    const std::string wrapper = build_document(note_html_utf8, static_cast<bool>(jump_on));

    int width = 440;
    int px = screen_x + 12;
    int py = screen_y + 16;
    widgets::Rect work(0, 0, 1280, 800);
    SDL_Window* pwin = parent->sdl_window();
    const SDL_DisplayID disp = pwin ? SDL_GetDisplayForWindow(pwin) : SDL_GetPrimaryDisplay();
    const bool have_work = widgets::display_usable_bounds_dip(disp, &work);
    if (have_work) width = std::clamp(width, 240, std::max(240, work.w - 40));

    auto* popup = new NotePopup(wrapper, width, std::move(jump_on));
    const widgets::Size size = popup->client_size();
    if (have_work) {
        px = std::clamp(px, work.x + 4, work.x + work.w - size.x - 4);
        py = std::clamp(py, work.y + 4, work.y + work.h - size.y - 4);
    }
    popup->set_position(px, py);
    g_popup = popup;
    plat::debug_log("[footnote] popup shown " + std::to_string(note_html_utf8.size()) + " bytes");
    popup->Popup(parent);
    return true;
}

void close() {
    if (!g_popup) return;
    NotePopup* popup = g_popup;
    g_popup = nullptr;
    popup->Dismiss();
}

bool visible() { return g_popup != nullptr; }

void* popup_window() { return g_popup; }

bool popup_png(const std::string& utf8_path) {
    if (!g_popup || !g_popup->panel()) return false;
    return g_popup->panel()->core().save_png(utf8_path);
}

bool popup_text(std::string& out) {
    out.clear();
    if (!g_popup || !g_popup->panel()) return false;
    std::string all;
    if (g_popup->panel()->select_all_text()) all = g_popup->panel()->selected_text();
    g_popup->panel()->core().selection_clear();
    out = all;
    return !out.empty();
}

bool popup_select_all(std::string& out) {
    out.clear();
    if (!g_popup || !g_popup->panel()) return false;
    if (!g_popup->panel()->select_all_text()) return false;
    out = g_popup->panel()->selected_text();
    return !out.empty();
}

bool popup_drag_select(int x1, int y1, int x2, int y2, std::string& out) {
    out.clear();
    if (!g_popup || !g_popup->panel()) return false;
    auto& core = g_popup->panel()->core();
    if (!core.selection_begin(x1, y1)) return false;
    if (!core.selection_extend(x2, y2)) return false;
    core.selection_text(out);
    g_popup->panel()->invalidate();
    return !out.empty();
}

bool popup_metrics(int& width, int& height, int& screen_x, int& screen_y) {
    if (!g_popup || !g_popup->panel()) return false;
    const widgets::Size size = g_popup->panel()->client_size();
    const widgets::Rect r = g_popup->rect();
    width = size.x;
    height = size.y;
    screen_x = r.x;
    screen_y = r.y;
    return width > 0 && height > 0;
}

bool popup_has_focus() {
    return g_popup && g_popup->panel() && widgets::Widget::focus_widget() == g_popup->panel();
}

bool popup_jump() {
    if (!g_popup || !g_popup->panel()) return false;
    return g_popup->panel()->core().click_href(kJumpScheme);
}

} // namespace footnoteui
