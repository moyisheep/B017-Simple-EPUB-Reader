#include "HomePage.h"

#include "SimpleContainer.h"
#include "AppStates.h"

#include <algorithm>

// M4-B：主页交互状态（HomePage 层私有，不入 SimpleContainer）。
// 滚轮滚动偏移（文档坐标 y）；缩放直接读写 g_cHome->m_zoom_factor（与主阅读窗同语义）。
namespace {

// 双击打开文件对话框回调（由 wx_shell 注册；无回调时双击无操作）
HomepageOpenCb g_homepageOpenCb;

// 主页滚动偏移（文档坐标；WM_PAINT 时按文档高/视口高 clamp）
float g_homeScrollY = 0.0f;

// WM_SIZE 防抖（复用 ViewWindow.cpp:123-138 的 SetTimer 60ms 模式）
constexpr UINT_PTR HOMEPAGE_RESIZE_DEBOUNCE_TIMER = 0x5A5B;
constexpr UINT HOMEPAGE_RESIZE_DEBOUNCE_MS = 60;

// 按当前窗口尺寸排版 + 同步滚动上限（“WM_SIZE 同款重排”）
void home_relayout(HWND hwnd)
{
    if (!g_cHome || !g_cHome->m_doc) return;
    RECT rcClient;
    GetClientRect(hwnd, &rcClient);
    const int width = rcClient.right - rcClient.left;
    const int height = rcClient.bottom - rcClient.top;
    if (width <= 0 || height <= 0) return;
    g_cHome->m_doc->render(width);
    g_cHome->resize(width, height);

    const float zoom = g_cHome->m_zoom_factor;
    const float maxScroll = std::max(0.0f,
        (float)g_cHome->m_doc->height() - (float)height / zoom);
    g_homeScrollY = std::clamp(g_homeScrollY, 0.0f, maxScroll);
    InvalidateRect(hwnd, nullptr, TRUE);
}

} // namespace

void homepage_set_open_cb(HomepageOpenCb cb)
{
    g_homepageOpenCb = std::move(cb);
}

void homepage_invoke_open_cb()
{
    if (g_homepageOpenCb) g_homepageOpenCb();
}

LRESULT CALLBACK HomepageProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_SIZE:
    {
        // M4-B：防抖合并，60ms 后统一重排（与 ViewWindow 的 WM_SIZE 模式一致）
        if (g_cHome && g_cHome->m_doc)
        {
            RECT rcClient;
            GetClientRect(hwnd, &rcClient);
            const int width = rcClient.right - rcClient.left;
            const int height = rcClient.bottom - rcClient.top;
            if (g_cHome->width() != width || g_cHome->height() != height)
                SetTimer(hwnd, HOMEPAGE_RESIZE_DEBOUNCE_TIMER, HOMEPAGE_RESIZE_DEBOUNCE_MS, nullptr);
        }
        return 0;
    }
    case WM_TIMER:
    {
        if (wp == HOMEPAGE_RESIZE_DEBOUNCE_TIMER)
        {
            KillTimer(hwnd, HOMEPAGE_RESIZE_DEBOUNCE_TIMER);
            home_relayout(hwnd);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK:
    {
        // M4-B：恢复双击打开文件对话框（回调由 wx_shell 注入，HomePage 层不依赖 wx）
        if (g_homepageOpenCb) g_homepageOpenCb();
        return 0;
    }
    case WM_MOUSEWHEEL:
    {
        if (!g_cHome || !g_cHome->m_doc) return 0;

        RECT rcClient;
        GetClientRect(hwnd, &rcClient);
        const int vh = rcClient.bottom - rcClient.top;
        const int zDelta = GET_WHEEL_DELTA_WPARAM(wp);

        // Ctrl+滚轮：缩放（0.25~5），随后按 WM_SIZE 同款重排
        if (GetKeyState(VK_CONTROL) & 0x8000)
        {
            const float factor = (zDelta > 0) ? 1.1f : 0.9f;
            g_cHome->m_zoom_factor = std::clamp(g_cHome->m_zoom_factor * factor, 0.25f, 5.0f);
            home_relayout(hwnd);
            return 0;
        }

        // 普通滚轮：滚动（每格 3 行，与 ViewWindow 滚轮同手感）
        const float pxPerLine = g_cfg.font_size * g_cfg.line_height;
        const float pxDelta = -zDelta / 120.0f * pxPerLine * 3.0f;
        const float zoom = g_cHome->m_zoom_factor;
        const float maxScroll = std::max(0.0f,
            (float)g_cHome->m_doc->height() - (float)vh / zoom);
        g_homeScrollY = std::clamp(g_homeScrollY + pxDelta, 0.0f, maxScroll);
        InvalidateRect(hwnd, nullptr, TRUE);
        return 0;
    }
    case WM_PAINT:
    {
        if (!IsWindowVisible(g_hHomepage)) { return 0; }
        if (!g_cHome)
        {
            OutputDebugStringA("[TooltipProc] self or doc null\n");
            break;
        }
        PAINTSTRUCT ps; BeginPaint(hwnd, &ps);
        if (!g_states.isLoaded && g_cHome->m_doc)
        {
            RECT rc;
            GetClientRect(hwnd, &rc);
            int width = rc.right - rc.left;
            int height = rc.bottom - rc.top;
            // 首帧兜底：文档尚未排版（width()==0）时先按当前宽度排一次
            if (g_cHome->width() == 0 && width > 0)
            {
                g_cHome->m_doc->render(width);
                g_cHome->resize(width, height);
            }
            const float zoom = g_cHome->m_zoom_factor;
            const float maxScroll = std::max(0.0f,
                (float)g_cHome->m_doc->height() - (float)height / zoom);
            g_homeScrollY = std::clamp(g_homeScrollY, 0.0f, maxScroll);
            litehtml::position clip(0, 0,
                (float)width / zoom, (float)height / zoom);
            g_cHome->present(0, -g_homeScrollY, &clip);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        return 0;
    case WM_ERASEBKGND:
        return 1;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}


void register_homepage_class()
{
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;   // 关键
    wc.lpfnWndProc = HomepageProc;          // 你的新 WndProc
    wc.hInstance = g_hInst;
    wc.lpszClassName = HOMEPAGE_CLASS;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;             // 自绘
    wc.cbWndExtra = sizeof(LONG_PTR);   // ← 必须有
    RegisterClassExW(&wc);
}