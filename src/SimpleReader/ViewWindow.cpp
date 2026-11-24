#include "ViewWindow.h"

int g_frame_count = 0;   // B8：唯一定义（原 Constants.h static 每 TU 一份）；B2 中性 int

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <regex>
#include <share.h>

#include "Lang.h"
#include "Theme.h"       // ui-spec §4.3：查找条背景/边框跟随主题
#include "SimpleContainer.h"
#include "AppStates.h"   // B4：g_states.homeActive/isLoaded 守卫
#include "VirtualDoc.h"
#include "ToolsWin.h"   // E2：原 main.h 依赖换为平台件声明（SetStatus/Tick/OnScrollTimer 等）
#include "DJVUBook.h"   // DjVuBook dynamic_cast（原经 main.h 引入）
#include "HomePage.h"    // B4：首页伪书双击打开回调

// 定义于 VirtualDoc.cpp：保护 VirtualDoc::m_blocks / m_height 的跨线程状态锁
extern std::mutex g_vdStateMtx;

// B1：ColorRGBA8 token → COLORREF（GDI 使用处转换；头文件不依赖 Windows.h）
static inline COLORREF cr(const ColorRGBA8& c)
{
    return static_cast<COLORREF>(colorref_from_rgba8(c));
}

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_DPICHANGED_AFTERPARENT
#define WM_DPICHANGED_AFTERPARENT 0x02E3
#endif

// C-5：当前 litehtml 派发命中章的全局前缀（章局部坐标 → 全局文档 y 的偏移）。
// litehtml 的 redraw 回调无章上下文，redraw_box 是章局部坐标；派发点（down/up/
// move）在调 doc->on_* 前记录命中章 prefix（= 全局 y - 章局部 y），单文档模式恒 0。
// WM_MOUSELEAVE 等无派发上下文的路径沿用最后一次 hover 章——leave 仅对
// m_over_element 非空的章产生回调，与最后派发章一致。
static std::atomic<float> g_redrawPrefix{ 0.0f };

// ---------- 查找栏（Ctrl+F）：章内查找 + F2.2 全书后台搜索/结果浮窗 ----------
static HWND      g_hFindEdit = nullptr;
static HWND      g_hFindBtn = nullptr;
static WNDPROC   g_findEditProc = nullptr;
// F2.2 新增：浮层宿主 popup + 大小写(Aa)/正则(.*)/全书 三开关 + 结果浮层列表
static HWND      g_hFindPopup = nullptr;
static HWND      g_hFindCase = nullptr;
static HWND      g_hFindRe = nullptr;
static HWND      g_hFindBook = nullptr;
static HWND      g_hFindList = nullptr;
static std::vector<SearchHit> g_findHits;   // 浮层数据源（与 WM_SEARCH_UPDATE 同步）
static bool      g_findListShown = false;
// ui-spec §4.2：结果浮层悬停行跟踪（子类化记录，自绘时取 token 底色）
static WNDPROC   g_findListProc = nullptr;
static int       g_findHover = -1;

// ui-spec §3.1/§4.3：查找条 4pt 网格常量（100% DPI 基准）
namespace findbar_spec {
    constexpr int POPUP_W       = 496;   // 4×124（原 492）
    constexpr int POPUP_H_FOLD  = 40;    // 4×10（原 42）
    constexpr int POPUP_H_EXPAND= 296;   // 4×74（原 292）
    constexpr int CTRL_H        = 32;    // 编辑框/按钮齐高（原 26）
    constexpr int GAP           = 8;     // 控件间距 4×2（原 4）
    constexpr int ROW_Y         = 4;     // = GAP，垂直内边距
    constexpr int LIST_H        = 240;
}

static void find_perform(HWND view);
static void find_book_search(HWND view);
static void find_bar_toggle(HWND view);
static void find_bar_reposition(HWND view);
static void find_list_refresh();

// 高亮矩形补绘定时器：锚点定位帧的下一帧才绘制选区矩形（present 尾部才计算
// m_sel_rects，当帧已换页）；由 RenderHost（跨章）与本文件（同章）各置一次。
// ID 与 RenderHost.cpp 共用 ViewWindow.h 的 SR_FIND_HL_TIMER。
static constexpr UINT_PTR FIND_HL_TIMER_ID = SR_FIND_HL_TIMER;

static bool find_ctrl_checked(HWND h)
{
    return h && SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

// %1/%2/%3 占位替换（search.progress 等格式词条）
static std::wstring find_fmt(const wchar_t* tpl, const std::wstring& a,
                             const std::wstring& b, const std::wstring& c)
{
    std::wstring s = tpl;
    auto rep = [&s](const std::wstring& k, const std::wstring& v) {
        for (size_t p = s.find(k); p != std::wstring::npos; p = s.find(k, p + v.size()))
            s.replace(p, k.size(), v);
    };
    rep(L"%1", a); rep(L"%2", b); rep(L"%3", c);
    return s;
}

// 查找条 host bg 画刷：主题变化时惰性重建（ui-spec §2.1 token 化）
static HBRUSH findbar_bg_brush()
{
    static HBRUSH s_brush = nullptr;
    static COLORREF s_color = static_cast<COLORREF>(-1);
    const COLORREF c = cr(theme::current().window_bg);
    if (!s_brush || s_color != c)
    {
        if (s_brush) DeleteObject(s_brush);
        s_brush = CreateSolidBrush(c);
        s_color = c;
    }
    return s_brush;
}

// 浮层宿主（popup）：D2D flip 交换链的 present 会盖掉父窗口的原生子控件
//（Tooltip/ImageView 同样用 popup 悬浮），查找条与结果列表统一挂在 popup 上；
// 控件通知/自绘/着色消息（WM_COMMAND/WM_DRAWITEM/WM_CTLCOLOR*）转发给
// ViewWndProc 统一按主题 token 处理（ui-spec §2.1/§4.3）。
static LRESULT CALLBACK FindBarHostProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (g_hView)
    {
        if (m == WM_COMMAND || m == WM_DRAWITEM)
            return SendMessageW(g_hView, m, w, l);
        if (m == WM_CTLCOLOREDIT || m == WM_CTLCOLORLISTBOX ||
            m == WM_CTLCOLORBTN || m == WM_CTLCOLORSTATIC)
            return SendMessageW(g_hView, m, w, l);
        if (m == WM_ERASEBKGND)
        {
            // ui-spec §4.3：popup 背景跟随主题（类画刷只在注册时取一次，
            // 主题切换后由这里按当前 token 重刷）
            RECT rc{};
            GetClientRect(h, &rc);
            HBRUSH br = findbar_bg_brush();
            FillRect(reinterpret_cast<HDC>(w), &rc, br);
            return 1;
        }
        if (m == WM_PAINT)
        {
            // ui-spec §4.3：1px border token 描边（WS_BORDER 的系统灰已去除）
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(h, &ps);
            RECT rc{};
            GetClientRect(h, &rc);
            HBRUSH br = findbar_bg_brush();
            FillRect(dc, &rc, br);
            HBRUSH bBr = CreateSolidBrush(cr(theme::current().border));
            FrameRect(dc, &rc, bBr);
            DeleteObject(bBr);
            EndPaint(h, &ps);
            return 0;
        }
    }
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK FindEditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN)
    {
        if (w == VK_RETURN) {
            if (find_ctrl_checked(g_hFindBook)) find_book_search(nullptr);
            else find_perform(nullptr);
            return 0;
        }
        if (w == VK_ESCAPE) { find_bar_toggle(nullptr); return 0; }
    }
    return CallWindowProcW(g_findEditProc, h, m, w, l);
}

// ---------- ui-spec §4.1/§4.2 自绘辅助（颜色一律取 theme token，零硬编码） ----

// base 与 over 按 pct_over% 不透明度混合（用于 selection 15%/20% 这类半透明态）
static COLORREF sr_blend(COLORREF base, COLORREF over, int pct_over)
{
    const auto ch = [pct_over](int a, int b) {
        const int v = a + (b - a) * pct_over / 100;
        return v < 0 ? 0 : (v > 255 ? 255 : v);
    };
    return RGB(ch(GetRValue(base), GetRValue(over)),
               ch(GetGValue(base), GetGValue(over)),
               ch(GetBValue(base), GetBValue(over)));
}

// 按钮自绘（ui-spec §4.1）：4 DIP 圆角、悬停 hover_bg + accent 边框、
// 按下 selection_bg 15%、焦点环 2px accent 40%；主按钮 accent 底 + 白字。
static void draw_spec_button(const DRAWITEMSTRUCT* dis, bool primary)
{
    const theme::ThemeTokens& t = theme::current();
    const UINT dpi = GetDpiForWindow(dis->hwndItem);
    const auto dp = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
    const bool hot   = (dis->itemState & ODS_HOTLIGHT) != 0;
    const bool down  = (dis->itemState & ODS_SELECTED) != 0;
    const bool focus = (dis->itemState & ODS_FOCUS) != 0;
    const bool dised = (dis->itemState & ODS_DISABLED) != 0;

    COLORREF bg, fg, edge;
    if (primary)
    {
        bg = cr(t.accent);
        if (down)      bg = sr_blend(bg, RGB(0, 0, 0), 15);
        else if (hot)  bg = sr_blend(bg, RGB(255, 255, 255), 15);
        fg = RGB(255, 255, 255);            // spec：主按钮白字
        edge = bg;                           // 主按钮无边框
    }
    else
    {
        bg = cr(t.window_bg);
        if (down)      bg = sr_blend(cr(t.window_bg), cr(t.selection_bg), 15);
        else if (hot)  bg = cr(t.hover_bg);
        fg = dised ? sr_blend(cr(t.text_primary), cr(t.window_bg), 70) : cr(t.text_primary);
        edge = dised ? sr_blend(cr(t.border), cr(t.window_bg), 70) : cr(t.border);
        if (hot && !down) edge = cr(t.accent);   // 悬停态：accent 边框
    }

    HDC dc = dis->hDC;
    RECT rc = dis->rcItem;
    HBRUSH bgBr = CreateSolidBrush(bg);
    HPEN edgePen = CreatePen(PS_SOLID, 1, edge);
    HGDIOBJ ob = SelectObject(dc, bgBr);
    HGDIOBJ op = SelectObject(dc, edgePen);
    const int rad = dp(4);
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, rad, rad);

    wchar_t txt[128]{};
    GetWindowTextW(dis->hwndItem, txt, 127);
    HFONT fnt = reinterpret_cast<HFONT>(SendMessageW(dis->hwndItem, WM_GETFONT, 0, 0));
    HGDIOBJ of = fnt ? SelectObject(dc, fnt) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    RECT rt = rc;
    DrawTextW(dc, txt, -1, &rt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (of) SelectObject(dc, of);

    if (focus)   // 焦点环：2px accent 40%（键盘导航可见，WCAG）
    {
        HPEN fp = CreatePen(PS_SOLID, dp(2), sr_blend(bg, cr(t.accent), 40));
        HGDIOBJ ofp = SelectObject(dc, fp);
        HGDIOBJ ob2 = SelectObject(dc, GetStockObject(NULL_BRUSH));
        RECT rf{ rc.left + 1, rc.top + 1, rc.right - 1, rc.bottom - 1 };
        RoundRect(dc, rf.left, rf.top, rf.right, rf.bottom, rad, rad);
        SelectObject(dc, ob2);
        SelectObject(dc, ofp);
        DeleteObject(fp);
    }

    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(bgBr);
    DeleteObject(edgePen);
}

// 复选开关自绘（ui-spec §4.1/§4.3）：13 DIP 方框 + accent 选中态 + 悬停 hover_bg
static void draw_find_checkbox(const DRAWITEMSTRUCT* dis)
{
    const theme::ThemeTokens& t = theme::current();
    const UINT dpi = GetDpiForWindow(dis->hwndItem);
    const auto dp = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
    const bool hot     = (dis->itemState & ODS_HOTLIGHT) != 0;
    const bool down    = (dis->itemState & ODS_SELECTED) != 0;
    const bool focus   = (dis->itemState & ODS_FOCUS) != 0;
    const bool checked = SendMessageW(dis->hwndItem, BM_GETCHECK, 0, 0) == BST_CHECKED;

    HDC dc = dis->hDC;
    RECT rc = dis->rcItem;
    COLORREF bg = cr(t.window_bg);
    if (down)      bg = sr_blend(cr(t.window_bg), cr(t.selection_bg), 15);
    else if (hot)  bg = cr(t.hover_bg);
    HBRUSH bgBr = CreateSolidBrush(bg);
    FillRect(dc, &rc, bgBr);
    DeleteObject(bgBr);

    // 方框（13 DIP，垂直居中）：选中 accent 底 + 白勾，未选 border 描边
    const int bs = dp(13);
    RECT bx{ rc.left, (rc.top + rc.bottom - bs) / 2, rc.left + bs, (rc.top + rc.bottom + bs) / 2 };
    if (checked)
    {
        HBRUSH fill = CreateSolidBrush(cr(t.accent));
        HGDIOBJ ob = SelectObject(dc, fill);
        HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        Rectangle(dc, bx.left, bx.top, bx.right + 1, bx.bottom + 1);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(fill);
        // 白色对勾（折线）
        const int pad = dp(2);
        const int bw = bx.right - bx.left - pad * 2;
        const int bh = bx.bottom - bx.top - pad * 2;
        HPEN cp = CreatePen(PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, dp(2),
            RGB(255, 255, 255));
        HGDIOBJ oc = SelectObject(dc, cp);
        MoveToEx(dc, bx.left + pad + bw * 20 / 100, bx.top + pad + bh * 55 / 100, nullptr);
        LineTo(dc, bx.left + pad + bw * 40 / 100, bx.top + pad + bh * 80 / 100);
        LineTo(dc, bx.left + pad + bw * 82 / 100, bx.top + pad + bh * 15 / 100);
        SelectObject(dc, oc);
        DeleteObject(cp);
    }
    else
    {
        HPEN boxPen = CreatePen(PS_SOLID, 1, cr(t.border));
        HBRUSH boxBr = CreateSolidBrush(cr(t.window_bg));
        HGDIOBJ ob = SelectObject(dc, boxBr);
        HGDIOBJ op = SelectObject(dc, boxPen);
        Rectangle(dc, bx.left, bx.top, bx.right, bx.bottom);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(boxBr);
        DeleteObject(boxPen);
    }

    // 文字（跟随控件字体，12pt Caption）
    wchar_t txt[64]{};
    GetWindowTextW(dis->hwndItem, txt, 63);
    HFONT fnt = reinterpret_cast<HFONT>(SendMessageW(dis->hwndItem, WM_GETFONT, 0, 0));
    HGDIOBJ of = fnt ? SelectObject(dc, fnt) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, cr(t.text_primary));
    RECT rt{ bx.right + dp(8), rc.top, rc.right, rc.bottom };
    DrawTextW(dc, txt, -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (of) SelectObject(dc, of);

    if (focus)   // 焦点环同按钮
    {
        HPEN fp = CreatePen(PS_SOLID, dp(2), sr_blend(bg, cr(t.accent), 40));
        HGDIOBJ ofp = SelectObject(dc, fp);
        HGDIOBJ ob2 = SelectObject(dc, GetStockObject(NULL_BRUSH));
        RECT rf{ rc.left, rc.top, rc.right - 1, rc.bottom - 1 };
        Rectangle(dc, rf.left, rf.top, rf.right, rf.bottom);
        SelectObject(dc, ob2);
        SelectObject(dc, ofp);
        DeleteObject(fp);
    }
}

// 结果浮层悬停跟踪：WM_MOUSEMOVE/LEAVE 记录行号并重绘（ui-spec §4.2 悬停态）
static LRESULT CALLBACK FindListProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m)
    {
    case WM_MOUSEMOVE:
    {
        TRACKMOUSEEVENT tme{ sizeof(TRACKMOUSEEVENT), TME_LEAVE, h, 0 };
        TrackMouseEvent(&tme);
        POINT pt{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        DWORD idx = static_cast<DWORD>(SendMessageW(h, LB_ITEMFROMPOINT, 0,
            MAKELPARAM(pt.x, pt.y)));
        const int item = HIWORD(idx) ? -1 : static_cast<int>(LOWORD(idx));
        if (item != g_findHover)
        {
            g_findHover = item;
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    }
    case WM_MOUSELEAVE:
        g_findHover = -1;
        InvalidateRect(h, nullptr, FALSE);
        break;
    }
    return CallWindowProcW(g_findListProc, h, m, w, l);
}

static void find_bar_toggle(HWND)
{
    if (!g_hFindEdit)
    {
        // 注册浮层宿主类（一次性）
        static bool s_cls = false;
        if (!s_cls) {
            WNDCLASSW wc{};
            wc.lpfnWndProc = FindBarHostProc;
            wc.hInstance = GetModuleHandle(nullptr);
            // ui-spec §4.3：背景从 COLOR_WINDOW 改为主题 window_bg
            wc.hbrBackground = CreateSolidBrush(cr(theme::current().window_bg));
            wc.lpszClassName = L"SRFindBarHost";
            RegisterClassW(&wc);
            s_cls = true;
        }
        HMODULE hMod = GetModuleHandle(nullptr);
        namespace fs = findbar_spec;
        g_hFindPopup = CreateWindowExW(WS_EX_TOPMOST | WS_EX_CONTROLPARENT,
            L"SRFindBarHost", L"", WS_POPUP,
            0, 0, fs::POPUP_W, fs::POPUP_H_FOLD, ::GetAncestor(g_hView, GA_ROOT), nullptr, hMod, nullptr);
        g_hFindEdit = CreateWindowExW(0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
            0, 0, 240, fs::CTRL_H, g_hFindPopup, (HMENU)1001, hMod, nullptr);
        // ui-spec §4.1/§4.3：开关与按钮改自绘（悬停/按下/焦点态走 token）。
        // 注意：BS_OWNERDRAW 与 BS_AUTOCHECKBOX 不能组合（类型字段互斥），
        // 因此自绘开关的勾选状态由 WM_COMMAND 处理器手动 BM_SETCHECK 切换。
        g_hFindCase = CreateWindowExW(0, L"BUTTON", L"Aa",
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,   // 大小写开关（默认关=不敏感，验收 1）
            0, 0, 40, fs::CTRL_H, g_hFindPopup, (HMENU)1003, hMod, nullptr);
        g_hFindRe = CreateWindowExW(0, L"BUTTON", L".*",
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,   // 正则开关（默认关，验收 1）
            0, 0, 40, fs::CTRL_H, g_hFindPopup, (HMENU)1004, hMod, nullptr);
        g_hFindBook = CreateWindowExW(0, L"BUTTON",
            lang::tr_or("search.book_mode", L"全书"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,   // 全书模式开关（默认关=章内查找）
            0, 0, 64, fs::CTRL_H, g_hFindPopup, (HMENU)1005, hMod, nullptr);
        g_hFindBtn = CreateWindowExW(0, L"BUTTON",
            lang::tr_or("ui.find", L"查找"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            0, 0, 64, fs::CTRL_H, g_hFindPopup, (HMENU)1002, hMod, nullptr);
        g_hFindList = CreateWindowExW(0, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY |
            LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT,
            0, 0, fs::POPUP_W - 16, fs::LIST_H, g_hFindPopup, (HMENU)1006, hMod, nullptr);
        // ui-spec §3.2：查找条字体由 DEFAULT_GUI_FONT 改为自建 12pt（Caption）
        HFONT fnt = CreateFontW(-MulDiv(12, GetDeviceCaps(GetDC(nullptr), LOGPIXELSY), 72),
            0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
            L"Microsoft YaHei UI");
        for (HWND h : { g_hFindEdit, g_hFindCase, g_hFindRe, g_hFindBook,
                        g_hFindBtn, g_hFindList })
            SendMessageW(h, WM_SETFONT, (WPARAM)fnt, TRUE);
        // ui-spec §4.2：行高 36 DIP（随 DPI 缩放；原固定 36 物理像素）
        SendMessageW(g_hFindList, LB_SETITEMHEIGHT, 0,
            MAKELPARAM(MulDiv(36, static_cast<int>(GetDpiForWindow(g_hFindPopup)), 96), 0));
        g_findEditProc = (WNDPROC)SetWindowLongPtrW(g_hFindEdit, GWLP_WNDPROC,
            (LONG_PTR)FindEditProc);
        g_findListProc = (WNDPROC)SetWindowLongPtrW(g_hFindList, GWLP_WNDPROC,
            (LONG_PTR)FindListProc);
        g_findHover = -1;
    }
    const BOOL vis = IsWindowVisible(g_hFindPopup);
    if (vis) {
        // 收起查找条：终止后台搜索并隐藏结果浮层（可取消护栏）
        if (g_vd) g_vd->cancel_search();
        g_findListShown = false;
        ShowWindow(g_hFindPopup, SW_HIDE);
        SetFocus(g_hView);
        return;
    }
    find_bar_reposition(g_hView);
    ShowWindow(g_hFindPopup, SW_SHOWNA);
    SetFocus(g_hFindEdit);
}

// F2.2：wx 壳层入口（OnCharHook Ctrl+F）——焦点在 wx 窗口时由壳调用本函数开查找条；
// 焦点在原生子窗口(ViewWindow)时由 ViewWndProc WM_KEYDOWN 自行处理，避免双重开关
void view_toggle_find_bar()
{
    find_bar_toggle(g_hView);
}

// ui-spec §2.1：主题切换后由壳层调用——popup 是独立顶层窗口，
// 主题切换不会自动失效，这里强制整幅重绘（背景/边框/自绘控件取新 token）
void view_invalidate_find_bar()
{
    if (g_hFindPopup && IsWindow(g_hFindPopup))
        InvalidateRect(g_hFindPopup, nullptr, TRUE);
}

static void find_bar_reposition(HWND view)
{
    if (!g_hFindPopup || !g_hFindEdit) return;
    // popup 贴视区右上角（屏幕坐标）；列表显隐决定 popup 高度
    RECT rc; GetWindowRect(view, &rc);
    namespace fs = findbar_spec;
    const int w = fs::POPUP_W;
    const int h = g_findListShown ? fs::POPUP_H_EXPAND : fs::POPUP_H_FOLD;
    int px = static_cast<int>(rc.right) - fs::GAP - w;
    int py = static_cast<int>(rc.top) + fs::ROW_Y;
    if (px < static_cast<int>(rc.left)) px = static_cast<int>(rc.left);
    MoveWindow(g_hFindPopup, px, py, w, h, TRUE);
    int x = w - fs::GAP;
    auto place = [&x](HWND hC, int cw) {
        x -= cw;
        MoveWindow(hC, x, fs::ROW_Y, cw, fs::CTRL_H, TRUE);
        x -= fs::GAP;
    };
    place(g_hFindBtn, 64);
    place(g_hFindBook, 64);
    place(g_hFindRe, 40);
    place(g_hFindCase, 40);
    place(g_hFindEdit, 240);
    if (g_findListShown)
        MoveWindow(g_hFindList, fs::GAP, fs::ROW_Y + fs::CTRL_H + fs::GAP,
            w - 2 * fs::GAP, h - (fs::ROW_Y + fs::CTRL_H + 2 * fs::GAP), TRUE);
}

static void find_list_refresh()
{
    if (!g_hFindList) return;
    if (!g_findListShown) {
        g_findListShown = true;
        find_bar_reposition(g_hView);
        ShowWindow(g_hFindList, SW_SHOWNA);
        InvalidateRect(g_hView, nullptr, FALSE);
    }
    SendMessageW(g_hFindList, LB_RESETCONTENT, 0, 0);
    wchar_t buf[24];
    for (size_t i = 0; i < g_findHits.size(); ++i) {
        swprintf(buf, 24, L"%u", static_cast<unsigned>(i));
        SendMessageW(g_hFindList, LB_ADDSTRING, 0, (LPARAM)buf);
    }
}

// F2.2 全书搜索入口：正则先本地校验（非法即时报错不崩溃，验收 4），再入 worker
static void find_book_search(HWND view)
{
    if (!g_vd || !g_book || !g_hFindEdit) return;
    wchar_t buf[512] = {};
    GetWindowTextW(g_hFindEdit, buf, 511);
    std::wstring q(buf);
    if (q.empty()) return;
    const bool useRe = find_ctrl_checked(g_hFindRe);
    // 正则编译失败由 worker 统一回退普通模式并置 search.regex_invalid 提示
    //（错误前缀随 WM_SEARCH_UPDATE 持续显示，验收 4：即时报错不崩溃）
    g_vd->request_search(q, useRe, find_ctrl_checked(g_hFindCase));
    find_list_refresh();
    SetStatus(STATUSBAR_INFO, lang::tr_or("search.scanning", L"搜索中…"));
}

static void find_perform(HWND view)
{
    if (!g_cMain || !g_vd || !g_book) return;
    wchar_t buf[512] = {};
    GetWindowTextW(g_hFindEdit, buf, 511);
    std::wstring q(buf);
    if (q.empty()) return;

    // 1) 当前已加载内容内查找（命中即高亮）
    if (g_cMain->find_next(q)) {
        UpdateCache();
        return;
    }

    // 2) DjVu 全文查找（所有页，环绕）→ 跳页 + 锚点定位到词 span →
    //    页面加载完成后由 m_pending_highlight 自动选中并高亮
    if (auto* dj = dynamic_cast<DjVuBook*>(g_book.get())) {
        int page = -1, span_idx = -1;
        int cur = (int)g_vd->get_scroll_position().spine_id;
        if (cur < 0) cur = 0;
        if (dj->find_text(w2a(q), cur, page, span_idx) ||
            dj->find_text(w2a(q), 0, page, span_idx)) {
            g_find_pending = q;
            const std::string anchor = "dj" + std::to_string(page) + "i" +
                                       std::to_string(span_idx);
            g_vd->m_anchor_id = anchor;
            g_vd->OnTreeSelChanged("#page=" + std::to_string(page), anchor);
            return;
        }
    }
    SetStatus(STATUSBAR_INFO, lang::tr_or("search.no_results", L"未找到该文本"));
}

// F12 resize 防抖：拖拽时 WM_SIZE 连发，避免每次销毁重建交换链与图像缓存
static constexpr UINT_PTR RESIZE_DEBOUNCE_TIMER_ID = 0x5A5A;
static constexpr UINT RESIZE_DEBOUNCE_MS = 60;

LRESULT CALLBACK ViewWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_TIMER:
    {
        if (wp == RESIZE_DEBOUNCE_TIMER_ID)
        {
            KillTimer(hwnd, RESIZE_DEBOUNCE_TIMER_ID);
            if (g_cMain)
            {
                RECT rcClient;
                GetClientRect(hwnd, &rcClient);
                g_cMain->resize(rcClient.right, rcClient.bottom);
                UpdateCache();
                InvalidateRect(hwnd, nullptr, TRUE);
            }
        }
        else if (wp == FIND_HL_TIMER_ID)
        {
            // F2.2：搜索跳转高亮矩形补绘——锚点定位帧在 present 尾部才计算
            // m_sel_rects（当帧已换页），单次失效重绘让下一帧把命中高亮画出来
            KillTimer(hwnd, FIND_HL_TIMER_ID);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_SIZE:
    {
        if (g_cMain)
        {
            RECT rcClient;
            GetClientRect(hwnd, &rcClient);   // ← 这才是客户区

            // 尺寸未变直接跳过；变化则防抖合并，60ms 后统一重建
            if (rcClient.right != g_cMain->width() || rcClient.bottom != g_cMain->height())
            {
                SetTimer(hwnd, RESIZE_DEBOUNCE_TIMER_ID, RESIZE_DEBOUNCE_MS, nullptr);
            }
        }
        find_bar_reposition(hwnd);
        return 0;
    }
    case WM_KEYDOWN:
    {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (ctrl && wp == 'F') { find_bar_toggle(hwnd); return 0; }
        if (ctrl && wp == 'C') { if (g_cMain) g_cMain->copy_to_clipboard(); return 0; }
        // P1 分页模式：PgDn/PgUp 翻页
        if (g_cfg.page_mode && (wp == VK_NEXT || wp == VK_PRIOR))
        {
            RECT rcK;
            GetClientRect(hwnd, &rcK);
            g_vd->goto_page(g_vd->paged_current_page() + (wp == VK_NEXT ? 1 : -1));
            g_vd->update_doc(rcK.bottom - rcK.top);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        }
        break;
    }
    case WM_COMMAND:
    {
        const WORD id = LOWORD(wp), code = HIWORD(wp);
        if (code == BN_CLICKED && id == 1002) { find_perform(hwnd); return 0; }
        // 自绘开关无 BS_AUTOCHECKBOX（见 find_bar_toggle 注释），此处手动切换勾选态
        if (code == BN_CLICKED && (id == 1003 || id == 1004 || id == 1005))
        {
            HWND hT = (id == 1003) ? g_hFindCase : (id == 1004) ? g_hFindRe : g_hFindBook;
            const bool on = !find_ctrl_checked(hT);
            SendMessageW(hT, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
            if (id == 1003 || id == 1004)
            {   // 大小写/正则开关：全书模式下按新键重扫（同键有缓存）
                if (find_ctrl_checked(g_hFindBook)) find_book_search(hwnd);
                return 0;
            }
            // 全书模式开关：勾选即搜，取消即停
            if (find_ctrl_checked(g_hFindBook)) find_book_search(hwnd);
            else {
                if (g_vd) g_vd->cancel_search();
                g_findListShown = false;
                ShowWindow(g_hFindList, SW_HIDE);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        if (code == LBN_SELCHANGE && id == 1006)  // 结果浮层：点击跳转到命中位置（验收 1）
        {
            const int sel = (int)SendMessageW(g_hFindList, LB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)g_findHits.size() && g_vd && g_book)
            {
                const SearchHit h = g_findHits[sel];
                g_find_pending = h.match;   // 章装配完成后 present 消费 → 命中高亮
                g_vd->jump_to_search_hit(h);
                SetTimer(hwnd, FIND_HL_TIMER_ID, 260, nullptr);
                InvalidateRect(hwnd, nullptr, TRUE);
            }
            return 0;
        }
        break;
    }
    case WM_SEARCH_UPDATE:
    {
        // F2.2：worker 搜索进度/结果回放（wp=已搜章数，lp=总章数）
        if (!g_vd) return 0;
        const auto prog = g_vd->search_progress();
        g_findHits = g_vd->search_results_snapshot();
        find_list_refresh();
        std::wstring msg;
        if (!prog.error.empty()) msg = prog.error;
        if (prog.total > 0)
        {
            // "已搜 x/y 章，命中 n 处"（验收 2）
            const std::wstring prog1 = find_fmt(
                lang::tr_or("search.progress", L"已搜 %1/%2 章，命中 %3 处"),
                std::to_wstring(prog.done), std::to_wstring(prog.total),
                std::to_wstring(prog.hits));
            if (!msg.empty()) msg += L"；";
            msg += prog1;
            if (prog.truncated)
                msg += L" " + find_fmt(lang::tr_or("search.truncated",
                    L"（命中过多，已截断至 %1 条）"),
                    std::to_wstring((int)g_findHits.size()), L"", L"");
        }
        if (prog.total == 0)
            msg.clear();   // 换书清空（RenderHost on_book_parsed 回放 0/0）
        else if (!prog.running && prog.done >= prog.total &&
                 prog.hits == 0 && prog.error.empty())
            msg = lang::tr_or("search.no_results", L"未找到该文本");
        SetStatus(STATUSBAR_INFO, msg.c_str());
        return 0;
    }
    case WM_DRAWITEM:
    {
        // F2.2：结果浮层自绘——章名行 + 命中上下文行（命中词前置高亮，验收 3）
        // ui-spec §4.1/§4.2：全部颜色改走 theme token，选中/悬停/分隔线按规范
        if (wp == 1006)
        {
            const DRAWITEMSTRUCT* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (dis->CtlType != ODT_LISTBOX ||
                static_cast<size_t>(dis->itemID) >= g_findHits.size())
            { return TRUE; }
            const theme::ThemeTokens& t = theme::current();
            const UINT dpi = GetDpiForWindow(dis->hwndItem);
            const auto dp = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
            const SearchHit& h = g_findHits[dis->itemID];
            const bool sel = (dis->itemState & ODS_SELECTED) != 0;
            const bool hot = !sel && dis->itemID == static_cast<UINT>(g_findHover);
            COLORREF bg = cr(t.window_bg);
            if (sel)      bg = sr_blend(cr(t.window_bg), cr(t.selection_bg), 20);
            else if (hot) bg = cr(t.hover_bg);
            {
                HBRUSH br = CreateSolidBrush(bg);
                FillRect(dis->hDC, &dis->rcItem, br);
                DeleteObject(br);
            }
            // 行分隔线：1px border，最后一行不画
            if (dis->itemID + 1 < g_findHits.size())
            {
                RECT rcDiv = dis->rcItem;
                rcDiv.top = rcDiv.bottom - dp(1);
                rcDiv.left += dp(12);
                rcDiv.right -= dp(12);
                HBRUSH br = CreateSolidBrush(cr(t.border));
                FillRect(dis->hDC, &rcDiv, br);
                DeleteObject(br);
            }
            const COLORREF cBase = cr(t.text_primary);
            const COLORREF cHit = cr(t.accent);                  // 命中词：强调色（token）
            const COLORREF cChap = sel ? cr(t.text_primary) : cr(t.text_secondary);
            SetBkMode(dis->hDC, TRANSPARENT);
            // 行 1：章名
            RECT rc = dis->rcItem; rc.bottom = rc.top + 17; rc.left += dp(12); rc.top += 2;
            SetTextColor(dis->hDC, cChap);
            DrawTextW(dis->hDC, h.chapter.c_str(), -1, &rc,
                DT_SINGLELINE | DT_END_ELLIPSIS);
            // 行 2：上下文（命中段 accent 高亮）
            RECT rc2 = dis->rcItem; rc2.top = rc.bottom + 1; rc2.bottom = dis->rcItem.bottom - 2;
            rc2.left += dp(12);
            const wchar_t* ctx = h.context.c_str();
            const size_t clen = h.context.size();
            const size_t ho = std::min(h.ctx_hit_off, clen);
            const size_t hl = std::min(h.ctx_hit_len, clen - ho);
            auto seg = [&](size_t a, size_t b) {
                if (a >= b) return;
                RECT rs = rc2;
                DrawTextW(dis->hDC, ctx + a, (int)(b - a), &rs,
                    DT_SINGLELINE | DT_END_ELLIPSIS | DT_CALCRECT);
                RECT rd = rc2; rd.right = rs.right;
                DrawTextW(dis->hDC, ctx + a, (int)(b - a), &rd,
                    DT_SINGLELINE | DT_END_ELLIPSIS);
                rc2.left = rd.right;
            };
            SetTextColor(dis->hDC, cBase);
            seg(0, ho);
            SetTextColor(dis->hDC, cHit);
            seg(ho, ho + hl);
            SetTextColor(dis->hDC, cBase);
            seg(ho + hl, clen);
            if (dis->itemState & ODS_FOCUS)   // 焦点行：2px accent 40% 描边
            {
                HPEN fp = CreatePen(PS_SOLID, dp(2), sr_blend(bg, cr(t.accent), 40));
                HGDIOBJ ofp = SelectObject(dis->hDC, fp);
                HGDIOBJ ob2 = SelectObject(dis->hDC, GetStockObject(NULL_BRUSH));
                RECT rf = dis->rcItem;
                rf.right -= 1; rf.bottom -= 1;
                Rectangle(dis->hDC, rf.left, rf.top, rf.right, rf.bottom);
                SelectObject(dis->hDC, ob2);
                SelectObject(dis->hDC, ofp);
                DeleteObject(fp);
            }
            return TRUE;
        }
        // ui-spec §4.1/§4.3：查找按钮/开关自绘
        if (wp == 1002) { draw_spec_button(reinterpret_cast<DRAWITEMSTRUCT*>(lp), false); return TRUE; }
        if (wp == 1003 || wp == 1004 || wp == 1005)
        { draw_find_checkbox(reinterpret_cast<DRAWITEMSTRUCT*>(lp)); return TRUE; }
        break;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    {
        // ui-spec §4.3：查找条控件文字/底色随主题（原系统默认，暗色主题不可读）
        const theme::ThemeTokens& t = theme::current();
        HDC dc = reinterpret_cast<HDC>(wp);
        SetTextColor(dc, cr(t.text_primary));
        SetBkColor(dc, cr(t.window_bg));
        return reinterpret_cast<LRESULT>(findbar_bg_brush());
    }
    case WM_LBUTTONDOWN:
    {
        // batch18（F2.2）：wx 壳下点击阅读区不再自动获得键盘焦点（wx 面板持有
        // 焦点，Ctrl+F/PgDn 等按键到不了本窗口）——点击即显式落焦，恢复
        // ViewWindow 的键盘交互（查找条/翻页键在焦点落回 wx 窗口后仍走 CHAR_HOOK）
        if (GetFocus() != hwnd) SetFocus(hwnd);
        // C1：分章模式下 m_doc 恒空，改用 has_doc()（m_docs 非空也可用），
        // 与 WM_MOUSEMOVE 同模式：坐标换算后按全局 y 取命中章文档派发。
        if (!g_cMain || !g_cMain->has_doc()) { return 0; }

        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        // 容器级（选区起始）：视图坐标 = 物理/(zoom*dpi_s)，与字符盒/选区盒同空间
        const POINT vp = g_cMain->screen_to_view(pt);
        g_cMain->on_lbutton_down(vp.x, vp.y);
        // litehtml 派发：全局文档坐标（坐标服务统一口径，原 convert_coordinate 只除 zoom）
        convert_coordinate(pt);

        // 分章：全局 y 换算为命中章局部 y 再派发；命中章 prefix 留给 redraw_func
        float ly = 0.0f;
        if (auto doc = g_cMain->doc_at_y(static_cast<float>(pt.y), &ly))
        {
            g_redrawPrefix.store(pt.y - ly, std::memory_order_relaxed);
            doc->on_lbutton_down(litehtml::pixel_t(static_cast<float>(pt.x)),
                litehtml::pixel_t(ly),
                litehtml::pixel_t(0),
                litehtml::pixel_t(0),
                redraw_func);
        }

        return 0;
    }
    case WM_LBUTTONUP:
    {
        // 更新阅读记录（仅在籍书籍；首页伪书不写阅读记录）
        if (g_states.isLoaded && !g_tickTimer)
        {
            schedule_tick_timer();
        }

        // C1：同上——分章模式下以 has_doc() 判定，按命中章文档派发
        if (g_cMain && g_cMain->has_doc())
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            g_cMain->on_lbutton_up();
            convert_coordinate(pt);

            float ly = 0.0f;
            if (auto doc = g_cMain->doc_at_y(static_cast<float>(pt.y), &ly))
            {
                g_redrawPrefix.store(pt.y - ly, std::memory_order_relaxed);
                doc->on_lbutton_up(litehtml::pixel_t(static_cast<float>(pt.x)),
                    litehtml::pixel_t(ly),
                    litehtml::pixel_t(0),
                    litehtml::pixel_t(0),
                    redraw_func);
            }
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK:
    {
        // B4：首页伪书双击 → 打开文件对话框（沿用旧主页双击回调语义）；不写阅读记录。
        if (g_states.homeActive)
        {
            homepage_invoke_open_cb();
            return 0;
        }
        if (g_states.isLoaded && !g_tickTimer)
        {
            schedule_tick_timer();
        }
        // C1：on_lbutton_dblclk 在 SimpleContainer 内部基于全局 m_lines/m_plainText
        // 选词（present 已按全部分章累积），无需逐章派发；仅补 has_doc() 守卫。
        // 入参为视图坐标（字符盒空间）= 物理/(zoom*dpi_s)。
        if (g_cMain && g_cMain->has_doc())
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            const POINT vp = g_cMain->screen_to_view(pt);
            g_cMain->on_lbutton_dblclk(vp.x, vp.y);
            InvalidateRect(hwnd, nullptr, false);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
    {
        // 更新阅读记录（仅在籍书籍；首页伪书不写记录）
        if (g_states.isLoaded && !g_tickTimer)
        {
            schedule_tick_timer();
        }
        if (g_cMain && g_cMain->has_doc())
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            // 容器级（选区拖拽命中/hover 状态栏）：视图坐标
            const POINT vp = g_cMain->screen_to_view(pt);
            g_cMain->on_mouse_move(vp.x, vp.y);
            convert_coordinate(pt);

            // 分章：全局 y 换算为命中章局部 y 再派发；命中章 prefix 留给 redraw_func
            float ly = 0.0f;
            if (auto doc = g_cMain->doc_at_y(static_cast<float>(pt.y), &ly))
            {
                g_redrawPrefix.store(pt.y - ly, std::memory_order_relaxed);
                doc->on_mouse_over(litehtml::pixel_t(static_cast<float>(pt.x)),
                    litehtml::pixel_t(ly),
                    litehtml::pixel_t(0),
                    litehtml::pixel_t(0),
                    redraw_func);
            }
        }

        return 0;
    }


    case WM_EPUB_ANCHOR:
    {
        // 更新阅读记录
        if (!g_tickTimer)
        {
            schedule_tick_timer();
        }

        if (!g_cMain->has_doc())
        {
            free(reinterpret_cast<void*>(wp));   // 无文档提前返回也要释放 _wcsdup 字符串（审计 B-16）
            return 0;
        }
        wchar_t* sel = reinterpret_cast<wchar_t*>(wp);
        if (sel) {
            std::string anchor = w2a(sel);
            float gy = 0.0f;
            if (g_cMain->doc_of_id(anchor.c_str(), &gy)) {
                g_offsetY.store(gy, std::memory_order_relaxed);
            }
            free(sel);          // 对应 _wcsdup
        }
        UpdateCache();
        InvalidateRect(hwnd, nullptr, TRUE);
        //UpdateWindow(g_hView);

        return 0;
    }
    case WM_EPUB_NAVIGATE:
    {
        // 更新阅读记录
        if (!g_tickTimer)
        {
            schedule_tick_timer();
        }

        wchar_t* url = reinterpret_cast<wchar_t*>(wp);
        g_vd->OnTreeSelChanged(w2a(url));  // 现在安全地在主线程执行
        free(url);


        return 0;
    }

    case WM_MOUSELEAVE:
    {
        if (g_cMain && g_cMain->has_doc())
        {
            if (!g_cMain->m_docs.empty())
                for (auto& d : g_cMain->m_docs) { if (d) d->on_mouse_leave(redraw_func); }
            else
                g_cMain->m_doc->on_mouse_leave(redraw_func);
        }


        return 0;
    }
    case WM_MBUTTONDOWN:  // 鼠标中键按下
    {
        // 检测Ctrl键是否按下
        if (GetKeyState(VK_CONTROL) & 0x8000)
        {
            // Ctrl+中键被按下
            g_cMain->m_zoom_factor = 1.0f;
            UpdateCache();
            // 3. 重绘
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;  // 已处理该消息
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
    {

        if (GetKeyState(VK_CONTROL) & 0x8000)
        {
            // batch32 D5：分页模式缩放由 UpdateCache 按窗口/纸面尺寸自适应并强制
            // 覆写 m_zoom_factor，Ctrl 滚轮的缩放会立即被冲掉且白耗一次缓存重建，
            // 两个通道语义冲突。分页下缩放跟随窗口，Ctrl+滚轮不生效（连续模式不变）。
            if (g_cfg.page_mode) return 0;

            int delta = GET_WHEEL_DELTA_WPARAM(wp);   // ±120
            float factor = (delta > 0) ? 1.1f : 0.9f;     // 放大 / 缩小系数

            // 2. 更新全局缩放
            g_cMain->clear_selection();
            g_cMain->m_zoom_factor = std::clamp(g_cMain->m_zoom_factor * factor, 0.25f, 5.0f);

            UpdateCache();
            // 3. 重绘

            InvalidateRect(hwnd, NULL, TRUE);

            return 0;   // 已处理，不再传递
        }


        // P1 分页模式：滚轮翻页
        if (g_cfg.page_mode)
        {
            if (!g_vd) return 0;   // B4：首页伪书无 VirtualDoc，分页翻页不生效
            const int d = GET_WHEEL_DELTA_WPARAM(wp);
            RECT rcP;
            GetClientRect(hwnd, &rcP);
            g_vd->goto_page(g_vd->paged_current_page() + (d > 0 ? -1 : 1));
            g_vd->update_doc(rcP.bottom - rcP.top);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        }

        RECT rc;
        GetClientRect(hwnd, &rc);
        float h = float(rc.bottom - rc.top);

        int zDelta = GET_WHEEL_DELTA_WPARAM(wp);
        // 每格 3 行 → 每行像素 * 3
        float pxPerLine = g_cfg.font_size * g_cfg.line_height;
        float pxDelta = -zDelta / 120.0f * pxPerLine * 3.0f;   // 负号：上滚为负
        if (g_cMain) { g_cMain->on_mouse_wheel(-pxDelta); }
        if (g_cfg.enableScrollAnimation)
        {
            // 累加速度，而不是直接改目标
            g_velocity.fetch_add(pxDelta * 12.0f, std::memory_order_relaxed);

            // 启动滚动动画定时器（B3 #31：经中性槽启 MainFrame wxTimer；global 仅作在役守卫）
            if (g_scrollTimer == 0) {
                g_scrollTimer = 1;
                if (g_timer_sink) g_timer_sink(0, true);
            }

        }
        else
        {
            float cur = g_offsetY.load(std::memory_order_relaxed);
            float total_h = 0.0f;
            {
                std::lock_guard<std::mutex> lk(g_vdStateMtx);
                // B4：首页伪书无 VirtualDoc，总高取主容器排版高度兜底。
                total_h = g_vd ? g_vd->m_height : (g_cMain ? g_cMain->height() : 0.0f);
            }
            float newOffset = std::clamp(cur + pxDelta, -h / 2.0f, std::max(total_h - h / 2.0f, 0.0f));
            g_offsetY.store(newOffset, std::memory_order_relaxed);

            InvalidateRect(hwnd, nullptr, TRUE);
        }

        // 更新阅读记录（仅在籍书籍时；首页伪书不写阅读记录）
        if (g_states.isLoaded && !g_tickTimer)
        {
            schedule_tick_timer();
        }

        if (g_cMain && g_cMain->has_doc())
        {
            if (!g_cMain->m_docs.empty())
                for (auto& d : g_cMain->m_docs) { if (d) d->on_mouse_leave(redraw_func); }
            else
                g_cMain->m_doc->on_mouse_leave(redraw_func);
        }
        UpdateCache();

        return 0;
    }

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        // B1 性能：每帧文件日志已删除

        // batch10（E2b）：连续模式跨章插入触发。滚轮直接滚动/惯性动画/自动滚屏
        // 三条连续滚动路径原先都不调用 update_doc（仅分页分支调用）→ 滚出已加载
        // 章节范围后无人入队后续章，内容区永久空白（用户报"滚轮滚动时加载出空白"）。
        // 统一在每帧 paint 做 update_doc：内部按阈值（offsetY < 0 或
        // offsetY > m_height - 3×client_h）才入队插入，且 E2 幂等守卫防重复，
        // 远离边界时仅做状态刷新，开销可忽略。
        if (g_vd && !g_cfg.page_mode && g_cMain && g_cMain->has_doc())
        {
            RECT rcU;
            GetClientRect(hwnd, &rcU);
            g_vd->update_doc(rcU.bottom - rcU.top);
        }

        if (g_cMain && g_cMain->has_doc())
        {
            g_frame_count += 1;
            int x = g_center_offset;
            int y = -g_offsetY.load(std::memory_order_relaxed);

            // C-2：PAINT clip 走坐标服务——视图坐标 = 物理/(zoom*dpi_s)。
            // 原实现只除 zoom，125% 屏裁剪区比可视区大 25%（多绘界外内容、滚动残影）。
            litehtml::position clip = g_cMain->clip_from_screen(ps.rcPaint);
            g_cMain->present(x, y, &clip);




            TimerOutput::Instance().end();

        }
        else if (g_book)
        {
            // 书籍已打开但章节尚未渲染完成：显示占位提示（此前表现为偶发空白"没加载出来"）
            // ui-spec §2.1/§3.2：提示色走 token（原 RGB(128,128,128) 硬编码），
            // 字号对齐 Body-Small 14pt（原 18px 硬编码）随 DPI 缩放
            RECT rcP; GetClientRect(hwnd, &rcP);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, cr(theme::current().text_secondary));
            HFONT fnt = CreateFontW(-MulDiv(14, GetDpiForWindow(hwnd), 96), 0, 0, 0,
                FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                L"Microsoft YaHei UI");
            HFONT of = (HFONT)SelectObject(hdc, fnt);
            const wchar_t* tip = L"正在加载…";
            const int cy = (rcP.bottom - rcP.top) / 2;
            RECT rt{ 0, cy - 14, rcP.right, cy + 14 };
            DrawTextW(hdc, tip, -1, &rt, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            SelectObject(hdc, of);
            DeleteObject(fnt);
        }

        // 可视化重绘区域
        //HBRUSH hBkBrush = CreateSolidBrush(RGB(255, 255, 255));
        //HBRUSH hOldBrush = (HBRUSH)SelectObject(hdc, hBkBrush);
        //SetBkMode(hdc, TRANSPARENT);
        //RECT updateRect = ps.rcPaint;
        //HPEN hRedPen = CreatePen(PS_SOLID, 3, RGB(255, 0, 0));
        //HPEN hOldPen = (HPEN)SelectObject(hdc, hRedPen);
        //Rectangle(hdc, updateRect.left, updateRect.top, updateRect.right, updateRect.bottom);
        //SelectObject(hdc, hOldPen);
        //SelectObject(hdc, hOldBrush);
        //DeleteObject(hBkBrush);
        //DeleteObject(hRedPen);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        if (g_cMain) { g_cMain->clear_background(); }
        return 1;
    case WM_DPICHANGED:
    case WM_DPICHANGED_AFTERPARENT:
    {
        // C-6：跨 DPI 显示器拖动——刷新容器 per-monitor DPI（init_dpi 改为
        // GetDpiForWindow）；视口重算由紧随的 WM_SIZE 防抖 resize 完成，
        // present 每帧 SetDpi+Scale 同帧生效，避免"首帧错位"窗口期。
        if (g_cMain)
        {
            g_cMain->init_dpi();
            UpdateCache();
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        return 0;
    }
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

void redraw_func(const litehtml::position& redraw_box)
{
    // C-5：litehtml 局部重绘回调重写。旧实现三重错——
    //   1) 失效窗口用主框架 g_hWnd，而渲染在 g_hView 子窗口（坐标系完全不同）；
    //   2) 文档坐标未乘 zoom*dpi_s，失效区只有正确大小的 1/(zoom*dpi_s)；
    //   3) 分章模式 redraw_box 是章局部坐标，漏加命中章前缀 → 局部重绘完全错位
    //      （hover 高亮残留 / 选择反色不消失 / JS 改样式残影）。
    // 统一走 SimpleContainer::doc_rect_to_screen：章局部(+g_redrawPrefix 前缀，
    // 派发点在调 doc->on_* 前记录) → 物理像素，失效窗口 g_hView。
    if (!g_cMain || !IsWindow(g_hView)) return;
    RECT rc = g_cMain->doc_rect_to_screen(redraw_box,
        g_redrawPrefix.load(std::memory_order_relaxed));
    InvalidateRect(g_hView, &rc, FALSE);
}




void register_view_class()
{
    WNDCLASSW wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;   // 关键
    wc.lpfnWndProc = ViewWndProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = VIEW_CLASS;
    RegisterClassW(&wc);
}
