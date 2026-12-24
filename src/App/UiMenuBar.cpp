// UiMenuBar.cpp —— 自绘菜单栏与主题化下拉弹层（见 UiMenuBar.h）。
//
// 布局口径（DIP，spec §13 顶栏 / §9 下拉）：顶栏高 28、左内边距 6、项内 10；
// 下拉项高 30、容器内边距 12/6、图标列 16、快捷键列固定 60 右对齐（条目标签以反斜杠 t 分隔快捷键文本）、圆角 8。
// 绘制元素（勾、单选点、子菜单箭头）全部矢量，不依赖符号字体。
#include "UiMenuBar.h"
#include "ChromeMetrics.h"

#include "../Core/Theme.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：探针按设备像素分配位图

#include <wx/dcbuffer.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/dcscreen.h>
#include <wx/display.h>
#include <wx/event.h>
#include <wx/eventfilter.h>
#include <wx/popupwin.h>
#include <wx/timer.h>
#include <wx/weakref.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace {

wxColour rgba(const ColorRGBA8& c)
{
    return wxColour(c.r, c.g, c.b);
}

wxColour mix(const ColorRGBA8& a, const ColorRGBA8& b, float t)
{
    const auto lerp = [t](std::uint8_t x, std::uint8_t y) -> std::uint8_t {
        return static_cast<std::uint8_t>(x + (y - x) * t + 0.5f);
    };
    return wxColour(lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b));
}

// 顶级标题 / 条目标签的助记符：单个 & 后字符为大写 ASCII 字母时返回之。
wxChar mnemonic_char(const wxString& raw)
{
    for (size_t i = 0; i + 1 < raw.length(); ++i) {
        if (raw[i] != wxT('&')) continue;
        if (raw[i + 1] == wxT('&')) { ++i; continue; }
        const wxChar c = raw[i + 1];
        if (c < 128 && std::isalpha(static_cast<int>(c)))
            return static_cast<wxChar>(std::toupper(static_cast<int>(c)));
        return 0;
    }
    return 0;
}

struct Row {
    wxMenuItem* item = nullptr;
    bool separator = false;
    bool submenu = false;
    bool check = false;
    bool radio = false;
    wxString text;
    wxString shortcut;
    wxRect rect;   // 内容坐标（未叠加滚动偏移）
};

} // namespace

// ---------------------------------------------------------------------------
// 弹层
// ---------------------------------------------------------------------------
void menu_filter_acquire();
void menu_filter_release();

// MSW 的 wxPopupTransientWindow 在宿主窗口收到焦点/点击消息时会自动 Dismiss，
// 与「点击顶栏切换菜单、悬停顶栏换菜单」互斥（弹层一开就被收起）。改用普通
// wxPopupWindow，关闭时机全部自管：应用内左/右键落点判定（MenuKeyFilter）+
// 顶栏委托 + 失活检测（OnFrameActivate）。
namespace {

// 字号/行高来自 chrome_metrics（见 ChromeMetrics.h）：chrome 文案与状态栏同一套字号。
// 历史：这里曾是 14 DIP「与 v9 目录行同字号」——那条口径是**目录侧栏**的，
// 把它套到 chrome 上会得到「菜单比系统菜单大 42%」（实测墨迹 18 px vs 13 px、
// 菜单带 31 px vs SM_CYMENU 20 px）。目录 v8/v9 的字号不受此改动影响。
constexpr int kMenuTextDip = chrome_metrics::text_dip;
constexpr int kMenuRowDip  = chrome_metrics::menu_row_dip;
// 弹层圆角（DIP）：菜单栏下拉、右键菜单、悬停浮层三处同一个值、同一根 1 px 边框。
constexpr int kPopupCornerDip = chrome_metrics::popup_corner_dip;
// 图标定档（UI-REVIEW §六）：文字 12–14 → 图标 16；文字 16 → 图标 20。
// 菜单文字是 12 DIP，所以勾/单选圈/子菜单三角一律按 16 DIP 的盒子画。
constexpr int kIconDip = 16;

// 下拉项字号 13/18（spec §9）——顶栏 12/16（spec §13）与下拉项是两个角色：
// 顶栏是 chrome 带上的标签，下拉项是抬升面上的可点行。
constexpr int kPopupTextDip = 13;

wxFont menu_text_font(wxWindow* w, int dipPx = kMenuTextDip)
{
    wxFont f = w ? w->GetFont() : wxFont();
    const int px = w ? w->FromDIP(dipPx) : dipPx;
    f.SetPixelSize(wxSize(0, px));
    return f;
}

// 把 fg 按 alpha 混到 bg 上（本兼容层的文字色不接受 alpha，禁用态靠混色表达）。
wxColour fade(const wxColour& fg, const wxColour& bg, float alpha)
{
    const auto ch = [&](unsigned char a, unsigned char b) {
        return static_cast<unsigned char>(static_cast<float>(b) +
                                          (static_cast<float>(a) - static_cast<float>(b)) * alpha +
                                          0.5f);
    };
    return wxColour(ch(fg.Red(), bg.Red()), ch(fg.Green(), bg.Green()), ch(fg.Blue(), bg.Blue()));
}

} // namespace

class UiMenuPopup final : public wxPopupWindow {
public:
    UiMenuPopup(wxWindow* anchor, wxMenu* menu, bool ownsMenu,
                bool root, std::function<void(UiMenuPopup*)> onClosed)
        : wxPopupWindow(anchor, wxBORDER_NONE),
          m_anchor(anchor), m_menu(menu), m_ownsMenu(ownsMenu), m_root(root),
          m_onClosed(std::move(onClosed)), m_hoverTimer(this)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetCornerRadiusDip(kPopupCornerDip);
        SetFont(menu_text_font(this, kPopupTextDip));
        // 注意：这里**故意不 SetBackgroundColour**。设了它，paint_one 的「背景填充」判据
        // 会把弹层整块矩形填成底色（SdlCompatWindow.cpp 的 fillWanted），四角又被涂死，
        // 圆角就成假的了；底色与边框统一由 Render() 的圆角路径画。
        Bind(wxEVT_PAINT, &UiMenuPopup::OnPaint, this);
        Bind(wxEVT_MOTION, &UiMenuPopup::OnMotion, this);
        Bind(wxEVT_LEFT_DOWN, &UiMenuPopup::OnDown, this);
        Bind(wxEVT_MOUSEWHEEL, &UiMenuPopup::OnWheel, this);
        Bind(wxEVT_CHAR_HOOK, &UiMenuPopup::OnKey, this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
            const int idx = m_hover;
            if (idx >= 0 && idx < static_cast<int>(m_rows.size()) && m_rows[idx].submenu)
                OpenSubmenu(idx);
        });
        m_hoverTimer.SetOwner(this);
        if (m_root) g_root = this;
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
        live().push_back(this);   // 取证：孤儿弹层也要能被数出来
#endif
    }

    ~UiMenuPopup() override
    {
        if (g_root == this) g_root = nullptr;
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
        auto& v = live();
        v.erase(std::remove(v.begin(), v.end(), this), v.end());
#endif
        if (m_ownsMenu) delete m_menu;
    }

    wxMenu* menu() const { return m_menu; }

    // 展开：place_right=true 为子菜单（锚点右侧展开，越界翻到左侧）。
    void ShowAt(const wxRect& anchorScreen, bool placeRight)
    {
        Build();
        const wxRect g = Place(anchorScreen, placeRight);
        SetPosition(g.GetTopLeft());
        SetSize(g.GetSize());
        // 换菜单时焦点可能还停在上一个（即将销毁的）弹层上，别把它记成返回目标。
        if (wxWindow* f = wxWindow::FindFocus())
            if (!wxDynamicCast(f, UiMenuPopup))
                m_prevFocus = f;
        Show();
        BlitFrame();
        SetFocus();
        if (m_root) {
            menu_filter_acquire();
            m_frame = wxGetTopLevelParent(m_anchor);
            if (m_frame)
                m_frame->Bind(wxEVT_ACTIVATE, &UiMenuPopup::OnFrameActivate, this);
        }
    }

    // 换绑菜单并原地重排重画：复用同一弹窗（不 Hide/Destroy/重建），
    // 消除顶级菜单悬停切换与子菜单切换时窗口销毁重建造成的闪烁/焦点抖动。
    void SwitchAt(wxMenu* menu, const wxRect& anchorScreen, bool placeRight)
    {
        if (!menu) { CloseChain(); return; }
        CloseChild();
        m_hoverTimer.Stop();
        const wxRect before = GetScreenRect();
        m_menu = menu;
        m_hover = -1;
        Build();
        const wxRect g = Place(anchorScreen, placeRight);
        const bool moved = g.GetSize() != before.GetSize() || g.GetTopLeft() != before.GetTopLeft();
        // 反向测试开关：SR_MENU_SWITCH_FIX=0 时退回旧行为（不藏露、不并集重画），
        // 用于证明 frame_paints/sw_covered 这两个计数器测的确实是这条修复。
        const char* fixEnv = std::getenv("SR_MENU_SWITCH_FIX");
        const bool fixOn = !(fixEnv && std::strcmp(fixEnv, "0") == 0);
        // 尺寸/位置一变就「先藏再摆再露」：只 SetSize 时，让出来的那块区域要靠底层窗口
        // 自己重画，而底层弹层不覆盖那里 → 旧子菜单的下半截会留在屏幕上，
        // 看起来就像**两个子菜单同时开着**（用户报的就是这个）。
        if (moved && fixOn) Hide();
        SetPosition(g.GetTopLeft());
        SetSize(g.GetSize());
        if (moved && fixOn) Show();
        BlitFrame();
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
        // 记账必须与修法解耦：两种模式下都在数，否则「反跑 sw_resized=0」分不清
        // 是"没发生 resize"还是"记账跟着修法一起被摘掉了"。
        {
            SwitchRec& rec = switch_rec();
            ++rec.total;
            if (moved) ++rec.resized;
            rec.last_old = before;
            rec.last_new = GetScreenRect();
        }
#endif
        if (moved && m_anchor && fixOn) {
            if (wxWindow* top = wxGetTopLevelParent(m_anchor)) {
                const wxRect uni = before.Union(GetScreenRect());
                const wxPoint tl = top->ScreenToClient(uni.GetTopLeft());
                const wxRect r(tl, uni.GetSize());
                top->Refresh(false, &r);
                top->Update();
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
                SwitchRec& rec = switch_rec();
                rec.hide_reopen += IsShown() ? 1 : 0;   // 「先藏再露」是否真的走了
                // 重画区（我们请求的并集）是否包含旧矩形；注意这是"请求"而非"脏区形状"
                if (uni.Contains(before.GetTopLeft()) && uni.Contains(before.GetBottomRight()))
                    ++rec.covered;
                rec.last_union = uni;
                rec.last_update_pending = -1;   // 兼容层无 GetUpdateRegion：改由钩子数 paint 次数
#endif
            }
        }
    }

    // 同步补一帧：Show/换绑后从窗口更新到首次 WM_PAINT 之间，合成器可能已
    // 呈现一次未绘制的窗口表面（"有时候闪烁"）。离屏渲染并 Blit 到窗口 DC，
    // 把新内容填进同一次消息处理内，随后 WM_PAINT 绘制一致内容，无可见跳变。
    // 浮层是主窗内的子窗口：Show/换绑后直接重画即可，不再需要离屏 Blit 补帧
    // （旧实现为独立顶层窗，Show 到首个 WM_PAINT 之间会露出未绘制表面）。
    void BlitFrame()
    {
        if (m_clientW <= 0 || m_clientH <= 0) return;
        Refresh(false);
        Update();
    }

    // 关闭自身及子层（一次通知）。
    void CloseChain()
    {
        if (m_child) {
            UiMenuPopup* c = m_child;
            m_child = nullptr;
            c->CloseChain();
        }
        NotifyClosed();
        if (!m_destroyed) {
            m_destroyed = true;
            Hide();
            Destroy();
        }
    }

    static UiMenuPopup* root_popup() { return g_root; }

    // MSW 弹层不接收焦点（wxPopupWindow::SetFocus 被屏蔽）：键盘事件仍落在
    // 主窗口，由全局事件过滤器转发进弹层链（见下方 MenuKeyFilter）。
    UiMenuPopup* child_popup() const { return m_child; }
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
    int MenuItemCount() const { return static_cast<int>(m_rows.size()); }
    // 存活弹层登记表：包含不在链上的孤儿（"上一个子菜单还留在屏幕上"正是这种形态）。
    static std::vector<UiMenuPopup*>& live()
    {
        static std::vector<UiMenuPopup*> v;
        return v;
    }
    // 切换记账：每次换菜单记旧/新矩形、是否走了「先藏再露」、重画区是否覆盖旧矩形。
    struct SwitchRec {
        int total = 0;
        int resized = 0;
        int hide_reopen = 0;
        int covered = 0;          // 重画区覆盖旧矩形的次数
        wxRect last_old, last_new, last_union;
        int last_update_pending = -1;   // 重画后顶层窗口是否还有待处理区域（0 = 已处理）
    };
    static SwitchRec& switch_rec()
    {
        static SwitchRec r;
        return r;
    }
    // 取证：按行悬停——与鼠标/定时器走同一条 OpenSubmenu/CloseChild 路径。
    void HoverOpenSubmenu(int row)
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size())) return;
        m_hover = row;
        const Row& r = m_rows[static_cast<size_t>(row)];
        if (r.submenu) OpenSubmenu(row);
        else CloseChild();
        Refresh(false);
    }
#endif
    wxWindow* anchor_window() const { return m_anchor; }
    void ForwardKey(wxKeyEvent& e) { OnKey(e); }
    void SetMnemonicSink(std::function<void(wxChar)> fn) { m_mnemonicSink = std::move(fn); }

    // w 是否落在当前弹层链（任一层弹层或其子窗口）内。
    static bool chain_contains(wxWindow* w)
    {
        for (UiMenuPopup* p = g_root; p; p = p->child_popup())
            for (wxWindow* x = w; x; x = x->GetParent())
                if (x == p) return true;
        return false;
    }

private:
    static wxString Ellipsize(wxDC& dc, const wxString& s, int maxW)
    {
        if (maxW <= 0) return wxString();
        if (dc.GetTextExtent(s).x <= maxW) return s;
        const wxString ell(wxT("\u2026"));
        wxString out = s;
        while (!out.empty()) {
            out.erase(out.length() - 1);
            if (dc.GetTextExtent(out + ell).x <= maxW) return out + ell;
        }
        return ell;
    }

    int dip(int v) const { return m_anchor ? m_anchor->FromDIP(v) : v; }

    // 计算屏幕落点与截断后尺寸；结果同时缓存到 m_clientW/m_clientH，
    // 使 Render() 可在 SetSize 之前绘制目标尺寸（BlitFrame）。
    // 浮层挂为主窗子窗口：坐标一律用主窗客户区（DIP），不再涉及屏幕坐标。
    wxRect Place(const wxRect& anchorScreen, bool placeRight)
    {
        wxWindow* frame = wxGetTopLevelParent(m_anchor);
        const wxRect frameClient = frame
            ? wxRect(frame->ScreenToClient(frame->GetScreenPosition()), frame->GetClientSize())
            : wxRect(wxPoint(0, 0), wxGetDisplaySize());
        wxRect anchor = anchorScreen;
        if (frame) {
            const wxPoint tl = frame->ScreenToClient(anchorScreen.GetTopLeft());
            anchor = wxRect(tl, anchorScreen.GetSize());
        }
        // 可行域：主窗客户区 ∩ 显示器工作区（换算到主窗客户区坐标），保证菜单不越出窗口。
        wxRect work = frameClient;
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
            x = anchor.GetRight() - dip(2);
            if (x + w > work.GetRight() - margin) {
                x = anchor.GetLeft() - w + dip(2);
                if (x < work.GetLeft() + margin)
                    x = std::max(work.GetLeft() + margin, work.GetRight() - margin - w);
            }
            y = anchor.GetTop();
            if (y + h > work.GetBottom() - margin)
                y = std::max(work.GetTop() + margin, work.GetBottom() - margin - h);
        } else {
            x = anchor.GetLeft();
            if (x + w > work.GetRight() - margin)
                x = std::max(work.GetLeft() + margin, work.GetRight() - margin - w);
            y = anchor.GetBottom();
            if (y + h > work.GetBottom() - margin)
                y = std::max(work.GetTop() + margin, anchor.GetTop() - h);
        }
        m_maxScroll = std::max(0, m_contentH - h);
        m_scroll = 0;
        return wxRect(x, y, w, h);
    }

    void Build()
    {
        // 尺寸全部来自 spec §9（见 ChromeMetrics.h）：容器水平内边距 12、图标列 16、
        // 图标与文字 8、项高 30、分隔线上下各 6、快捷键列固定 60 且与名称最小间隔 24。
        const int padX = dip(chrome_metrics::popup_pad_x_dip);
        const int iconW = dip(chrome_metrics::popup_icon_dip);
        const int gap = dip(chrome_metrics::popup_icon_gap_dip);
        const int itemH = dip(chrome_metrics::popup_row_dip);
        const int sepH = dip(chrome_metrics::popup_sep_pad_y_dip * 2 + 1);
        const int shortGap = dip(chrome_metrics::popup_shortcut_gap_dip);
        wxScreenDC dc;
        dc.SetFont(GetFont());
        int textW = 0, shortW = 0;
        m_rows.clear();
        for (wxMenuItemList::compatibility_iterator it = m_menu->GetMenuItems().GetFirst();
             it; it = it->GetNext()) {
            wxMenuItem* item = it->GetData();
            if (!item) continue;
            Row r;
            r.item = item;
            if (item->IsSeparator()) {
                r.separator = true;
            } else {
                r.check = item->GetKind() == wxITEM_CHECK;
                r.radio = item->GetKind() == wxITEM_RADIO;
                r.submenu = item->GetSubMenu() != nullptr;
                wxString label = item->GetItemLabel();
                const wxString acc = label.AfterFirst(wxT('\t'));
                label = wxMenuItem::GetLabelText(label.BeforeFirst(wxT('\t')));
                r.text = label;
                r.shortcut = acc;
                wxCoord tw = 0, th = 0;
                dc.GetTextExtent(r.text, &tw, &th);
                textW = std::max(textW, static_cast<int>(tw));
                if (!acc.empty()) {
                    dc.GetTextExtent(acc, &tw, &th);
                    shortW = std::max(shortW, static_cast<int>(tw));
                }
            }
            m_rows.push_back(r);
        }
        const int arrowW = dip(16);
        // 快捷键列固定宽 60（spec §9）——不随最长的组合键伸缩，否则同一个菜单栏下
        // 每个下拉的右列宽窄不一。
        m_shortW = shortW > 0 ? std::min(dip(chrome_metrics::popup_shortcut_dip),
                                         std::max(shortW, dip(24))) : 0;
        m_width = padX * 2 + iconW + gap + textW +
                  (m_shortW > 0 ? shortGap + m_shortW : 0) + arrowW;
        // spec §9：容器宽 **232**（最小 220）。弹层宽度是「尺度」的一部分：固定 232、
        // 超长条目（最近书目里的文件名）按省略号截断，不把弹层撑成一条横幅。
        m_width = dip(232);

        int y = dip(chrome_metrics::popup_pad_y_dip);
        for (Row& r : m_rows) {
            const int h = r.separator ? sepH : itemH;
            r.rect = wxRect(0, y, m_width, h);
            y += h;
        }
        m_contentH = y + dip(chrome_metrics::popup_pad_y_dip);
    }

    int RowAt(const wxPoint& p) const
    {
        const int y = p.y + m_scroll;
        for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
            const Row& r = m_rows[static_cast<size_t>(i)];
            if (r.separator) continue;
            if (y >= r.rect.y && y < r.rect.GetBottom()) return i;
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
            if (r.item && !r.item->IsEnabled()) continue;
            m_hover = i;
            EnsureVisible(i);
            if (r.submenu) OpenSubmenu(i);
            else CloseChild();
            Refresh(false);
            return;
        }
    }

    void EnsureVisible(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        const Row& r = m_rows[static_cast<size_t>(idx)];
        const int h = GetClientSize().y;
        if (r.rect.y < m_scroll) m_scroll = r.rect.y - dip(2);
        else if (r.rect.GetBottom() > m_scroll + h) m_scroll = r.rect.GetBottom() - h + dip(2);
        m_scroll = std::clamp(m_scroll, 0, m_maxScroll);
    }

    void CloseChild()
    {
        if (!m_child) return;
        UiMenuPopup* c = m_child;
        m_child = nullptr;
        c->CloseChain();
    }

    void OpenSubmenu(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        const Row& r = m_rows[static_cast<size_t>(idx)];
        if (!r.item || !r.item->GetSubMenu() || !r.item->IsEnabled()) return;
        wxMenu* sub = r.item->GetSubMenu();
        // 锚在父弹层右缘，子菜单顺着右缘展开（而非压在父菜单上）
        const wxPoint topLeft = ClientToScreen(wxPoint(m_clientW, r.rect.y - m_scroll));
        const wxRect anchor(topLeft, wxSize(dip(10), r.rect.height));
        if (m_child) {
            // 已开着子菜单：换内容时原地重画，避免先关后开闪一下。
            if (m_child->menu() != sub) m_child->SwitchAt(sub, anchor, true);
            return;
        }
        m_child = new UiMenuPopup(m_anchor, sub, false, false, nullptr);
        m_child->m_parent = this;
        m_child->ShowAt(anchor, true);
    }

    void Activate(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        Row& r = m_rows[static_cast<size_t>(idx)];
        if (r.separator || !r.item) return;
        if (!r.item->IsEnabled()) return;
        if (r.submenu) { OpenSubmenu(idx); return; }

        wxMenuItem* item = r.item;
        wxWindow* anchor = m_anchor;
        // 先取 id：收链会同步释放弹层窗口（wxWindowBase::Destroy 立即 delete），
        // 之后 item 即悬垂。
        const int id = item->GetId();
        // 收链会连带删除弹层自持的 wxMenu 及其子菜单。分发前把删除责任从弹层
        // 手里接管：否则子菜单项的 wxEVT_MENU 会派发到已释放的 menu 上（崩溃）。
        // 根弹层（takeOwnership=true）自持根菜单，子菜单归根菜单所有。
        UiMenuPopup* chainRoot = g_root;
        wxMenu* menu = m_menu;
        wxMenu* ownedToRelease = nullptr;
        if (m_ownsMenu) {
            ownedToRelease = menu;
            m_ownsMenu = false;
        } else if (chainRoot && chainRoot != this && chainRoot->m_ownsMenu) {
            ownedToRelease = chainRoot->m_menu;
            chainRoot->m_ownsMenu = false;
        }
        // 激活后整条弹层链收起（原生菜单语义）；子菜单项也关掉其根层。
        if (chainRoot && chainRoot != this) chainRoot->CloseChain();
        else CloseChain();
        if (id != wxID_NONE) {
            // 1) 右键菜单在 menu 对象上绑定处理器（menu.Bind 原样复用）；
            // 2) 主菜单由 frame 的 BindMenuHandlers 统一处理。
            wxCommandEvent ev(wxEVT_MENU, id);
            ev.SetEventObject(anchor);
            bool handled = menu->GetEventHandler() &&
                           menu->GetEventHandler()->ProcessEventLocally(ev);
            if (!handled) {
                if (wxWindow* top = wxGetTopLevelParent(anchor))
                    top->GetEventHandler()->ProcessEventLocally(ev);
            }
        }
        // 处理器已返回，弹层链也已释放；此刻再删菜单（含其子菜单）。
        delete ownedToRelease;
    }

    void NotifyClosed()
    {
        if (m_closed) return;
        m_closed = true;
        if (m_parent && m_parent->m_child == this) m_parent->m_child = nullptr;
        if (m_root && g_root == this) g_root = nullptr;
        if (m_root) {
            if (m_frame)
                m_frame->Unbind(wxEVT_ACTIVATE, &UiMenuPopup::OnFrameActivate, this);
            menu_filter_release();
        }
        if (m_onClosed) m_onClosed(this);
        if (m_root) {
            if (wxWindow* prev = m_prevFocus.get()) prev->SetFocus();
        }
    }

    // 宿主窗口失活：弹层自身取走前台时忽略（wxPopupWindow::Show 会
    // SetForegroundWindow），真正切到其他程序时收起（CallAfter 等激活落定）。
    void OnFrameActivate(wxActivateEvent& e)
    {
        e.Skip();
        if (e.GetActive() || m_closed) return;
        wxWeakRef<UiMenuPopup> self(this);
        CallAfter([self] {
            UiMenuPopup* p = self.get();
            if (!p || p->m_closed) return;
            if (UiMenuPopup::chain_contains(wxGetActiveWindow())) return;
            p->CloseChain();
        });
    }

    void OnPaint(wxPaintEvent&)
    {
        // 直接画进顶层合成画布（wxPaintDC），不用 wxAutoBufferedPaintDC：后者的析构会
        // 把整块弹层表面**不透明直拷**回去（SdlCompatDraw.cpp:768-773），四角会被
        // 重新涂成弹层底色——圆角就变成假的。直接画才能让角外保留底下内容。
        wxPaintDC dc(this);
        Render(dc);
    }

    void Render(wxDC& dc)
    {
        const theme::ThemeTokens& tk = theme::current();
        const wxSize sz(m_clientW, m_clientH);
        // 容器走 Elevation::Overlay（spec §9）：底 bg_elevated、描边 1 DIP border_strong
        // （= token rule_strong）、圆角 8。色值全部来自主题 token，绘制点没有裸 hex。
        const theme::SurfaceSpec spec = theme::surface_spec(tk, theme::Elevation::Overlay);
        // 圆角外的四个角：弹层是主窗内的子窗口，不铺底就会留下未绘制的纯黑像素
        // （SIMP-44 实测：四角 RGB 0,0,0）。先用**画布底色**铺满整块，再画圆角抬升面。
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(rgba(tk.window_bg)));
        dc.DrawRectangle(0, 0, sz.x, sz.y);
        dc.SetPen(wxPen(rgba(spec.border)));
        dc.SetBrush(wxBrush(rgba(spec.fill)));
        dc.DrawRoundedRectangle(0, 0, sz.x, sz.y, dip(kPopupCornerDip));

        dc.SetFont(GetFont());
        const int padX = dip(chrome_metrics::popup_pad_x_dip);
        const int iconW = dip(chrome_metrics::popup_icon_dip);
        const int gap = dip(chrome_metrics::popup_icon_gap_dip);
        const int shortGap = dip(chrome_metrics::popup_shortcut_gap_dip);
        const int arrowW = dip(16);
        const int sepHalf = dip(chrome_metrics::popup_sep_pad_y_dip);
        const int sepInset = dip(chrome_metrics::popup_sep_pad_x_dip);
        const wxColour cBg = rgba(spec.fill);
        const wxColour cText = rgba(tk.text_primary);
        const wxColour cDim = rgba(tk.text_muted);
        const wxColour cHot = rgba(tk.hover_bg);
        const wxColour cAccent = rgba(tk.accent);
        wxFont shortFont = GetFont();
        shortFont.SetPixelSize(wxSize(0, dip(chrome_metrics::popup_shortcut_text_dip)));
        const int textX = padX + iconW + gap;
        const int shortcutRight = sz.x - padX;
        const int textRightLimit = shortcutRight -
            (m_shortW > 0 ? shortGap + m_shortW : 0) - (m_shortW > 0 ? 0 : arrowW);

        dc.SetClippingRegion(1, 1, sz.x - 2, sz.y - 2);
        for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
            const Row& r = m_rows[static_cast<size_t>(i)];
            const int top = r.rect.y - m_scroll;
            if (top + r.rect.height < 0 || top > sz.y) continue;
            if (r.separator) {
                // 分隔线：高 1、左右内缩 12、上下各 6（行高 = 1 + 12 已由 Build 留出）。
                const int y = top + sepHalf;
                dc.SetPen(wxPen(rgba(tk.border)));
                dc.DrawLine(sepInset, y, sz.x - sepInset, y);
                continue;
            }
            const bool enabled = r.item && r.item->IsEnabled();
            if (i == m_hover && enabled) {
                // 悬停底：圆角 4、水平内缩 4（spec §9），底色取 token hover_bg。
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(cHot));
                const int inset = dip(4);
                dc.DrawRoundedRectangle(inset, top, sz.x - inset * 2, r.rect.height, dip(4));
            }
            // 图标列：勾 / 单选点
            const int iconCx = padX + iconW / 2;
            const int midY = top + r.rect.height / 2;
            dc.SetPen(wxPen(enabled ? cText : cDim, dip(2)));
            if (r.check && r.item->IsChecked()) {
                // ink 约 11x9 DIP，居中落在 kIconDip 盒内（盒宽 16、行高 22，不撑行）
                const int hw = dip(5);          // 半宽
                const int hh = dip(4);          // 半高
                dc.DrawLine(iconCx - hw, midY, iconCx, midY + hh);
                dc.DrawLine(iconCx, midY + hh, iconCx + hw + dip(1), midY - hh);
            } else if (r.radio && r.item->IsChecked()) {
                const int rad = dip(6);         // 外径 12，落在 16 盒内
                dc.SetBrush(*wxTRANSPARENT_BRUSH);
                dc.DrawCircle(iconCx, midY, rad);
                dc.SetBrush(wxBrush(enabled ? cText : cDim));
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.DrawCircle(iconCx, midY, dip(2));
            }
            // 文本（超宽截断加省略号，避免长文件名把弹层撑爆）。
            // 禁用态 = 前景 ink3 取 40% 不透明度（spec §9），用混色表达且不参与悬停。
            dc.SetTextForeground(enabled ? cText : fade(cDim, cBg, theme::disabled_ink_alpha()));
            const int textY = midY - dc.GetCharHeight() / 2;
            const int textMaxW = std::max(0, textRightLimit - textX);
            dc.DrawText(Ellipsize(dc, r.text, textMaxW), textX, textY);
            // 快捷键：右对齐到容器右内边距、固定列宽 60、11/16 ink3（spec §9）。
            if (!r.shortcut.empty()) {
                const wxFont back = dc.GetFont();
                dc.SetFont(shortFont);
                dc.SetTextForeground(fade(cDim, cBg, enabled ? 1.0f : theme::disabled_ink_alpha()));
                const int sw = dc.GetTextExtent(r.shortcut).x;
                const int sx = shortcutRight - std::max(sw, m_shortW);
                dc.DrawText(r.shortcut, sx, midY - dc.GetCharHeight() / 2);
                dc.SetFont(back);
            }
            // 子菜单箭头
            if (r.submenu) {
                const int ax = sz.x - padX - dip(6);
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(enabled ? cText : cDim));
                // 6x10 ink，落在 16 盒内（原来 4x6，比同屏文字明显偏小）
                wxPoint tri[3] = { wxPoint(ax, midY - dip(5)), wxPoint(ax, midY + dip(5)),
                                   wxPoint(ax + dip(6), midY) };
                dc.DrawPolygon(3, tri);
            }
        }
        dc.DestroyClippingRegion();
        // 滚动时可感知（无独立滚动条）：顶部/底部微光带
        if (m_scroll > 0)
            dc.SetPen(wxPen(cAccent)), dc.DrawLine(1, 1, sz.x - 1, 1);
        if (m_scroll < m_maxScroll)
            dc.SetPen(wxPen(rgba(tk.track_bg))), dc.DrawLine(1, sz.y - 2, sz.x - 1, sz.y - 2);
    }

    void OnMotion(wxMouseEvent& e)
    {
        const int idx = RowAt(e.GetPosition());
        if (idx != m_hover) {
            m_hover = idx;
            m_hoverTimer.Stop();
            if (idx >= 0) {
                const Row& r = m_rows[static_cast<size_t>(idx)];
                if (r.submenu && r.item && r.item->IsEnabled())
                    m_hoverTimer.StartOnce(220);
                else
                    CloseChild();
            }
            Refresh(false);
        }
        e.Skip();
    }

    void OnDown(wxMouseEvent& e)
    {
        const int idx = RowAt(e.GetPosition());
        if (idx >= 0) m_hover = idx, Refresh(false);
        Activate(idx);
    }

    void OnWheel(wxMouseEvent& e)
    {
        if (m_maxScroll <= 0) return;
        const int unit = std::max(1, e.GetWheelDelta());
        m_scroll = std::clamp(m_scroll - e.GetWheelRotation() / unit * dip(48), 0, m_maxScroll);
        Refresh(false);
    }

    void OnKey(wxKeyEvent& e)
    {
        switch (e.GetKeyCode()) {
        case WXK_ESCAPE:
            CloseChain();
            return;
        case WXK_UP:
        case WXK_NUMPAD_UP:
            MoveHot(-1);
            return;
        case WXK_DOWN:
        case WXK_NUMPAD_DOWN:
            MoveHot(+1);
            return;
        case WXK_HOME:
        case WXK_NUMPAD_HOME:
            m_hover = -1;
            MoveHot(+1);
            return;
        case WXK_END:
        case WXK_NUMPAD_END:
            m_hover = static_cast<int>(m_rows.size());
            MoveHot(-1);
            return;
        case WXK_LEFT:
        case WXK_NUMPAD_LEFT:
            if (m_parent) {
                UiMenuPopup* p = m_parent;
                CloseChain();
                p->SetFocus();
                p->m_hover = -1;
                p->Refresh(false);
            } else {
                CloseChain();
            }
            return;
        case WXK_RIGHT:
        case WXK_NUMPAD_RIGHT: {
            if (m_hover < 0 || m_hover >= static_cast<int>(m_rows.size())) return;
            const Row& r = m_rows[static_cast<size_t>(m_hover)];
            if (r.submenu) {
                OpenSubmenu(m_hover);
                if (m_child) m_child->SetFocus(), m_child->m_hover = -1, m_child->MoveHot(+1);
            }
            return;
        }
        case WXK_RETURN:
        case WXK_NUMPAD_ENTER:
        case WXK_SPACE:
            if (m_hover >= 0) Activate(m_hover);
            return;
        default:
            break;
        }
        if (e.AltDown() && e.GetKeyCode() < 128 && m_mnemonicSink) {
            CloseChain();
            m_mnemonicSink(static_cast<wxChar>(std::toupper(static_cast<int>(e.GetKeyCode()))));
            return;
        }
        e.Skip();
    }

    static UiMenuPopup* g_root;

    wxWindow* m_anchor = nullptr;
    wxMenu* m_menu = nullptr;
    bool m_ownsMenu = false;
    bool m_root = false;
    std::function<void(UiMenuPopup*)> m_onClosed;
    std::function<void(wxChar)> m_mnemonicSink;
    std::vector<Row> m_rows;
    int m_width = 160;
    int m_shortW = 0;      // Build() 算出的快捷键列宽（固定 60，spec §9）
    int m_clientW = 160;
    int m_clientH = 28;
    int m_contentH = 0;
    int m_scroll = 0;
    int m_maxScroll = 0;
    int m_hover = -1;
    UiMenuPopup* m_parent = nullptr;
    UiMenuPopup* m_child = nullptr;
    wxTimer m_hoverTimer;
    wxWeakRef<wxWindow> m_prevFocus;
    wxWeakRef<wxWindow> m_frame;
    bool m_closed = false;
    bool m_destroyed = false;
};

UiMenuPopup* UiMenuPopup::g_root = nullptr;

// 弹层链存在时：按键转发给最深层弹层；左/右键落在链外（顶栏除外）收起整链。
namespace {
class MenuKeyFilter final : public wxEventFilter {
public:
    int FilterEvent(wxEvent& ev) override
    {
        UiMenuPopup* root = UiMenuPopup::root_popup();
        if (!root) return Event_Skip;
        const wxEventType t = ev.GetEventType();
        if (t == wxEVT_LEFT_DOWN || t == wxEVT_RIGHT_DOWN) {
            wxWindow* win = wxDynamicCast(ev.GetEventObject(), wxWindow);
            if (!win) return Event_Skip;
            if (UiMenuPopup::chain_contains(win)) return Event_Skip;
            // 顶栏下拉：顶栏点击交给它自己切换/收起菜单；右键菜单锚点（画布等）
            // 按普通外部点击处理，收起但不吸收（原生右键菜单同）。
            if (win == root->anchor_window() && wxDynamicCast(win, UiMenuBar))
                return Event_Skip;
            root->CloseChain();
            // 右键事件不吸收：关闭旧菜单后，让事件继续传播到右键处理器弹出新菜单。
            // 左键事件吸收：原生菜单语义，点击外部关闭菜单后不再触发其他动作。
            return (t == wxEVT_RIGHT_DOWN) ? Event_Skip : Event_Processed;
        }
        if (t != wxEVT_CHAR_HOOK) return Event_Skip;
        wxWindow* win = wxDynamicCast(ev.GetEventObject(), wxWindow);
        if (UiMenuPopup::chain_contains(win)) return Event_Skip;   // 平台可聚焦时走自身处理器
        UiMenuPopup* deepest = root;
        while (deepest->child_popup()) deepest = deepest->child_popup();
        deepest->ForwardKey(static_cast<wxKeyEvent&>(ev));
        return Event_Processed;
    }
};

MenuKeyFilter g_key_filter;
int g_filter_refs = 0;

} // namespace

void menu_filter_acquire()
{
    // 引用计数：弹层链重建/切换时可能短暂存在多层挂接，若无计数旧层的
    // release 会把新层仍需的过滤器摘掉。
    if (g_filter_refs++ == 0)
        wxEvtHandler::AddFilter(&g_key_filter);
}

void menu_filter_release()
{
    if (g_filter_refs <= 0) return;
    if (--g_filter_refs == 0)
        wxEvtHandler::RemoveFilter(&g_key_filter);
}

// ---------------------------------------------------------------------------
// 公共入口
// ---------------------------------------------------------------------------
namespace uimenu {

wxChar mnemonic_of(const wxString& raw) { return mnemonic_char(raw); }

void popup(wxWindow* anchor, wxMenu* menu, const wxPoint& screenPos, bool takeOwnership)
{
    if (!anchor || !menu) {
        if (takeOwnership) delete menu;
        return;
    }
    auto* p = new UiMenuPopup(anchor, menu, takeOwnership, true, nullptr);
    p->ShowAt(wxRect(screenPos, wxSize(0, 0)), false);
}

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
// 测试探针：弹层是独立顶层窗口，本机桌面级抓图不可用（PrintWindow / wxScreenDC
// 都拿不到内容），只能像 TocListView::SaveHoverProbe 那样从自己的 client DC 合成。
wxWindow* root_popup_window()
{
    UiMenuPopup* p = UiMenuPopup::root_popup();
    if (!p) return nullptr;
    while (UiMenuPopup* child = p->child_popup()) p = child;
    return p;
}

bool save_probe(const char* utf8Path)
{
    UiMenuPopup* p = UiMenuPopup::root_popup();
    if (!p) return false;
    while (UiMenuPopup* child = p->child_popup()) p = child;
    const wxSize sz = p->GetClientSize();
    if (sz.x <= 0 || sz.y <= 0) return false;

    const double scale = plat::ui_scale_factor() > 0 ? plat::ui_scale_factor() : 1.0;
    const int devW = static_cast<int>(std::lround(sz.x * scale));
    const int devH = static_cast<int>(std::lround(sz.y * scale));
    wxBitmap bmp(devW, devH, 24);
    {
        wxMemoryDC mem;
        mem.SelectObject(bmp);
        mem.SetContentScale(scale);
        for (int i = 0; i < 3; ++i) {
            p->Refresh(false);
            p->Update();
            if (wxTheApp) wxTheApp->Yield(true);
            wxMilliSleep(20);
        }
        wxClientDC cdc(p);
        mem.Blit(0, 0, sz.x, sz.y, &cdc, 0, 0);
        mem.SelectObject(wxNullBitmap);
    }
    return bmp.SaveFile(wxString::FromUTF8(utf8Path));
}
#endif  // SR_ENABLE_TEST_HOOKS

void close_all()
{
    if (UiMenuPopup* root = UiMenuPopup::root_popup()) root->CloseChain();
}

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
// 取证：当前存活弹层（含孤儿）的一屏状态。判据「同一时刻可见弹层数」就取 shown。
std::string live_state()
{
    std::string out;
    const auto& v = UiMenuPopup::live();
    int shown = 0;
    for (UiMenuPopup* p : v) if (p && p->IsShown()) ++shown;
    const UiMenuPopup::SwitchRec& rec = UiMenuPopup::switch_rec();
    out += "live=" + std::to_string(v.size()) + " shown=" + std::to_string(shown) +
           " sw_total=" + std::to_string(rec.total) + " sw_resized=" + std::to_string(rec.resized) +
           " sw_hide_reopen=" + std::to_string(rec.hide_reopen) +
           " sw_covered=" + std::to_string(rec.covered) +
           " sw_update_pending=" + std::to_string(rec.last_update_pending) +
           " last_old=" + std::to_string(rec.last_old.x) + "," + std::to_string(rec.last_old.y) +
           "," + std::to_string(rec.last_old.width) + "x" + std::to_string(rec.last_old.height) +
           " last_new=" + std::to_string(rec.last_new.x) + "," + std::to_string(rec.last_new.y) +
           "," + std::to_string(rec.last_new.width) + "x" + std::to_string(rec.last_new.height) +
           "\n";
    int i = 0;
    for (UiMenuPopup* p : v) {
        if (!p) continue;
        const wxRect r = p->GetScreenRect();
        out += "p" + std::to_string(i++) + " shown=" + std::to_string(p->IsShown() ? 1 : 0) +
               " x=" + std::to_string(r.x) + " y=" + std::to_string(r.y) +
               " w=" + std::to_string(r.width) + " h=" + std::to_string(r.height) +
               " rows=" + std::to_string(p->MenuItemCount()) + "\n";
    }
    return out;
}

wxRect last_switch_old() { return UiMenuPopup::switch_rec().last_old; }

// 取证：对根弹层的第 row 行「悬停」（走 OpenSubmenu/CloseChild 同一条路径）
bool hover_root_row(int row)
{
    UiMenuPopup* p = UiMenuPopup::root_popup();
    if (!p) return false;
    p->HoverOpenSubmenu(row);
    if (wxTheApp) wxTheApp->Yield(true);
    return true;
}
#endif  // SR_ENABLE_TEST_HOOKS

} // namespace uimenu

// 测试钩子：当前弹层链的根/最深层窗口（无则 nullptr）。MSW 上 wxPopupWindow
// 是桌面子窗、不进 wxTopLevelWindows，TestHooks 无法枚举，故由此处直取。
wxWindow* uimenu_test_popup(bool deepest)
{
    UiMenuPopup* p = UiMenuPopup::root_popup();
    if (!p) return nullptr;
    if (deepest)
        while (p->child_popup()) p = p->child_popup();
    return p;
}

// ---------------------------------------------------------------------------
// 顶栏
// ---------------------------------------------------------------------------
UiMenuBar::UiMenuBar(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
              wxBORDER_NONE | wxWANTS_CHARS)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetFont(menu_text_font(this));
    SetCanFocus(true);
    Bind(wxEVT_PAINT, &UiMenuBar::OnPaint, this);
    Bind(wxEVT_LEFT_DOWN, &UiMenuBar::OnDown, this);
    Bind(wxEVT_MOTION, &UiMenuBar::OnMotion, this);
    Bind(wxEVT_LEAVE_WINDOW, &UiMenuBar::OnLeave, this);
    Bind(wxEVT_KEY_DOWN, &UiMenuBar::OnKey, this);
    Bind(wxEVT_SIZE, &UiMenuBar::OnSize, this);
}

wxSize UiMenuBar::DoGetBestSize() const
{
    return wxSize(-1, FromDIP(kMenuRowDip));
}

void UiMenuBar::SetModel(wxMenuBar* bar)
{
    m_bar = bar;
    // Alt 按下/松开要把顶栏重画成助记态（spec §13）。按键落在焦点窗口上，这里挂在
    // 顶层窗口上接住冒泡；用弱引用捕获自己，退出顺序里顶栏先于 frame 释放也安全。
    if (wxWindow* top = wxGetTopLevelParent(this)) {
        if (m_keyWatch.get() != top) {
            m_keyWatch = top;
            wxWeakRef<wxWindow> self(this);
            const auto sink = [self](wxKeyEvent& e) {
                e.Skip();
                if (UiMenuBar* b = wxDynamicCast(self.get(), UiMenuBar)) b->SyncMnemonicVisual();
            };
            top->Bind(wxEVT_KEY_DOWN, sink);
            top->Bind(wxEVT_KEY_UP, sink);
        }
    }
    Rebuild();
    SyncMnemonicVisual();
}

void UiMenuBar::SyncMnemonicVisual()
{
    const bool v = MnemonicVisible();
    if (v == m_mnShown) return;
    m_mnShown = v;
    Refresh(false);
}

// 顶级标签的两种形态：常态剥掉助记符（"文件"），助记态带上（"文件(F)"）。
// 宽度按助记态算，两种形态共用同一个矩形——按 Alt 时条目**不跳位**（原生行为会跳，
// 这里刻意不跳：飘一下的 chrome 比省下的 10 DIP 难看）。
namespace {

struct MnSplit {
    wxString plain;
    wxString withMn;
    int mnIndex = -1;
};

MnSplit split_mnemonic(const wxString& raw)
{
    MnSplit out;
    out.plain = raw;
    out.withMn = raw;
    // 形态一："文件(&F)" —— 剥掉整个括号组，助记态原样保留。
    for (size_t i = 0; i + 3 < raw.length(); ++i) {
        if (raw[i] != wxT('(') || raw[i + 1] != wxT('&') || raw[i + 3] != wxT(')')) continue;
        const wxChar c = raw[i + 2];
        if (c >= 128 || !std::isalpha(static_cast<int>(c))) continue;
        // 助记态去掉 '&'：原生外观是「文件(F)」+ F 下划线，不是「文件(&F)」。
        out.plain = raw.Left(i);
        out.withMn = raw.Left(i) + wxT("(") + wxString(c) + wxT(")");
        out.mnIndex = static_cast<int>(i) + 1;
        return out;
    }
    // 形态二："&File" —— 去掉 '&'，下划线落在该字母上。
    out.plain.clear();
    out.withMn.clear();
    out.mnIndex = -1;
    for (size_t i = 0; i < raw.length(); ++i) {
        if (raw[i] == wxT('&') && i + 1 < raw.length() && raw[i + 1] != wxT('&')) {
            out.mnIndex = static_cast<int>(out.plain.length());
            out.withMn += raw[i + 1];
            out.plain += raw[i + 1];
            ++i;
            continue;
        }
        if (raw[i] == wxT('&')) continue;   // "&&" 转义
        out.withMn += raw[i];
        out.plain += raw[i];
    }
    return out;
}

} // namespace

void UiMenuBar::Rebuild()
{
    m_entries.clear();
    m_hover = -1;
    if (m_bar) {
        wxClientDC dc(this);
        dc.SetFont(GetFont());
        int x = FromDIP(6);                 // spec §13：左内边距 6
        const int pad = FromDIP(10);        // 项内水平内边距 10
        for (size_t i = 0; i < m_bar->GetMenuCount(); ++i) {
            Entry e;
            const MnSplit sp = split_mnemonic(m_bar->GetMenuLabel(i));
            e.text = sp.plain;
            e.mnText = sp.withMn;
            e.mnIndex = sp.mnIndex;
            e.mnemonic = uimenu::mnemonic_of(m_bar->GetMenuLabel(i));
            const wxSize ts = dc.GetTextExtent(e.mnText);
            e.rect = wxRect(x, 0, ts.x + pad * 2, FromDIP(kMenuRowDip));
            x += e.rect.width;
            m_entries.push_back(e);
        }
    }
    Refresh(false);
}

bool UiMenuBar::MnemonicVisible() const
{
    // spec §13：默认隐藏；按住 Alt（SDL 修饰键实读）、顶栏有焦点、菜单已展开时显示。
    return m_mnForced || HasFocus() || m_open >= 0 || wxGetKeyState(WXK_ALT);
}

void UiMenuBar::SetMnemonicVisibleForProbe(bool on)
{
    m_mnForced = on;
    Refresh(false);
}

std::string UiMenuBar::ProbeBar() const
{
    std::string out;
    out += "h_dip=" + std::to_string(FromDIP(kMenuRowDip)) + "\n";
    out += "h_px=" + std::to_string(GetSize().y) + "\n";
    out += "text_dip=" + std::to_string(kMenuTextDip) + "\n";
    out += "font_px=" + std::to_string(GetFont().GetPixelSize().y) + "\n";
    out += "mn_visible=" + std::string(MnemonicVisible() ? "1" : "0") + "\n";
    out += "top_count=" + std::to_string(m_entries.size()) + "\n";
    for (size_t i = 0; i < m_entries.size(); ++i) {
        const Entry& e = m_entries[i];
        out += "top" + std::to_string(i) + " plain=[" + std::string(e.text.utf8_str()) +
               "] mn=[" + std::string(e.mnText.utf8_str()) + "] mn_idx=" +
               std::to_string(e.mnIndex) + " x=" + std::to_string(e.rect.x) +
               " w=" + std::to_string(e.rect.width) + "\n";
    }
    return out;
}

void UiMenuBar::OnSize(wxSizeEvent& e)
{
    // 高度固定：重排文字垂直居中依赖固定行高，这里仅刷新。
    Refresh(false);
    e.Skip();
}

void UiMenuBar::FocusBar()
{
    SetFocus();
    // 原生语义：F10 总是从第一个顶级菜单开始（不受鼠标上次悬停影响）。
    if (!m_entries.empty()) m_hover = 0;
    Refresh(false);
}

int UiMenuBar::HitTest(const wxPoint& screenPt) const
{
    const wxPoint p = ScreenToClient(screenPt);
    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
        if (m_entries[static_cast<size_t>(i)].rect.Contains(p)) return i;
    return -1;
}

int UiMenuBar::MnemonicIndex(wxChar upper) const
{
    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
        if (m_entries[static_cast<size_t>(i)].mnemonic == upper) return i;
    return -1;
}

void UiMenuBar::ToggleMenu(int index)
{
    if (m_popup && index == m_open) {
        CloseMenu();
        return;
    }
    OpenMenu(index);
}

void UiMenuBar::OpenMenu(int index)
{
    if (!m_bar || index < 0 || index >= static_cast<int>(m_entries.size())) return;
    UiMenuPopup* old = m_popup;
    m_popup = nullptr;
    m_open = -1;
    wxMenu* menu = m_bar->GetMenu(static_cast<size_t>(index));
    if (!menu) {
        if (old) old->CloseChain();
        Refresh(false);
        return;
    }
    // 其它来源的弹层（右键菜单等）不参与接力，直接收起。
    if (UiMenuPopup::root_popup() && UiMenuPopup::root_popup() != old)
        uimenu::close_all();
    if (old && UiMenuPopup::root_popup() != old) old = nullptr;
    if (OnBeforeOpen) OnBeforeOpen(menu);
    m_open = index;
    const wxPoint barOrigin = ClientToScreen(wxPoint(0, 0));
    const wxRect anchor(barOrigin.x + m_entries[static_cast<size_t>(index)].rect.x,
                        barOrigin.y, m_entries[static_cast<size_t>(index)].rect.width,
                        GetSize().y);
    // 已有顶级弹层则原地换绑菜单（同一窗口、同一帧重画）：不销毁重建、不在
    // 新旧之间留空窗，消除悬停切换顶级菜单时的闪烁与焦点来回。
    if (old) {
        m_popup = old;
        old->SwitchAt(menu, anchor, false);
        Refresh(false);
        return;
    }
    UiMenuPopup* popup = new UiMenuPopup(this, menu, false, true,
        [this](UiMenuPopup* p) { if (p == m_popup) PopupClosed(); });
    popup->SetMnemonicSink([this](wxChar c) {
        const int i = MnemonicIndex(c);
        if (i >= 0) OpenMenu(i);
    });
    m_popup = popup;
    popup->ShowAt(anchor, false);
    Refresh(false);
}

void UiMenuBar::CloseMenu()
{
    if (!m_popup) return;
    UiMenuPopup* p = m_popup;
    m_popup = nullptr;
    m_open = -1;
    p->CloseChain();
    Refresh(false);
}

void UiMenuBar::PopupClosed()
{
    m_popup = nullptr;
    m_open = -1;
    Refresh(false);
}

void UiMenuBar::OnPaint(wxPaintEvent&)
{
    wxAutoBufferedPaintDC dc(this);
    const theme::ThemeTokens& tk = theme::current();
    const wxSize sz = GetClientSize();
    // 顶栏恒常不透明：滚动不改变 chrome 的任何颜色（用户明确否掉了 chrome 淡出）。
    dc.SetBackground(wxBrush(rgba(tk.window_bg)));
    dc.Clear();
    dc.SetFont(GetFont());

    // spec §13：常态文字 ink2，hover / 打开时 ink；hover 底与打开态底都由
    // hover_bg / border 都是存好的 token（混合比例在主题模块里算一次），绘制点不挑 hex。
    const wxColour cIdle = rgba(tk.text_secondary);
    const wxColour cHotText = rgba(tk.text_primary);
    // hover 底 = hover_bg（中性叠色，不再混强调色）；打开态底 = border（border_subtle）。
    const wxColour cHoverBg = rgba(tk.hover_bg);
    const wxColour cOpenBg = rgba(tk.border);
    const wxColour cFocus = rgba(tk.focus_ring);
    const bool showMn = MnemonicVisible();
    const int midY = sz.y / 2;
    const int pillY = FromDIP(2);                 // 上下内缩 2 → 胶囊高 24（28 - 4）
    const int pillH = std::max(0, sz.y - FromDIP(4));
    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i) {
        const Entry& e = m_entries[static_cast<size_t>(i)];
        const bool active = (i == m_open);
        const bool hover = (i == m_hover);
        if (active || hover) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(active ? cOpenBg : cHoverBg));
            dc.DrawRoundedRectangle(e.rect.x + FromDIP(2), pillY,
                                    std::max(0, e.rect.width - FromDIP(4)), pillH, FromDIP(4));
        }
        const wxString shown = showMn ? e.mnText : e.text;
        const int tw = dc.GetTextExtent(shown).x;
        dc.SetTextForeground(active || hover ? cHotText : cIdle);
        const int tx = e.rect.x + (e.rect.width - tw) / 2;
        const int ty = midY - dc.GetCharHeight() / 2;
        dc.DrawText(shown, tx, ty);
        if (showMn && e.mnIndex >= 0 && e.mnIndex < static_cast<int>(shown.length())) {
            // 助记字母下划线：用同一份字体量前缀宽，位置与字形同尺（不另设公式）。
            const int x0 = tx + dc.GetTextExtent(shown.Left(static_cast<size_t>(e.mnIndex))).x;
            const int x1 = tx + dc.GetTextExtent(shown.Left(static_cast<size_t>(e.mnIndex) + 1)).x;
            // 压到字符框下沿之下 1px：贴着字形底缘时（F 的下横）会连成一条粗杠。
            const int uy = ty + dc.GetCharHeight();
            dc.SetPen(wxPen(active || hover ? cHotText : cIdle, 1));
            dc.DrawLine(x0, uy, std::max(x0 + 1, x1 - 1), uy);
        }
    }
    // 底部分隔线
    dc.SetPen(wxPen(rgba(tk.border)));
    dc.DrawLine(0, sz.y - 1, sz.x, sz.y - 1);
    // 键盘焦点提示（F10 进入顶栏后）
    if (HasFocus() && m_hover >= 0 && m_hover < static_cast<int>(m_entries.size())) {
        const wxRect& r = m_entries[static_cast<size_t>(m_hover)].rect;
        dc.SetPen(wxPen(cFocus, std::max(1, FromDIP(2))));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRectangle(r.x + FromDIP(2), FromDIP(3), r.width - FromDIP(4), sz.y - FromDIP(7));
    }
}

void UiMenuBar::OnDown(wxMouseEvent& e)
{
    const int idx = HitTest(ClientToScreen(e.GetPosition()));
    if (idx >= 0) ToggleMenu(idx);
    e.Skip();
}

void UiMenuBar::OnMotion(wxMouseEvent& e)
{
    const int idx = HitTest(ClientToScreen(e.GetPosition()));
    const bool changed = idx != m_hover;
    if (changed) {
        m_hover = idx;
        Refresh(false);
    }
    // 菜单展开时鼠标回移到顶栏 → 切到该顶级菜单（对齐原生行为）。
    if (m_popup && idx >= 0 && idx != m_open) OpenMenu(idx);
    e.Skip();
}

void UiMenuBar::OnLeave(wxMouseEvent& e)
{
    if (m_hover >= 0 && !m_popup) {
        m_hover = -1;
        Refresh(false);
    }
    e.Skip();
}

void UiMenuBar::OnKey(wxKeyEvent& e)
{
    const int n = static_cast<int>(m_entries.size());
    if (n == 0) { e.Skip(); return; }
    switch (e.GetKeyCode()) {
    case WXK_ESCAPE:
        m_hover = -1;
        if (wxWindow* t = wxGetTopLevelParent(this)) t->SetFocus();
        Refresh(false);
        return;
    case WXK_LEFT:
    case WXK_NUMPAD_LEFT:
        m_hover = m_hover <= 0 ? n - 1 : m_hover - 1;
        Refresh(false);
        return;
    case WXK_RIGHT:
    case WXK_NUMPAD_RIGHT:
        m_hover = m_hover < 0 || m_hover >= n - 1 ? 0 : m_hover + 1;
        Refresh(false);
        return;
    case WXK_DOWN:
    case WXK_NUMPAD_DOWN:
    case WXK_RETURN:
    case WXK_NUMPAD_ENTER:
    case WXK_SPACE:
        if (m_hover < 0) m_hover = 0;
        OpenMenu(m_hover);
        return;
    default:
        if (e.GetKeyCode() >= WXK_F1 && e.GetKeyCode() <= WXK_F12) {
            if (m_globalKeySink && m_globalKeySink(e)) return;
        }
        if (e.GetKeyCode() < 128) {
            const wxChar uc = static_cast<wxChar>(
                std::toupper(static_cast<int>(e.GetKeyCode())));
            const int idx = MnemonicIndex(uc);
            if (idx >= 0) { OpenMenu(idx); return; }
        }
        e.Skip();
        return;
    }
}
