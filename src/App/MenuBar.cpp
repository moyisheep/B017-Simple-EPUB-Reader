// MenuBar.cpp —— 自绘菜单栏与主题化下拉弹层（见 MenuBar.height）。
//
// 布局口径（DIP，spec §13 顶栏 / §9 下拉）：顶栏高 28、左内边距 6、项内 10；
// 下拉项高 30、容器内边距 12/6、图标列 16、快捷键列固定 60 右对齐（条目标签以反斜杠 t
// 分隔快捷键文本）、圆角 8。绘制元素（勾、单选点、子菜单箭头）全部矢量，不依赖符号字体。
#include "MenuBar.h"
#include "ChromeMetrics.h"
#include "Draw.h"

#include "../Core/Theme.h"
#include "../Platform/Platform.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#endif

namespace {

void apply_popup_region(SDL_Window* win, int radiusPx, int clientW, int& lastW, int& lastH)
{
#ifdef _WIN32
    if (!win) return;
    SDL_Surface* surf = SDL_GetWindowSurface(win);
    if (!surf || surf->w <= 0 || surf->h <= 0 || clientW <= 0) return;
    if (lastW == surf->w && lastH == surf->h) return;
    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd) return;
    const int r = std::max(1, static_cast<int>(std::lround(
        static_cast<double>(radiusPx) * surf->w / std::max(1, clientW))));
    HRGN rgn = CreateRoundRectRgn(0, 0, surf->w + 1, surf->h + 1, r * 2, r * 2);
    if (SetWindowRgn(hwnd, rgn, TRUE)) { lastW = surf->w; lastH = surf->h; }
    else DeleteObject(rgn);
#else
    (void)win; (void)radiusPx; (void)clientW; (void)lastW; (void)lastH;
#endif
}

// 颜色换算统一走 draw::Col（原先每个文件各写一份 draw::Col()）。

// 顶级标题 / 条目标签的助记符：单个 & 后字符为大写 ASCII 字母时返回之。
wchar_t mnemonic_char(const std::wstring& raw)
{
    for (size_t i = 0; i + 1 < raw.size(); ++i) {
        if (raw[i] != L'&') continue;
        if (raw[i + 1] == L'&') { ++i; continue; }
        const wchar_t c = raw[i + 1];
        if (c < 128 && std::isalpha(static_cast<int>(c)))
            return static_cast<wchar_t>(std::toupper(static_cast<int>(c)));
        return 0;
    }
    return 0;
}

struct Row {
    widgets::MenuItem* item = nullptr;
    bool separator = false;
    bool submenu = false;
    bool check = false;
    bool radio = false;
    std::wstring text;
    std::wstring shortcut;
    widgets::Rect rect;   // 内容坐标（未叠加滚动偏移）
};

} // namespace

// ---------------------------------------------------------------------------
// 弹层
// ---------------------------------------------------------------------------
namespace {

// 弹层现在是独立顶层窗口，自己收外部点击/Esc（MenuPopup::on_event），
// 不再需要全局事件过滤器；留空实现保证调用点不变。
void menu_filter_acquire() {}
void menu_filter_release() {}

constexpr int kMenuTextDip = chrome_metrics::text_dip;
constexpr int kMenuRowDip  = chrome_metrics::menu_row_dip;
constexpr int kPopupCornerDip = chrome_metrics::popup_corner_dip;
constexpr int kIconDip = 16;
constexpr int kPopupTextDip = 13;

widgets::Font menu_text_font(int dipPx = kMenuTextDip)
{
    widgets::Font f;
    f.px = dipPx;
    return f;
}

// 把 fg 按 alpha 混到 bg 上（禁用态靠混色表达）。
widgets::Color fade(const widgets::Color& fg, const widgets::Color& bg, float alpha)
{
    const auto ch = [&](unsigned char a, unsigned char b) {
        return static_cast<unsigned char>(static_cast<float>(b) +
                                          (static_cast<float>(a) - static_cast<float>(b)) * alpha +
                                          0.5f);
    };
    return widgets::rgb(ch(fg.r, bg.r), ch(fg.g, bg.g), ch(fg.b, bg.b));
}

int dip_scale() { return 1; }

} // namespace

class MenuPopup final : public widgets::Widget {
public:
    MenuPopup(widgets::Widget* anchor, widgets::Menu* menu, bool ownsMenu, bool root,
              std::function<void(MenuPopup*)> onClosed)
        : widgets::Widget(nullptr, widgets::Rect(0, 0, 160, 28),
                          widgets::kBorderNone | widgets::kPopup | widgets::kTopLevel)
        , m_anchor(anchor), m_menu(menu), m_ownsMenu(ownsMenu), m_root(root),
          m_onClosed(std::move(onClosed)), m_hoverTimer(nullptr, 0)
    {
        m_hoverTimer.on_tick = [this](int) {
            const int idx = m_hover;
            if (idx >= 0 && idx < static_cast<int>(m_rows.size()) && m_rows[idx].submenu)
                OpenSubmenu(idx);
        };
        show(false);
        if (m_root) g_root = this;
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
        live().push_back(this);
#endif
    }

    ~MenuPopup() override
    {
        if (g_root == this) g_root = nullptr;
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
        auto& v = live();
        v.erase(std::remove(v.begin(), v.end(), this), v.end());
#endif
        if (m_ownsMenu) delete m_menu;
    }

    widgets::Menu* menu() const { return m_menu; }

    // 展开：placeRight=true 为子菜单（锚点右侧展开，越界翻到左侧）。
    void ShowAt(const widgets::Rect& anchorScreen, bool placeRight)
    {
        m_closed = false;
        Build();
        const widgets::Rect g = Place(anchorScreen, placeRight);
        set_rect(g);
        show(true);
        invalidate();
        if (m_root) {
            menu_filter_acquire();
            invalidate_now();
        }
        set_focus();
    }

    // 换绑菜单并原地重排重画：复用同一弹层。
    void SwitchAt(widgets::Menu* menu, const widgets::Rect& anchorScreen, bool placeRight)
    {
        if (!menu) { CloseChain(); return; }
        m_closed = false;
        CloseChild();
        m_hoverTimer.stop();
        const widgets::Rect before = rect();
        m_menu = menu;
        m_hover = -1;
        Build();
        const widgets::Rect g = Place(anchorScreen, placeRight);
        const bool moved = g.width != before.width || g.height != before.height || g.x != before.x || g.y != before.y;
        if (moved) show(false);
        set_rect(g);
        if (moved) show(true);
        set_focus();
        invalidate();
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
        {
            SwitchRec& rec = switch_rec();
            ++rec.total;
            if (moved) ++rec.resized;
            rec.last_old = before;
            rec.last_new = rect();
        }
#endif
    }

    // 关闭自身及子层（一次通知）。
    void CloseChain()
    {
        if (m_child) {
            MenuPopup* c = m_child;
            m_child = nullptr;
            c->CloseChain();
        }
        m_hoverTimer.stop();
        NotifyClosed();
        show(false);
        // 延迟到主循环 drain_post（事件分发栈已退栈）再 delete：CloseChain 可能由
        // 自身鼠标/键盘回调或宿主 Activate 回调触发，立即自删会 UAF。
        // 此前只 show(false) 从不释放，主菜单/右键菜单/子菜单每开关一次泄漏一个
        // 顶层 Widget + SDL_Window + Menu/MenuItem。
        if (!m_deletePosted) {
            m_deletePosted = true;
            widgets::App::instance().post([this] { delete this; });
        }
    }

    static MenuPopup* root_popup() { return g_root; }
    MenuPopup* child_popup() const { return m_child; }

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
    int MenuItemCount() const { return static_cast<int>(m_rows.size()); }
    static std::vector<MenuPopup*>& live()
    {
        static std::vector<MenuPopup*> v;
        return v;
    }
    struct SwitchRec {
        int total = 0;
        int resized = 0;
        int hide_reopen = 0;
        int covered = 0;
        widgets::Rect last_old, last_new, last_union;
        int last_update_pending = -1;
    };
    static SwitchRec& switch_rec()
    {
        static SwitchRec r;
        return r;
    }
    void HoverOpenSubmenu(int row)
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size())) return;
        m_hover = row;
        const Row& r = m_rows[static_cast<size_t>(row)];
        if (r.submenu) OpenSubmenu(row);
        else CloseChild();
        invalidate();
    }
#endif
    widgets::Widget* anchor_window() const { return m_anchor; }
    void ForwardKey(const SDL_Event& e)
    {
        if (e.type == SDL_EVENT_KEY_DOWN) OnKeyDown(e);
    }
    void SetMnemonicSink(std::function<void(wchar_t)> fn) { m_mnemonicSink = std::move(fn); }
    void set_pick_handler(std::function<void(int)> fn) { m_pickHandler = std::move(fn); }

    void on_paint(widgets::Canvas& c) override { Render(c); }

    bool on_event(const SDL_Event& e) override
    {
        switch (e.type) {
        case SDL_EVENT_MOUSE_MOTION: {
            const widgets::Point p(static_cast<int>(e.motion.x),
                                   static_cast<int>(e.motion.y));
            OnMotion(p);
            return false;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            const widgets::Point p(static_cast<int>(e.button.x), static_cast<int>(e.button.y));
            OnDown(p);
            return true;
        }
        case SDL_EVENT_USER:
            // 仅响应主窗外部点击的定向关闭（0x4d454e55）；不响应 OS 窗口失焦，
            // TOOLTIP 弹层本身不持焦，靠 FOCUS_LOST 关闭会导致一弹出就消失。
            if (e.user.code == 0x4d454e55) { CloseChain(); return true; }
            return false;
        case SDL_EVENT_MOUSE_WHEEL:
            OnWheel(e.wheel.y);
            return true;
        case SDL_EVENT_KEY_DOWN:
            OnKeyDown(e);
            return true;
        default:
            return false;
        }
    }

private:
    int dip(int v) const { return v * dip_scale(); }

    // 计算屏幕落点与截断后尺寸；结果同时缓存到 m_clientW/m_clientH。
    widgets::Rect Place(const widgets::Rect& anchorScreen, bool placeRight)
    {
        widgets::Rect work(0, 0, 1280, 800);
        SDL_Rect bounds{};
        const SDL_DisplayID disp = SDL_GetPrimaryDisplay();
        if (disp != 0 && SDL_GetDisplayUsableBounds(disp, &bounds))
            work = widgets::Rect(bounds.x, bounds.y, bounds.w, bounds.h);
        const int margin = dip(4);
        int w = m_width;
        const int maxW = std::min(dip(420), work.width - margin * 2);
        w = std::min(w, std::max(dip(120), maxW));
        m_clientW = w;
        int h = std::min(m_contentH, work.height - margin * 2);
        h = std::max(h, dip(28));
        m_clientH = h;
        int x = 0, y = 0;
        if (placeRight) {
            x = anchorScreen.x + anchorScreen.width - dip(2);
            if (x + w > work.x + work.width - margin) {
                x = anchorScreen.x - w + dip(2);
                if (x < work.x + margin) x = std::max(work.x + margin, work.x + work.width - margin - w);
            }
            y = anchorScreen.y;
            if (y + h > work.y + work.height - margin)
                y = std::max(work.y + margin, work.y + work.height - margin - h);
        } else {
            x = anchorScreen.x;
            if (x + w > work.x + work.width - margin)
                x = std::max(work.x + margin, work.x + work.width - margin - w);
            y = anchorScreen.y + anchorScreen.height;
            if (y + h > work.y + work.height - margin)
                y = std::max(work.y + margin, anchorScreen.y - h);
        }
        m_maxScroll = std::max(0, m_contentH - h);
        m_scroll = 0;
        return widgets::Rect(x, y, w, h);
    }

    void Build()
    {
        const int padX = dip(chrome_metrics::popup_pad_x_dip);
        const int iconW = dip(chrome_metrics::popup_icon_dip);
        const int gap = dip(chrome_metrics::popup_icon_gap_dip);
        const int itemH = dip(chrome_metrics::popup_row_dip);
        const int sepH = dip(chrome_metrics::popup_sep_pad_y_dip * 2 + 1);
        const int shortGap = dip(chrome_metrics::popup_shortcut_gap_dip);
        SDL_Surface* scratch = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
        widgets::Canvas mc(scratch, 1.0);
        mc.set_font(menu_text_font(kPopupTextDip));
        int textW = 0, shortW = 0;
        m_rows.clear();
        if (m_menu) {
            for (widgets::MenuItem* item : m_menu->items()) {
                if (!item) continue;
                Row r;
                r.item = item;
                if (item->is_separator()) {
                    r.separator = true;
                } else {
                    r.check = item->kind() == widgets::kItemCheck;
                    r.radio = item->kind() == widgets::kItemRadio;
                    r.submenu = item->submenu() != nullptr;
                    std::wstring label = item->label();
                    const size_t tab = label.find(L'\t');
                    std::wstring acc;
                    if (tab != std::wstring::npos) {
                        acc = label.substr(tab + 1);
                        label = label.substr(0, tab);
                    }
                    r.text = widgets::MenuItem::label_text(label);
                    r.shortcut = acc;
                    textW = std::max(textW, mc.measure_text(r.text).x);
                    if (!acc.empty()) shortW = std::max(shortW, mc.measure_text(acc).x);
                }
                m_rows.push_back(r);
            }
        }
        if (scratch) SDL_DestroySurface(scratch);
        const int arrowW = dip(16);
        m_shortW = shortW > 0 ? std::min(dip(chrome_metrics::popup_shortcut_dip),
                                         std::max(shortW, dip(24)))
                              : 0;
        m_width = padX * 2 + iconW + gap + textW + (m_shortW > 0 ? shortGap + m_shortW : 0) + arrowW;
        m_width = dip(232);

        int y = dip(chrome_metrics::popup_pad_y_dip);
        for (Row& r : m_rows) {
            const int h = r.separator ? sepH : itemH;
            r.rect = widgets::Rect(0, y, m_width, h);
            y += h;
        }
        m_contentH = y + dip(chrome_metrics::popup_pad_y_dip);
    }

    int RowAt(const widgets::Point& p) const
    {
        const int y = p.y + m_scroll;
        for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
            const Row& r = m_rows[static_cast<size_t>(i)];
            if (r.separator) continue;
            if (y >= r.rect.y && y < r.rect.y + r.rect.height) return i;
        }
        return -1;
    }

    void MoveHot(int delta)
    {
        if (m_rows.empty()) return;
        int i = m_hover;
        for (int step = 0; step < static_cast<int>(m_rows.size()); ++step) {
            i += delta;
            if (i < 0 || i >= static_cast<int>(m_rows.size())) return;
            const Row& r = m_rows[static_cast<size_t>(i)];
            if (r.separator) continue;
            if (r.item && !r.item->enabled()) continue;
            m_hover = i;
            EnsureVisible(i);
            if (r.submenu) OpenSubmenu(i);
            else CloseChild();
            invalidate();
            return;
        }
    }

    void EnsureVisible(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        const Row& r = m_rows[static_cast<size_t>(idx)];
        const int h = client_size().y;
        if (r.rect.y < m_scroll) m_scroll = r.rect.y - dip(2);
        else if (r.rect.y + r.rect.height > m_scroll + h) m_scroll = r.rect.y + r.rect.height - h + dip(2);
        m_scroll = std::clamp(m_scroll, 0, m_maxScroll);
    }

    void CloseChild()
    {
        if (!m_child) return;
        MenuPopup* c = m_child;
        m_child = nullptr;
        c->CloseChain();
    }

    void OpenSubmenu(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        const Row& r = m_rows[static_cast<size_t>(idx)];
        if (!r.item || !r.item->submenu() || !r.item->enabled()) return;
        widgets::Menu* sub = r.item->submenu();
        const widgets::Point topLeft(rect().x + m_clientW, rect().y + r.rect.y - m_scroll);
        const widgets::Rect anchor(topLeft.x, topLeft.y, dip(10), r.rect.height);
        if (m_child) {
            if (m_child->menu() != sub) m_child->SwitchAt(sub, anchor, true);
            m_child->set_focus();
            return;
        }
        m_child = new MenuPopup(m_anchor, sub, false, false, nullptr);
        m_child->m_parent = this;
        m_child->ShowAt(anchor, true);
        m_child->set_focus();
    }

    void Activate(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        Row& r = m_rows[static_cast<size_t>(idx)];
        if (r.separator || !r.item) return;
        if (!r.item->enabled()) return;
        if (r.submenu) { OpenSubmenu(idx); return; }

        widgets::MenuItem* item = r.item;
        const int id = item->id();
        MenuPopup* chainRoot = g_root;
        widgets::Menu* menu = m_menu;
        widgets::Menu* ownedToRelease = nullptr;
        if (m_ownsMenu) {
            ownedToRelease = menu;
            m_ownsMenu = false;
        } else if (chainRoot && chainRoot != this && chainRoot->m_ownsMenu) {
            ownedToRelease = chainRoot->m_menu;
            chainRoot->m_ownsMenu = false;
        }
        if (chainRoot && chainRoot != this) chainRoot->CloseChain();
        else CloseChain();
        if (id != 0) {
            if (m_pickHandler) m_pickHandler(id);
            else if (m_commandSink) m_commandSink(id);
        }
        (void)ownedToRelease;
    }

    void NotifyClosed()
    {
        if (m_closed) return;
        m_closed = true;
        if (m_parent && m_parent->m_child == this) m_parent->m_child = nullptr;
        if (m_root && g_root == this) g_root = nullptr;
        if (m_root) menu_filter_release();
        if (m_parent) m_parent->set_focus();
        else if (m_anchor) m_anchor->set_focus();
        if (m_onClosed) m_onClosed(this);
    }

    void Render(widgets::Canvas& c)
    {
        const theme::ThemeTokens& tk = theme::current();
        const widgets::Size sz(m_clientW, m_clientH);
        const theme::SurfaceSpec spec = theme::surface_spec(tk, theme::Elevation::Overlay);
        apply_popup_region(sdl_window(), dip(kPopupCornerDip), sz.x, m_rgnW, m_rgnH);
        c.set_pen(draw::Col(spec.border), 1);
        c.set_brush(draw::Col(spec.fill));
        c.fill_round(widgets::Rect(0, 0, sz.x, sz.y), dip(kPopupCornerDip));
        c.stroke_round(widgets::Rect(0, 0, sz.x, sz.y), dip(kPopupCornerDip));

        c.set_font(menu_text_font(kPopupTextDip));
        const int padX = dip(chrome_metrics::popup_pad_x_dip);
        const int iconW = dip(chrome_metrics::popup_icon_dip);
        const int gap = dip(chrome_metrics::popup_icon_gap_dip);
        const int shortGap = dip(chrome_metrics::popup_shortcut_gap_dip);
        const int arrowW = dip(16);
        const int sepHalf = dip(chrome_metrics::popup_sep_pad_y_dip);
        const int sepInset = dip(chrome_metrics::popup_sep_pad_x_dip);
        const widgets::Color cBg = draw::Col(spec.fill);
        const widgets::Color cText = draw::Col(tk.text_primary);
        const widgets::Color cDim = draw::Col(tk.text_muted);
        const widgets::Color cHot = draw::Col(tk.hover_bg);
        const widgets::Color cAccent = draw::Col(tk.accent);
        widgets::Font shortFont = menu_text_font(chrome_metrics::popup_shortcut_text_dip);
        const int textX = padX + iconW + gap;
        const int shortcutRight = sz.x - padX;
        const int textRightLimit = shortcutRight - (m_shortW > 0 ? shortGap + m_shortW : 0) -
                                   (m_shortW > 0 ? 0 : arrowW);
        const int charH = c.measure_text(L"\u4e2d").y;

        c.set_clip(widgets::Rect(1, 1, sz.x - 2, sz.y - 2));
        for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
            const Row& r = m_rows[static_cast<size_t>(i)];
            const int top = r.rect.y - m_scroll;
            if (top + r.rect.height < 0 || top > sz.y) continue;
            if (r.separator) {
                const int y = top + sepHalf;
                c.set_pen(draw::Col(tk.border), 1);
                c.line(sepInset, y, sz.x - sepInset, y);
                continue;
            }
            const bool enabled = r.item && r.item->enabled();
            if (i == m_hover && enabled) {
                const int inset = dip(4);
                c.set_brush(cHot);
                c.fill_round(widgets::Rect(inset, top, sz.x - inset * 2, r.rect.height), dip(4));
            }
            const int iconCx = padX + iconW / 2;
            const int midY = top + r.rect.height / 2;
            c.set_pen(enabled ? cText : cDim, dip(2));
            if (r.check && r.item->checked()) {
                const int hw = dip(5);
                const int hh = dip(4);
                c.line(iconCx - hw, midY, iconCx, midY + hh);
                c.line(iconCx, midY + hh, iconCx + hw + dip(1), midY - hh);
            } else if (r.radio && r.item->checked()) {
                const int rad = dip(6);
                c.circle_stroke(iconCx, midY, rad, dip(1));
                c.set_brush(enabled ? cText : cDim);
                c.circle(iconCx, midY, dip(2));
            }
            c.set_text_color(enabled ? cText : fade(cDim, cBg, theme::disabled_ink_alpha()));
            const int textY = midY - charH / 2;
            const int textMaxW = std::max(0, textRightLimit - textX);
            c.draw_text(draw::Ellipsize(c, r.text, textMaxW), textX, textY);
            if (!r.shortcut.empty()) {
                c.set_font(shortFont);
                c.set_text_color(fade(cDim, cBg, enabled ? 1.0f : theme::disabled_ink_alpha()));
                const int sw = c.measure_text(r.shortcut).x;
                const int sx = shortcutRight - std::max(sw, m_shortW);
                c.draw_text(r.shortcut, sx, midY - c.measure_text(L"\u4e2d").y / 2);
                c.set_font(menu_text_font(kPopupTextDip));
            }
            if (r.submenu) {
                const int ax = sz.x - padX - dip(6);
                const widgets::Color triC = enabled ? cText : cDim;
                c.set_pen(triC, 1);
                c.line(ax, midY - dip(5), ax + dip(6), midY);
                c.line(ax + dip(6), midY, ax, midY + dip(5));
            }
        }
        c.clear_clip();
        if (m_scroll > 0) {
            c.set_pen(cAccent, 1);
            c.line(1, 1, sz.x - 1, 1);
        }
        if (m_scroll < m_maxScroll) {
            c.set_pen(draw::Col(tk.track_bg), 1);
            c.line(1, sz.y - 2, sz.x - 1, sz.y - 2);
        }
    }

    void OnMotion(const widgets::Point& p)
    {
        const int idx = RowAt(p);
        if (idx != m_hover) {
            m_hover = idx;
            m_hoverTimer.stop();
            if (idx >= 0) {
                const Row& r = m_rows[static_cast<size_t>(idx)];
                if (r.submenu && r.item && r.item->enabled()) m_hoverTimer.start(220, true);
                else CloseChild();
            }
            invalidate();
        }
    }

    void OnDown(const widgets::Point& p)
    {
        const int idx = RowAt(p);
        if (idx >= 0) m_hover = idx, invalidate();
        Activate(idx);
    }

    void OnWheel(float dy)
    {
        if (m_maxScroll <= 0 || dy == 0.0f) return;
        m_scroll = std::clamp(m_scroll - static_cast<int>(std::lround(dy)) * dip(48), 0, m_maxScroll);
        invalidate();
    }

    void OnKeyDown(const SDL_Event& e)
    {
        const SDL_Keycode key = e.key.key;
        switch (key) {
        case SDLK_ESCAPE:
            CloseChain();
            return;
        case SDLK_UP:
            MoveHot(-1);
            return;
        case SDLK_DOWN:
            MoveHot(+1);
            return;
        case SDLK_HOME:
            m_hover = -1;
            MoveHot(+1);
            return;
        case SDLK_END:
            m_hover = static_cast<int>(m_rows.size());
            MoveHot(-1);
            return;
        case SDLK_LEFT:
            if (m_parent) {
                MenuPopup* p = m_parent;
                CloseChain();
                p->invalidate();
            } else {
                CloseChain();
            }
            return;
        case SDLK_RIGHT: {
            if (m_hover < 0 || m_hover >= static_cast<int>(m_rows.size())) return;
            const Row& r = m_rows[static_cast<size_t>(m_hover)];
            if (r.submenu) {
                OpenSubmenu(m_hover);
                if (m_child) m_child->MoveHot(+1);
            }
            return;
        }
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE:
            if (m_hover >= 0) Activate(m_hover);
            return;
        default:
            break;
        }
        if ((e.key.mod & SDL_KMOD_ALT) != 0 && key >= 'a' && key <= 'z' && m_mnemonicSink) {
            CloseChain();
            m_mnemonicSink(static_cast<wchar_t>(std::toupper(static_cast<int>(key))));
            return;
        }
    }

    static MenuPopup* g_root;
public:
    static std::function<void(int)> m_commandSink;

    widgets::Widget* m_anchor = nullptr;
    widgets::Menu* m_menu = nullptr;
    bool m_ownsMenu = false;
    bool m_root = false;
    std::function<void(MenuPopup*)> m_onClosed;
    std::function<void(wchar_t)> m_mnemonicSink;
    std::function<void(int)> m_pickHandler;
    std::vector<Row> m_rows;
    int m_width = 160;
    int m_shortW = 0;
    int m_clientW = 160;
    int m_clientH = 28;
    int m_rgnW = 0, m_rgnH = 0;
    int m_contentH = 0;
    int m_scroll = 0;
    int m_maxScroll = 0;
    int m_hover = -1;
    MenuPopup* m_parent = nullptr;
    MenuPopup* m_child = nullptr;
    widgets::Timer m_hoverTimer;
    bool m_closed = false;
    bool m_deletePosted = false;
};

MenuPopup* MenuPopup::g_root = nullptr;
std::function<void(int)> MenuPopup::m_commandSink;

// ---------------------------------------------------------------------------
// 公共入口
// ---------------------------------------------------------------------------
namespace uimenu {

wchar_t mnemonic_of(const std::wstring& raw) { return mnemonic_char(raw); }

void set_command_sink(std::function<void(int)> fn) { MenuPopup::m_commandSink = std::move(fn); }

void popup_with_handler(widgets::Widget* anchor, widgets::Menu* menu,
                        const widgets::Point& screenPos, std::function<void(int)> onPick,
                        bool takeOwnership)
{
    if (!anchor || !menu) {
        if (takeOwnership) delete menu;
        return;
    }
    auto* p = new MenuPopup(anchor, menu, takeOwnership, true, nullptr);
    p->set_pick_handler(std::move(onPick));
    p->ShowAt(widgets::Rect(screenPos.x, screenPos.y, 0, 0), false);
}

void popup(widgets::Widget* anchor, widgets::Menu* menu, const widgets::Point& screenPos,
           bool takeOwnership)
{
    if (!anchor || !menu) {
        if (takeOwnership) delete menu;
        return;
    }
    auto* p = new MenuPopup(anchor, menu, takeOwnership, true, nullptr);
    p->ShowAt(widgets::Rect(screenPos.x, screenPos.y, 0, 0), false);
}

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
widgets::Widget* root_popup_window()
{
    MenuPopup* p = MenuPopup::root_popup();
    if (!p) return nullptr;
    while (MenuPopup* child = p->child_popup()) p = child;
    return p;
}

bool save_probe(const char* utf8Path)
{
    MenuPopup* p = MenuPopup::root_popup();
    if (!p) return false;
    while (MenuPopup* child = p->child_popup()) p = child;
    const widgets::Size sz = p->client_size();
    if (sz.x <= 0 || sz.y <= 0) return false;
    const double scale = plat::ui_scale_factor() > 0 ? plat::ui_scale_factor() : 1.0;
    const int devW = static_cast<int>(std::lround(sz.x * scale));
    const int devH = static_cast<int>(std::lround(sz.y * scale));
    SDL_Surface* surf = SDL_CreateSurface(devW, devH, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return false;
    widgets::Canvas wc(surf, scale);
    p->on_paint(wc);
    wc.present(surf);
    widgets::Image img(devW, devH);
    bool ok = img.ok() && SDL_ConvertPixels(devW, devH, surf->format, surf->pixels, surf->pitch,
                                           SDL_PIXELFORMAT_RGB24, img.data(), devW * 3);
    SDL_DestroySurface(surf);
    return ok && img.save_png(utf8Path);
}
#endif

void close_all()
{
    if (MenuPopup* root = MenuPopup::root_popup()) root->CloseChain();
}

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
std::string live_state()
{
    std::string out;
    const auto& v = MenuPopup::live();
    int shown = 0;
    for (MenuPopup* p : v) if (p && p->visible()) ++shown;
    const MenuPopup::SwitchRec& rec = MenuPopup::switch_rec();
    out += "live=" + std::to_string(v.size()) + " shown=" + std::to_string(shown) +
           " sw_total=" + std::to_string(rec.total) + " sw_resized=" + std::to_string(rec.resized) +
           " sw_hide_reopen=" + std::to_string(rec.hide_reopen) +
           " sw_covered=" + std::to_string(rec.covered) +
           " sw_update_pending=" + std::to_string(rec.last_update_pending) +
           " last_old=" + std::to_string(rec.last_old.x) + "," + std::to_string(rec.last_old.y) +
           "," + std::to_string(rec.last_old.width) + "x" + std::to_string(rec.last_old.height) +
           " last_new=" + std::to_string(rec.last_new.x) + "," + std::to_string(rec.last_new.y) +
           "," + std::to_string(rec.last_new.width) + "x" + std::to_string(rec.last_new.height) + "\n";
    int i = 0;
    for (MenuPopup* p : v) {
        if (!p) continue;
        const widgets::Rect r = p->rect();
        out += "p" + std::to_string(i++) + " shown=" + std::to_string(p->visible() ? 1 : 0) +
               " x=" + std::to_string(r.x) + " y=" + std::to_string(r.y) +
               " w=" + std::to_string(r.width) + " h=" + std::to_string(r.height) +
               " rows=" + std::to_string(p->MenuItemCount()) + "\n";
    }
    return out;
}

widgets::Rect last_switch_old() { return MenuPopup::switch_rec().last_old; }

bool hover_root_row(int row)
{
    MenuPopup* p = MenuPopup::root_popup();
    if (!p) return false;
    p->HoverOpenSubmenu(row);
    widgets::App::instance().yield();
    return true;
}
#endif

} // namespace uimenu

widgets::Widget* uimenu_test_popup(bool deepest)
{
    MenuPopup* p = MenuPopup::root_popup();
    if (!p) return nullptr;
    if (deepest)
        while (p->child_popup()) p = p->child_popup();
    return p;
}

// ---------------------------------------------------------------------------
// 顶栏
// ---------------------------------------------------------------------------
MenuBar::MenuBar(widgets::Widget* parent)
    : widgets::Widget(parent, widgets::Rect(0, 0, 0, kMenuRowDip),
                      widgets::kBorderNone | widgets::kWantChars)
{
}

void MenuBar::SetModel(widgets::MenuBar* bar)
{
    m_bar = bar;
    Rebuild();
    SyncMnemonicVisual();
}

void MenuBar::SyncMnemonicVisual()
{
    const bool v = MnemonicVisible();
    if (v == m_mnShown) return;
    m_mnShown = v;
    invalidate();
}

namespace {

struct MnSplit {
    std::wstring plain;
    std::wstring withMn;
    int mnIndex = -1;
};

MnSplit split_mnemonic(const std::wstring& raw)
{
    MnSplit out;
    out.plain = raw;
    out.withMn = raw;
    // 形态一："文件(&F)" —— 剥掉整个括号组，助记态原样保留。
    for (size_t i = 0; i + 3 < raw.size(); ++i) {
        if (raw[i] != L'(' || raw[i + 1] != L'&' || raw[i + 3] != L')') continue;
        const wchar_t c = raw[i + 2];
        if (c >= 128 || !std::isalpha(static_cast<int>(c))) continue;
        out.plain = raw.substr(0, i);
        out.withMn = raw.substr(0, i) + L"(" + std::wstring(1, c) + L")";
        out.mnIndex = static_cast<int>(i) + 1;
        return out;
    }
    // 形态二："&File" —— 去掉 '&'，下划线落在该字母上。
    out.plain.clear();
    out.withMn.clear();
    out.mnIndex = -1;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == L'&' && i + 1 < raw.size() && raw[i + 1] != L'&') {
            out.mnIndex = static_cast<int>(out.plain.size());
            out.withMn += raw[i + 1];
            out.plain += raw[i + 1];
            ++i;
            continue;
        }
        if (raw[i] == L'&') continue;
        out.withMn += raw[i];
        out.plain += raw[i];
    }
    return out;
}

} // namespace

void MenuBar::Rebuild()
{
    m_entries.clear();
    m_hover = -1;
    if (m_bar) {
        SDL_Surface* scratch = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
        widgets::Canvas mc(scratch, 1.0);
        mc.set_font(menu_text_font(kMenuTextDip));
        int x = 6;
        const int pad = 10;
        for (size_t i = 0; i < m_bar->count(); ++i) {
            Entry e;
            const std::wstring raw = m_bar->get_menu_label(i);
            const MnSplit sp = split_mnemonic(raw);
            e.text = sp.plain;
            e.mnText = sp.withMn;
            e.mnIndex = sp.mnIndex;
            e.mnemonic = uimenu::mnemonic_of(raw);
            const widgets::Size ts = mc.measure_text(e.mnText);
            e.rect = widgets::Rect(x, 0, ts.x + pad * 2, kMenuRowDip);
            x += e.rect.width;
            m_entries.push_back(e);
        }
        if (scratch) SDL_DestroySurface(scratch);
    }
    invalidate();
}

bool MenuBar::MnemonicVisible() const
{
    return m_mnForced || has_focus() || m_open >= 0 ||
           (SDL_GetModState() & SDL_KMOD_ALT) != 0;
}

void MenuBar::SetMnemonicVisibleForProbe(bool on)
{
    m_mnForced = on;
    invalidate();
}

std::string MenuBar::ProbeBar() const
{
    std::string out;
    out += "h_dip=" + std::to_string(kMenuRowDip) + "\n";
    out += "h_px=" + std::to_string(rect().height) + "\n";
    out += "text_dip=" + std::to_string(kMenuTextDip) + "\n";
    out += "font_px=" + std::to_string(kMenuTextDip) + "\n";
    out += "mn_visible=" + std::string(MnemonicVisible() ? "1" : "0") + "\n";
    out += "top_count=" + std::to_string(m_entries.size()) + "\n";
    for (size_t i = 0; i < m_entries.size(); ++i) {
        const Entry& e = m_entries[i];
        out += "top" + std::to_string(i) + " plain=[" + widgets::to_utf8(e.text) + "] mn=[" +
               widgets::to_utf8(e.mnText) + "] mn_idx=" + std::to_string(e.mnIndex) +
               " x=" + std::to_string(e.rect.x) + " w=" + std::to_string(e.rect.width) + "\n";
    }
    return out;
}

void MenuBar::FocusBar()
{
    set_focus();
    if (!m_entries.empty()) m_hover = 0;
    invalidate();
}

int MenuBar::HitTest(const widgets::Point& screenPt) const
{
    const widgets::Point p(screenPt.x - rect().x, screenPt.y - rect().y);
    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
        if (m_entries[static_cast<size_t>(i)].rect.contains(p)) return i;
    return -1;
}

int MenuBar::MnemonicIndex(wchar_t upper) const
{
    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
        if (m_entries[static_cast<size_t>(i)].mnemonic == upper) return i;
    return -1;
}

void MenuBar::ToggleMenu(int index)
{
    if (m_popup && index == m_open) {
        CloseMenu();
        return;
    }
    OpenMenu(index);
}

void MenuBar::OpenMenu(int index)
{
    if (!m_bar || index < 0 || index >= static_cast<int>(m_entries.size())) return;
    MenuPopup* old = m_popup;
    m_popup = nullptr;
    m_open = -1;
    widgets::Menu* menu = m_bar->get_menu(static_cast<size_t>(index));
    if (!menu) {
        if (old) old->CloseChain();
        invalidate();
        return;
    }
    if (MenuPopup::root_popup() && MenuPopup::root_popup() != old) uimenu::close_all();
    if (old && MenuPopup::root_popup() != old) old = nullptr;
    if (OnBeforeOpen) OnBeforeOpen(menu);
    m_open = index;
    widgets::Point barOrigin(rect().x, rect().y);
    if (SDL_Window* w = sdl_window()) {
        int wx = 0, wy = 0;
        SDL_GetWindowPosition(w, &wx, &wy);
        barOrigin.x += wx;
        barOrigin.y += wy;
    }
    const Entry& e = m_entries[static_cast<size_t>(index)];
    const widgets::Rect anchor(barOrigin.x + e.rect.x, barOrigin.y, e.rect.width, rect().height);
    if (old) {
        m_popup = old;
        old->SwitchAt(menu, anchor, false);
        invalidate();
        return;
    }
    MenuPopup* popup = new MenuPopup(this, menu, false, true,
        [this](MenuPopup* p) { if (p == m_popup) PopupClosed(); });
    popup->SetMnemonicSink([this](wchar_t c) {
        const int i = MnemonicIndex(c);
        if (i >= 0) OpenMenu(i);
    });
    m_popup = popup;
    popup->ShowAt(anchor, false);
    invalidate();
}

void MenuBar::CloseMenu()
{
    if (!m_popup) return;
    MenuPopup* p = m_popup;
    m_popup = nullptr;
    m_open = -1;
    p->CloseChain();
    invalidate();
}

void MenuBar::PopupClosed()
{
    m_popup = nullptr;
    m_open = -1;
    invalidate();
}

void MenuBar::on_paint(widgets::Canvas& c)
{
    const theme::ThemeTokens& tk = theme::current();
    const widgets::Size sz = client_size();
    c.clear(draw::Col(tk.window_bg));
    c.set_font(menu_text_font(kMenuTextDip));

    const widgets::Color cIdle = draw::Col(tk.text_secondary);
    const widgets::Color cHotText = draw::Col(tk.text_primary);
    const widgets::Color cHoverBg = draw::Col(tk.hover_bg);
    const widgets::Color cOpenBg = draw::Col(tk.bg_row_active);
    const widgets::Color cFocus = draw::Col(tk.focus_ring);
    const bool showMn = MnemonicVisible();
    const int midY = sz.y / 2;
    const int pillY = 2;
    const int pillH = std::max(0, sz.y - 4);
    const int charH = c.measure_text(L"\u4e2d").y;
    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i) {
        const Entry& e = m_entries[static_cast<size_t>(i)];
        const bool active = (i == m_open);
        const bool hover = (i == m_hover);
        if (active || hover) {
            c.set_brush(active ? cOpenBg : cHoverBg);
            c.fill_round(widgets::Rect(e.rect.x + 2, pillY, std::max(0, e.rect.width - 4), pillH), 4);
        }
        const std::wstring shown = showMn ? e.mnText : e.text;
        const int tw = c.measure_text(shown).x;
        c.set_text_color(active || hover ? cHotText : cIdle);
        const int tx = e.rect.x + (e.rect.width - tw) / 2;
        const int ty = midY - charH / 2;
        c.draw_text(shown, tx, ty);
        if (showMn && e.mnIndex >= 0 && e.mnIndex < static_cast<int>(shown.size())) {
            const int x0 = tx + c.measure_text(shown.substr(0, static_cast<size_t>(e.mnIndex))).x;
            const int x1 = tx + c.measure_text(shown.substr(0, static_cast<size_t>(e.mnIndex) + 1)).x;
            const int uy = ty + charH;
            c.set_pen(active || hover ? cHotText : cIdle, 1);
            c.line(x0, uy, std::max(x0 + 1, x1 - 1), uy);
        }
    }
    c.set_pen(draw::Col(tk.border), 1);
    c.line(0, sz.y - 1, sz.x, sz.y - 1);
    if (has_focus() && m_hover >= 0 && m_hover < static_cast<int>(m_entries.size())) {
        const widgets::Rect& r = m_entries[static_cast<size_t>(m_hover)].rect;
        draw::FocusRing ring;
        ring.color = cFocus;
        ring.width = 1;
        ring.insetLeft = -2;
        ring.insetTop = -3;
        ring.insetRight = -2;
        ring.insetBottom = -4;
        ring.dotted = false;
        draw::DrawFocusRing(c, widgets::Rect(r.x, 0, r.width, sz.y), ring);
    }
}

bool MenuBar::on_event(const SDL_Event& e)
{
    switch (e.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        const widgets::Point p(static_cast<int>(e.button.x),
                               static_cast<int>(e.button.y));
        OnDown(p);
        return false;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        const widgets::Point p(static_cast<int>(e.motion.x),
                               static_cast<int>(e.motion.y));
        OnMotion(p);
        return false;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        OnLeave();
        return false;
    case SDL_EVENT_KEY_DOWN:
        OnKey(e);
        return true;
    case SDL_EVENT_WINDOW_RESIZED:
        invalidate();
        return false;
    default:
        return false;
    }
}

void MenuBar::OnDown(const widgets::Point& p)
{
    const int idx = HitTest(widgets::Point(p.x + rect().x, p.y + rect().y));
    if (idx >= 0) ToggleMenu(idx);
}

void MenuBar::OnMotion(const widgets::Point& p)
{
    const int idx = HitTest(widgets::Point(p.x + rect().x, p.y + rect().y));
    if (idx != m_hover) {
        m_hover = idx;
        invalidate();
    }
    if (m_popup && idx >= 0 && idx != m_open) OpenMenu(idx);
}

void MenuBar::OnLeave()
{
    if (m_hover >= 0 && !m_popup) {
        m_hover = -1;
        invalidate();
    }
}

void MenuBar::OnKey(const SDL_Event& e)
{
    const int n = static_cast<int>(m_entries.size());
    if (n == 0) return;
    const SDL_Keycode key = e.key.key;
    switch (key) {
    case SDLK_ESCAPE:
        m_hover = -1;
        invalidate();
        return;
    case SDLK_LEFT:
        m_hover = m_hover <= 0 ? n - 1 : m_hover - 1;
        invalidate();
        return;
    case SDLK_RIGHT:
        m_hover = m_hover < 0 || m_hover >= n - 1 ? 0 : m_hover + 1;
        invalidate();
        return;
    case SDLK_DOWN:
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_SPACE:
        if (m_hover < 0) m_hover = 0;
        OpenMenu(m_hover);
        return;
    default:
        if (key >= SDLK_F1 && key <= SDLK_F12) {
            if (m_globalKeySink && m_globalKeySink(e)) return;
        }
        if (key >= 'a' && key <= 'z') {
            const wchar_t uc = static_cast<wchar_t>(std::toupper(static_cast<int>(key)));
            const int idx = MnemonicIndex(uc);
            if (idx >= 0) { OpenMenu(idx); return; }
        }
        return;
    }
}
