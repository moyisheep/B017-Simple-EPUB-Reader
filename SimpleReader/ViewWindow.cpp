#include "ViewWindow.h"

#include <algorithm>

#include "SimpleContainer.h"
#include "VirtualDoc.h"
#include "main.h"

// ---------- 查找栏（Ctrl+F）：当前页内高亮 + DjVu 全文跳转 ----------
static HWND      g_hFindEdit = nullptr;
static HWND      g_hFindBtn = nullptr;
static WNDPROC   g_findEditProc = nullptr;

static void find_perform(HWND view);
static void find_bar_toggle(HWND view);
static void find_bar_reposition(HWND view);

static LRESULT CALLBACK FindEditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN)
    {
        if (w == VK_RETURN) { find_perform(GetParent(h)); return 0; }
        if (w == VK_ESCAPE) { find_bar_toggle(GetParent(h)); return 0; }
    }
    return CallWindowProcW(g_findEditProc, h, m, w, l);
}

static void find_bar_toggle(HWND view)
{
    if (!g_hFindEdit)
    {
        g_hFindEdit = CreateWindowExW(WS_EX_TOPMOST, L"EDIT", L"",
            WS_CHILD | WS_BORDER | ES_AUTOHSCROLL,
            0, 0, 260, 26, view, (HMENU)1001, GetModuleHandle(nullptr), nullptr);
        g_hFindBtn = CreateWindowExW(WS_EX_TOPMOST, L"BUTTON", L"查找",
            WS_CHILD | BS_PUSHBUTTON,
            0, 0, 76, 26, view, (HMENU)1002, GetModuleHandle(nullptr), nullptr);
        SendMessageW(g_hFindEdit, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
        SendMessageW(g_hFindBtn, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
        g_findEditProc = (WNDPROC)SetWindowLongPtrW(g_hFindEdit, GWLP_WNDPROC,
            (LONG_PTR)FindEditProc);
    }
    BOOL vis = IsWindowVisible(g_hFindEdit);
    ShowWindow(g_hFindEdit, vis ? SW_HIDE : SW_SHOWNA);
    ShowWindow(g_hFindBtn, vis ? SW_HIDE : SW_SHOWNA);
    find_bar_reposition(view);
    if (!vis) SetFocus(g_hFindEdit);
    else SetFocus(view);
}

static void find_bar_reposition(HWND view)
{
    if (!g_hFindEdit || !IsWindowVisible(g_hFindEdit)) return;
    RECT rc; GetClientRect(view, &rc);
    MoveWindow(g_hFindEdit, rc.right - 356, 8, 270, 26, TRUE);
    MoveWindow(g_hFindBtn, rc.right - 80, 8, 72, 26, TRUE);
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
    SetStatus(STATUSBAR_INFO, L"未找到该文本");
}

LRESULT CALLBACK ViewWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_SIZE:
    {
        if (g_cMain)
        {
            RECT rcClient;
            GetClientRect(hwnd, &rcClient);   // ← 这才是客户区

            g_cMain->resize(rcClient.right, rcClient.bottom);
            UpdateCache();
        }
        find_bar_reposition(hwnd);
        return 0;
    }
    case WM_KEYDOWN:
    {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (ctrl && wp == 'F') { find_bar_toggle(hwnd); return 0; }
        if (ctrl && wp == 'C') { if (g_cMain) g_cMain->copy_to_clipboard(); return 0; }
        break;
    }
    case WM_COMMAND:
    {
        if (HIWORD(wp) == BN_CLICKED && LOWORD(wp) == 1002) { find_perform(hwnd); return 0; }
        break;
    }
    case WM_LBUTTONDOWN:
    {
        if (!g_cMain || !g_cMain->m_doc) { return 0; }

        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        g_cMain->on_lbutton_down(pt.x / g_cMain->m_zoom_factor, pt.y / g_cMain->m_zoom_factor);
        convert_coordinate(pt);

        g_cMain->m_doc->on_lbutton_down(litehtml::pixel_t(static_cast<float>(pt.x)),
            litehtml::pixel_t(static_cast<float>(pt.y)),
            litehtml::pixel_t(0), 
            litehtml::pixel_t(0), 
            redraw_func);

        return 0;
    }
    case WM_LBUTTONUP:
    {
        // 更新阅读记录
        if (!g_tickTimer)
        {
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
        }

        if (g_cMain && g_cMain->m_doc)
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            g_cMain->on_lbutton_up();
            convert_coordinate(pt);

        
            g_cMain->m_doc->on_lbutton_up(litehtml::pixel_t(static_cast<float>(pt.x)),
                litehtml::pixel_t(static_cast<float>(pt.y)),
                litehtml::pixel_t(0), 
                litehtml::pixel_t(0), 
                redraw_func);

        }
        return 0;
    }
    case WM_LBUTTONDBLCLK:
    {
        if (!g_tickTimer)
        {
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
        }
        if (g_cMain)
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            g_cMain->on_lbutton_dblclk(pt.x / g_cMain->m_zoom_factor, pt.y / g_cMain->m_zoom_factor);
            InvalidateRect(hwnd, nullptr, false);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
    {
        // 更新阅读记录
        if (!g_tickTimer)
        {
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
        }
        if (g_cMain && g_cMain->m_doc)
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            g_cMain->on_mouse_move(pt.x / g_cMain->m_zoom_factor, pt.y / g_cMain->m_zoom_factor);
            convert_coordinate(pt);



            g_cMain->m_doc->on_mouse_over(litehtml::pixel_t(static_cast<float>(pt.x)), 
                litehtml::pixel_t(static_cast<float>(pt.y)),
                litehtml::pixel_t(0), 
                litehtml::pixel_t(0), 
                redraw_func);


        }

        return 0;
    }


    case WM_EPUB_ANCHOR:
    {
        // 更新阅读记录
        if (!g_tickTimer)
        {
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
        }

        if (!g_cMain->m_doc) { return 0; }
        wchar_t* sel = reinterpret_cast<wchar_t*>(wp);
        if (sel) {
            std::string cssSel = "[id=\"" + w2a(sel) + "\"]";
            if (auto el = g_cMain->m_doc->root()->select_one(cssSel.c_str())) {
                g_offsetY.store(el->get_placement().y, std::memory_order_relaxed);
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
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
        }

        wchar_t* url = reinterpret_cast<wchar_t*>(wp);
        g_vd->OnTreeSelChanged(w2a(url));  // 现在安全地在主线程执行
        free(url);


        return 0;
    }

    case WM_MOUSELEAVE:
    {
        if (g_cMain && g_cMain->m_doc)
        {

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

            // 启动 1 kHz 高精度定时器
            if (g_scrollTimer == 0) {
                g_scrollTimer = timeSetEvent(1, 0, OnScrollTimer, 0, TIME_PERIODIC);
            }

        }
        else
        {
            float cur = g_offsetY.load(std::memory_order_relaxed);
            float newOffset = std::clamp(cur + pxDelta, -h / 2.0f, std::max(g_vd->m_height - h / 2.0f, 0.0f));
            g_offsetY.store(newOffset, std::memory_order_relaxed);

            InvalidateRect(hwnd, nullptr, TRUE);
        }

        // 更新阅读记录
        if (!g_tickTimer)
        {
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
        }

        if (g_cMain && g_cMain->m_doc)
        {
            g_cMain->m_doc->on_mouse_leave(redraw_func);

        }
        UpdateCache();

        return 0;
    }

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);


        if (g_cMain && g_cMain->m_doc)
        {
            g_frame_count += 1;
            //OutputDebugStringA("[View] WM_PAINT\n");
            //RECT rc;
            //GetClientRect(g_hView, &rc);
            int x = g_center_offset;
            int y = -g_offsetY.load(std::memory_order_relaxed);
            //float w = g_cfg.document_width;
            //float h = rc.bottom - rc.top;
            //litehtml::position clip(x, 0, w, h / g_cMain->m_zoom_factor);

            RECT r = ps.rcPaint;
            litehtml::position clip{ (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top) };
            g_cMain->present(x, y, &clip);




            TimerOutput::Instance().end();
            std::string txt = "==================================\n";
            OutputDebugStringA(txt.c_str());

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
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

void redraw_func(const litehtml::position& redraw_box)
{
  
    float offset = g_offsetY.load(std::memory_order_relaxed);


    RECT rc{ g_center_offset + int(redraw_box.left()),
        int(redraw_box.top()) - offset,
        g_center_offset + int(redraw_box.right()),
        int(redraw_box.bottom()) - offset };
    InvalidateRect(g_hWnd, &rc, FALSE);
   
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
