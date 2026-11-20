#include "ViewWindow.h"

UINT g_frame_count = 0;   // B8：唯一定义（原 Constants.h static 每 TU 一份）

#include <algorithm>
#include <cstdio>
#include <share.h>

#include "SimpleContainer.h"
#include "VirtualDoc.h"
#include "main.h"

// 定义于 VirtualDoc.cpp：保护 VirtualDoc::m_blocks / m_height 的跨线程状态锁
extern std::mutex g_vdStateMtx;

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
        if (HIWORD(wp) == BN_CLICKED && LOWORD(wp) == 1002) { find_perform(hwnd); return 0; }
        break;
    }
    case WM_LBUTTONDOWN:
    {
        // C1：分章模式下 m_doc 恒空，改用 has_doc()（m_docs 非空也可用），
        // 与 WM_MOUSEMOVE 同模式：convert_coordinate 后按全局 y 取命中章文档派发。
        if (!g_cMain || !g_cMain->has_doc()) { return 0; }

        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        g_cMain->on_lbutton_down(pt.x / g_cMain->m_zoom_factor, pt.y / g_cMain->m_zoom_factor);
        convert_coordinate(pt);

        // 分章：全局 y 换算为命中章局部 y 再派发
        float ly = 0.0f;
        if (auto doc = g_cMain->doc_at_y(static_cast<float>(pt.y), &ly))
        {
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
        // 更新阅读记录
        if (!g_tickTimer)
        {
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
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
        if (!g_tickTimer)
        {
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
        }
        // C1：on_lbutton_dblclk 在 SimpleContainer 内部基于全局 m_lines/m_plainText
        // 选词（present 已按全部分章累积），无需逐章派发；仅补 has_doc() 守卫。
        if (g_cMain && g_cMain->has_doc())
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
        if (g_cMain && g_cMain->has_doc())
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            g_cMain->on_mouse_move(pt.x / g_cMain->m_zoom_factor, pt.y / g_cMain->m_zoom_factor);
            convert_coordinate(pt);

            // 分章：全局 y 换算为命中章局部 y 再派发
            float ly = 0.0f;
            if (auto doc = g_cMain->doc_at_y(static_cast<float>(pt.y), &ly))
            {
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
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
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
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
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

            // 启动滚动动画定时器（使用配置周期 ≈60fps；原 1ms 周期每毫秒全区域失效，占满一核）
            if (g_scrollTimer == 0) {
                g_scrollTimer = timeSetEvent(g_cfg.scroll_update_interval_ms, 0, OnScrollTimer, 0, TIME_PERIODIC);
            }

        }
        else
        {
            float cur = g_offsetY.load(std::memory_order_relaxed);
            float total_h = 0.0f;
            {
                std::lock_guard<std::mutex> lk(g_vdStateMtx);
                total_h = g_vd->m_height;
            }
            float newOffset = std::clamp(cur + pxDelta, -h / 2.0f, std::max(total_h - h / 2.0f, 0.0f));
            g_offsetY.store(newOffset, std::memory_order_relaxed);

            InvalidateRect(hwnd, nullptr, TRUE);
        }

        // 更新阅读记录
        if (!g_tickTimer)
        {
            g_tickTimer = timeSetEvent(g_cfg.record_update_interval_ms, 0, Tick, 0, TIME_ONESHOT);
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

        if (g_cMain && g_cMain->has_doc())
        {
            g_frame_count += 1;
            int x = g_center_offset;
            int y = -g_offsetY.load(std::memory_order_relaxed);
            float zoom = g_cMain->m_zoom_factor;

            RECT r = ps.rcPaint;
            // Convert device pixel clip rect to document coordinates (pre-zoom)
            // The render target has Scale(zoom_factor) transform, so 1 doc unit = zoom device pixels
            litehtml::position clip{ 
                (float)r.left / zoom, 
                (float)r.top / zoom, 
                (float)(r.right - r.left) / zoom, 
                (float)(r.bottom - r.top) / zoom 
            };
            g_cMain->present(x, y, &clip);




            TimerOutput::Instance().end();

        }
        else if (g_book)
        {
            // 书籍已打开但章节尚未渲染完成：显示占位提示（此前表现为偶发空白"没加载出来"）
            RECT rcP; GetClientRect(hwnd, &rcP);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(128, 128, 128));
            HFONT fnt = CreateFontW(18, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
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
