#include "RenderHost.h"
#include "HostContract.h"   // B2：Win 适配器——命令面委托到本 TU 既有实现体

// RenderHost.cpp —— 渲染宿主实现：仅搬移原 MainWindow.cpp / main.cpp 中的渲染层代码，
// 不重写逻辑；Book/ 层未做任何改动。

#include "WindowBase.h"        // Constants.h（全局 extern）/ Tools.h / resource.h
#include "SimpleContainer.h"   // g_cMain 等容器（附带 litehtml / Book / AppSettings / Timer）
#include "VirtualDoc.h"
#include "ToolsWin.h"        // E2：SetStatus/UpdateCache/DupPath/定时器回调等平台件
#include "ViewWindow.h"      // register_view_class（定义于 ViewWindow.cpp）
#include "TocPanel.h"
#include "ScrollBar.h"
#include "Tooltip.h"
#include "ImageView.h"
#include "HomePage.h"
#include "AppStates.h"
#include "BookFactory.h"
#include "TabManager.h"      // S-1 阶段 2：每标签独立 Book + VirtualDoc 实例
#include "Lang.h"
#include "DebugLog.h"        // SR_DEBUG=1 排障日志（常驻，见 DebugLog.h）
#include "Platform.h"        // B4：worker → UI 投递走中性 plat::post_to_ui

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <vector>
#include <cstdio>
#include <share.h>

// 定义于 VirtualDoc.cpp：保护 VirtualDoc::m_blocks / m_height 的跨线程状态锁
extern std::mutex g_vdStateMtx;

// B5：错误页渲染体前向声明（定义见 on_book_load_error 附近；Win 契约槽位共用）。
static void render_load_error_msg(std::uint64_t gen, const std::wstring& msg);

// ================= 渲染层全局定义（自 main.cpp 搬移；extern 声明仍在 Constants.h） =================

// 渲染子窗口句柄
HWND g_hView = nullptr;
HWND g_hToc = nullptr;    // 目录面板
HWND g_hViewScroll = nullptr;
HWND g_hTooltip = nullptr;
HWND g_hImageview = nullptr;
HWND g_hHomepage = nullptr;

// 容器（主阅读 / 气泡 / 图片 / 主页）
std::shared_ptr<SimpleContainer> g_cMain;
std::shared_ptr<SimpleContainer> g_cTooltip;
std::shared_ptr<SimpleContainer> g_cImage;
std::shared_ptr<SimpleContainer> g_cHome;

// 内容与文档管线
std::shared_ptr<Book>  g_book;   // 激活指针：非拥有别名，所有权归 TabManager::TabDoc
std::future<void> g_parse_task;
VirtualDoc* g_vd = nullptr;      // 激活指针：非拥有别名，所有权归 TabManager::TabDoc::vd
std::unique_ptr<TocPanel> g_toc;
std::unique_ptr<ScrollBarEx> g_scrollbar;
std::unique_ptr<AppBootstrap> g_bootstrap;

// 滚动 / 排版状态
std::atomic<float> g_offsetY{ 0.0f };
std::atomic<float> g_velocity{ 0 };     // 像素/秒
int g_center_offset = 0;
std::wstring g_find_pending;   // 搜索跳转后的待选查询
std::string g_globalCSS = "";
AppStates g_states;

// 渲染循环定时器（阅读记录 tick / 滚动动画）。B4：句柄口径 uintptr_t 对齐 plat 层。
std::uintptr_t g_tickTimer = 0;   // 0 表示当前没有定时器
std::uintptr_t g_scrollTimer = 0;

// 图片气泡窗口状态
bool g_imageview_dragging = false;
PointI g_imageview_drag_pos{ 0,0 };
int g_imageviewRenderW = 0;

// 加载生成号：自 MainWindow.cpp 的匿名命名空间搬移（open_book_path / 完成回调共用）
namespace { std::atomic<std::uint64_t> g_loadGeneration{ 0 };
            std::wstring g_pendingOpen; }   // batch32 D2：解析忙时暂存的待开书路径

// 宿主父窗口（create 时登记，作为布局与整体重绘的基准）
static HWND s_hostParent = nullptr;

// B2/B4 Win 适配器：把宿主契约命令面 + 异步回调槽位委托到本 TU 既有实现体
// （实现体仍留 WIN32 分支源集）。中性 Payload → Win 投递层位编码的回包转换在
// 此完成；WPARAM/LPARAM 位编码仅留在本适配器内，core/壳不接触。
static void register_win_contract()
{
    host::Contract c;
    c.reload              = [] { ::reload(); };
    c.font_size_step      = [](float d) { ::font_size_step(d); };
    c.font_size_reset     = [] { ::font_size_reset(); };
    c.line_height_step    = [](float d) { ::line_height_step(d); };
    c.line_height_reset   = [] { ::line_height_reset(); };
    c.doc_width_step     = [](float d) { ::doc_width_step(d); };
    c.doc_width_reset     = [] { ::doc_width_reset(); };
    c.zoom_step           = [](float d) { ::zoom_step(d); };
    c.zoom_reset          = [] { ::zoom_reset(); };
    c.destroy_host        = [] { ::destroy_render_host(); };
    c.goto_spine          = [](int s) { ::goto_spine(s); };
    c.is_book_loaded      = [] { return ::is_book_loaded(); };

    // ---- B4 异步回调接线：中性载荷 → 既有完成回调（UI 线程） ----
    c.on_book_parsed = [](const notify::Payload& p) {
        ::on_book_parsed(static_cast<WPARAM>(p.generation));
    };
    c.on_cache_updated = [](const notify::Payload& p) {
        const WPARAM wp = vd_pack_cache_msg(p.ownerTag, p.flags);
        const LPARAM lp = vd_encode_cache_delta(p.delta);
        ::on_cache_updated(wp, lp);
    };
    c.flush_pending_open = [] { ::flush_pending_open(); };

    // B5：加载失败契约槽位——中性 Payload.message(UTF-8) → Win 既有错误页回调体。
    c.on_book_load_error = [](const notify::Payload& p) {
        render_load_error_msg(p.generation, a2w(p.message));
    };

    // B5：标签实例 API 契约面 → 委托本 TU 既有 TabManager 实现体。
    c.tabs_rebuild       = [](const std::vector<std::wstring>& ps) { ::tabs_rebuild(ps); };
    c.tabs_add_instance  = [](const std::wstring& p) { return ::tabs_add_instance(p); };
    c.tabs_switch        = [](int i) { return ::tabs_switch(i); };
    c.tabs_close         = [](int i) { ::tabs_close(i); };
    c.tabs_find_path     = [](const std::wstring& p) { return ::tabs_find_path(p); };
    c.tabs_last_switch_us = [] { return ::tabs_last_switch_us(); };
    host::set_contract(std::move(c));
}

// ================= 生命周期 =================

HWND create_render_host(HWND parent, RECT rc)
{
    if (!parent) return nullptr;
    if (g_hView && IsWindow(g_hView)) return g_hView;   // 幂等：已创建则直接返回渲染窗口
    s_hostParent = parent;

    // 原 MainWindow WM_CREATE：注册渲染层窗口类
    register_view_class();

    register_tooltip_class();
    register_imageview_class();
    register_scrollbar_class();
    register_toc_class();
    register_homepage_class();

    // 原 MainWindow WM_CREATE：创建渲染子窗口（顺序保持不变，AppBootstrap 依赖这些句柄）
    g_hToc = CreateWindowExW(
        WS_EX_COMPOSITED,          // 双缓冲
        TOC_CLASS,                 // 用注册的类名
        nullptr,
        WS_CHILD | WS_BORDER,
        0, 0, 200, 600,
        parent, (HMENU)100, g_hInst, nullptr);

    g_hView = CreateWindowExW(
        0, VIEW_CLASS, nullptr,
        WS_CHILD | WS_CLIPSIBLINGS,
        0, 0, 1, 1,
        parent, (HMENU)101, g_hInst, nullptr);

    g_hTooltip = CreateWindowExW(
        WS_EX_COMPOSITED,
        TOOLTIP_CLASS, nullptr,
        WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN | WS_BORDER,
        0, 0, 300, 200,
        parent, nullptr, g_hInst, nullptr);

    g_hImageview = CreateWindowExW(
        WS_EX_COMPOSITED,
        IMAGEVIEW_CLASS, nullptr,
        WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN | WS_BORDER,
        0, 0, 300, 200,
        parent, nullptr, g_hInst, nullptr);

    g_hViewScroll = CreateWindowExW(0, SCROLLBAR_CLASS, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0, 0, 0, 0, parent, nullptr,
        g_hInst, nullptr);

    g_hHomepage = CreateWindowExW(0, HOMEPAGE_CLASS, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0, 0, 0, 0, parent, nullptr,
        g_hInst, nullptr);

    // 装配管线对象（VirtualDoc / 容器 / 目录 / 滚动条 / 阅读记录器，见 AppBootstrap 构造）
    g_bootstrap = std::make_unique<AppBootstrap>();

    // B2：注册 Win 适配器到中性宿主契约（命令面委托本 TU 既有实现）
    register_win_contract();

    // 子面板布局初始化（等价原 WM_CREATE 末尾的 SendMessage(g_hWnd, WM_SIZE, 0, 0)）
    resize_render_host(rc);

    return g_hView;
}

void resize_render_host(RECT rcParentClient)
{
    if (!s_hostParent) return;   // 宿主未创建时忽略（壳层过早触发布局）

    const int cx = rcParentClient.right;
    int cyClient = rcParentClient.bottom;
    if (g_states.isLoaded)
    {

        ShowWindow(g_hHomepage, SW_HIDE);
        ShowWindow(g_hImageview, SW_HIDE);
        ShowWindow(g_hTooltip, SW_HIDE);

        /* 1. 工具栏高度 */
        int cyTB = 0;

        /* 2. 状态栏高度 */
        int cySB = 0;
        if (g_cfg.displayStatusBar && g_hStatus)
        {
            ShowWindow(g_hStatus, SW_SHOW);
            SendMessage(g_hStatus, WM_SIZE, 0, 0);
            RECT rcSB{};
            GetWindowRect(g_hStatus, &rcSB);
            cySB = rcSB.bottom - rcSB.top;
        }
        else if (g_hStatus)
        {
            ShowWindow(g_hStatus, SW_HIDE);
        }

        /* 3. 剩余可用高度 */
        const int cy = cyClient - cyTB - cySB;

        /* 4. 目录宽度 & 竖线 */


        // 最终宽度：显示 TOC 时取 g_splitX 与 idealTocW 的较大值
        const int tocW = g_cfg.displayTOC ? g_splitX : 0;
        ShowWindow(g_hToc, g_cfg.displayTOC ? SW_SHOW : SW_HIDE);


        /* 5. 滚动条宽度 */
        const int sbW = g_cfg.displayScrollBar ? 20 : 0;
        ShowWindow(g_hViewScroll, g_cfg.displayScrollBar ? SW_SHOW : SW_HIDE);
        ShowWindow(g_hView, SW_SHOW);
        /* 6. 摆放子窗口（Y 起点统一为 cyTB） */

    /* 5. 用 SetWindowPos 摆位置，禁止立即重绘、禁止改 Z 序 */
        SetWindowPos(g_hToc, NULL, 0, cyTB, tocW, cy,
            SWP_NOREDRAW | SWP_NOZORDER | SWP_NOACTIVATE);

        SetWindowPos(g_hView, NULL, tocW, cyTB, cx - tocW - sbW, cy,
            SWP_NOREDRAW | SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(g_hViewScroll, NULL, cx - sbW, cyTB, sbW, cy,
            SWP_NOREDRAW | SWP_NOZORDER | SWP_NOACTIVATE);

        /* 6. 统一重绘整个父窗口及其子窗口 */
        RedrawWindow(s_hostParent, NULL, NULL,
            RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }
    else
    {

        ShowWindow(g_hStatus, SW_HIDE);

        ShowWindow(g_hToc, SW_HIDE);
        ShowWindow(g_hViewScroll, SW_HIDE);
        ShowWindow(g_hImageview, SW_HIDE);
        ShowWindow(g_hTooltip, SW_HIDE);
        ShowWindow(g_hHomepage, SW_HIDE);   // B4：首页伪书不再走独立主页窗口

        if (g_hView)
        {
            MoveWindow(g_hView, 0, 0, cx, cyClient, TRUE);
            ShowWindow(g_hView, SW_SHOW);
        }
        // B4：首页伪书——无书兜底时首页 HTML 装入主阅读容器（g_cMain->m_doc），
        // 主视图 g_hView 复用选择/复制/查找/缩放/主题管线。错误页文档保留（has_doc
        // 为真时不覆盖）；存在在途/已登记标签会话时不叠加首页。视图先就位再重建，
        // 保证文档按最终客户宽度排版；homeActive 时每次重排做一次宽度回流。
        if (g_bootstrap && g_cMain && g_cfg.tabs.empty() &&
            (g_states.homeActive || !g_cMain->has_doc()))
            g_bootstrap->build_homepage_in_main();
        // M4-B：主页可见（无书）时刷新总阅读时长（时长未变化则跳过重建）
        if (g_bootstrap) g_bootstrap->refresh_homepage_time();

    }
}

void destroy_render_host()
{
    // 原 WM_DESTROY 收尾：停帧率/滚动动画定时器（B3 #31：经中性槽停 MainFrame wxTimer），落盘阅读记录
    if (g_framerateTimer) { g_framerateTimer = 0; if (g_timer_sink) g_timer_sink(1, false); }
    if (g_scrollTimer)   { g_scrollTimer = 0;   if (g_timer_sink) g_timer_sink(0, false); }
    if (g_recorder) g_recorder->flush();

    // 渲染子窗口显式销毁并清空句柄（父窗口销毁时本会级联；此处保证句柄不悬挂、可重建）
    HWND kids[] = { g_hView, g_hToc, g_hViewScroll, g_hTooltip, g_hImageview, g_hHomepage };
    for (HWND h : kids) { if (h && IsWindow(h)) DestroyWindow(h); }
    g_hView = g_hToc = g_hViewScroll = g_hTooltip = g_hImageview = g_hHomepage = nullptr;
    s_hostParent = nullptr;

    // 释放管线对象（VirtualDoc 析构对后台线程做有界等待；句柄已清空，随后可重建）
    // S-1 阶段 2：先经 TabManager 释放所有标签实例（每个含独立 Book + VirtualDoc + worker），
    // g_vd 为激活别名，不再单独 reset。
    if (g_tabs) g_tabs->clear();
    g_bootstrap.reset();
    g_toc.reset();
    g_scrollbar.reset();
    g_cMain.reset();
    g_cTooltip.reset();
    g_cImage.reset();
    g_cHome.reset();
    g_states.isLoaded = false;
    g_states.homeActive = false;
}

// ================= 打开 / 完成回调（原 WM_EPUB_OPEN / WM_EPUB_PARSED / WM_LOAD_ERROR /
//                                WM_EPUB_CACHE_UPDATED 搬移） =================

bool open_book_path(const std::wstring& path)
{
    OutputDebugStringW(L"[open_book_path] called: ");
    OutputDebugStringW(path.c_str());
    OutputDebugStringW(L"\n");
    sr_dbg("[open_book_path] " + w2a(path));

    // Do not replace the current book while a previous parser still owns it.
    if (g_parse_task.valid() &&
        g_parse_task.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        // batch32 D2：解析进行中不再直接丢弃请求——登记 pending，在
        // on_book_parsed / on_book_load_error 完成点自动补开（最后一次请求生效）。
        g_pendingOpen = path;
        SetStatus(STATUSBAR_INFO, L"正在加载其他文件，完成后将自动打开所选书籍…");
        OutputDebugStringW(L"parse busy -> pending open\n");
        return false;
    }
    if (g_parse_task.valid()) {
        try { g_parse_task.get(); } catch (...) {}
    }

    if (!g_cMain || !g_toc) return false;   // 宿主未创建时拒绝打开（先 create_render_host）
    if (!g_tabs) g_tabs = std::make_unique<TabManager>();

    // S-1 阶段 2：找到（或新建）该路径的文档实例。add() 内部经 BookFactory 创建
    // 独立 Book + 独立 VirtualDoc（自带 worker）；格式不支持返回 -1。
    int idx = g_tabs->findByPath(path);
    if (idx < 0)
    {
        idx = g_tabs->add(path);
        if (idx < 0)
        {
            SetStatus(STATUSBAR_INFO, L"不支持的文件格式（支持 epub/mobi/azw/azw3/prc/djvu/txt）");
            OutputDebugStringW(L"不支持的文件格式\n");
            return false;
        }
    }

    TabDoc* tab = g_tabs->at(idx);
    if (!tab || !tab->book || !tab->vd) return false;

    // 已加载实例：直接瞬时激活（无 Book::load、无重排），切换应 <100ms。
    if (tab->loaded)
    {
        g_tabs->activate(idx);
        return true;
    }

    // 未加载实例：绑定激活指针 → 异步解析这一本（其余标签实例保持存活）。
    g_tabs->bind(idx);

    const std::uint64_t loadGeneration = g_loadGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
    tab->loadGen = loadGeneration;

    // 清理共享渲染容器（重绑到新实例前的占位），不动其他标签的 Book/VD 实例。
    // B4：打开书籍即退出首页伪书状态（首页兜底只在无书时出现）。
    g_states.homeActive = false;
    g_cMain->clear();
    g_cImage->clear();
    g_cTooltip->clear();
    tab->book->clear();
    g_toc->clear();
    tab->vd->clear();
    InvalidateRect(g_hView, nullptr, TRUE);
    InvalidateRect(g_hToc, nullptr, TRUE);

    // The worker owns an immutable book handle and path for its entire lifetime.
    // UI state (TOC, font index and window invalidation) is updated on the UI thread.
    const std::shared_ptr<Book> loadingBook = tab->book;
    SetStatus(STATUSBAR_INFO, L"正在加载...");
    g_parse_task = std::async(std::launch::async, [path, loadingBook, loadGeneration] {
        try
        {
            if (!fs::exists(path))
            {
                std::string txt = "[Book] 文件不存在: " + w2a(path) + "\n";
                OutputDebugStringA(txt.c_str());
                // B4：worker → UI 投递经中性 plat::post_to_ui（Win 内部仍 PostMessageW）。
                plat::post_to_ui(g_hWnd, WM_LOAD_ERROR, loadGeneration,
                    reinterpret_cast<std::uintptr_t>(DupPath(L"文件不存在")));
                return;
            }

            if (!loadingBook || !loadingBook->load(path))   // 宽路径直达
            {
                std::string txt = "[Book] 打开失败: " + w2a(path) + "\n";
                OutputDebugStringA(txt.c_str());
                // 细粒度错误（如 pdfium 的 last_error）优先透传到错误页
                std::string detail = loadingBook ? loadingBook->get_error() : std::string();
                plat::post_to_ui(g_hWnd, WM_LOAD_ERROR, loadGeneration,
                    reinterpret_cast<std::uintptr_t>(DupPath(detail.empty()
                        ? L"打开文件失败或文件格式不受支持"
                        : a2w(detail).c_str())));
                return;
            }
            // C4：解析成功后清理临时字体目录里 24h 前的旧字体文件。
            // 此时新书字体尚未写盘（build_font_index 在 on_book_parsed 的 UI 线程执行），
            // 只删旧文件避免与写盘竞态；删除失败（占用中）静默忽略。
            clear_temp_fonts();
            plat::post_to_ui(g_hWnd, WM_EPUB_PARSED, loadGeneration, 0);
        }
        catch (const std::exception& e)
        {
            auto* buf = DupPath(a2w(e.what()).c_str());
            plat::post_to_ui(g_hWnd, WM_LOAD_ERROR, loadGeneration,
                reinterpret_cast<std::uintptr_t>(buf));
        }
        catch (...)
        {
            plat::post_to_ui(g_hWnd, WM_LOAD_ERROR, loadGeneration,
                reinterpret_cast<std::uintptr_t>(DupPath(L"未知错误")));
        }
    });
    return true;
}

// ---- S-1 阶段 2：壳层驱动的多标签实例 API ----
// 仅创建该路径的文档实例（Book + VD + worker），不加载。返回索引，-1=格式不支持/超限。
int tabs_add_instance(const std::wstring& path)
{
    if (!g_tabs) g_tabs = std::make_unique<TabManager>();
    const int found = g_tabs->findByPath(path);
    if (found >= 0) return found;
    return g_tabs->add(path);
}

void tabs_rebuild(const std::vector<std::wstring>& paths)
{
    if (!g_tabs) g_tabs = std::make_unique<TabManager>();
    g_tabs->clear();
    for (const auto& p : paths) g_tabs->add(p);
}

bool tabs_switch(int idx)
{
    if (!g_tabs) return false;
    TabDoc* t = g_tabs->at(idx);
    if (!t) return false;
    if (t->loaded) { g_tabs->activate(idx); return true; }
    return open_book_path(t->path);
}

void tabs_close(int idx)
{
    if (g_tabs) g_tabs->erase(idx);
}

int tabs_find_path(const std::wstring& path)
{
    return g_tabs ? g_tabs->findByPath(path) : -1;
}

long long tabs_last_switch_us()
{
    return g_tabs ? g_tabs->lastSwitchUs() : 0;
}

// batch32 D2：补开解析忙期间暂存的书（最后一次请求生效；此时解析必已完成，
// open_book_path 的忙检查会直接放行并启动下一次解析）
void flush_pending_open()
{
    if (g_pendingOpen.empty()) return;
    const std::wstring path = std::move(g_pendingOpen);
    g_pendingOpen.clear();
    OutputDebugStringW(L"[flush_pending_open] ");
    OutputDebugStringW(path.c_str());
    OutputDebugStringW(L"\n");
    open_book_path(path);
}

void on_book_parsed(std::uint64_t generation)
{
    sr_dbg("[on_book_parsed] gen=" + std::to_string(generation));
    // batch32 D2：解析忙期间暂存的开书请求，在完成点（成功/失败）自动补开
    flush_pending_open();
    if (generation != g_loadGeneration.load(std::memory_order_acquire))
        return; // stale completion from an older load request

    // S-1 阶段 2：解析完成回绑到发起该请求的标签实例。解析串行（g_parse_task 守卫），
    // 但期间用户可能已切走；用 generation 找回目标实例，确保 Book/VD 归属正确。
    if (g_tabs)
    {
        const int genIdx = g_tabs->findByGen(generation);
        if (genIdx >= 0)
        {
            if (genIdx != g_tabs->activeIndex()) g_tabs->bind(genIdx);
            TabDoc* genTab = g_tabs->at(genIdx);
            if (genTab)
            {
                genTab->loaded = true;
                genTab->savedOffset.store(0.0f, std::memory_order_relaxed);
            }
        }
    }

    // 宿主已销毁（或在途完成的收尾竞态）时不再触碰已释放的管线对象
    if (!g_vd || !g_cMain || !g_book) return;

    if (!g_states.isLoaded) {
        g_states.isLoaded = true;
    }
    g_states.homeActive = false;   // B4：书籍解析完成，退出首页伪书状态
    // B3 #31：帧率定时器启停走中性槽（MainFrame wxTimer）；global 仅作在役守卫。
    if (!g_framerateTimer && g_cfg.displayFrameRate)
    {
        g_framerateTimer = 1;
        if (g_timer_sink) g_timer_sink(1, true);
    }
    g_vd->clear();
    g_recorder->flush();
    g_recorder->openBook(g_book->get_book_path());

    if (g_cMain)
    {
        g_cMain->set_book(g_book);
        if (g_cfg.enableEPUBFonts) g_cMain->build_font_index(make_temp_dir());
    }
    if (g_toc && g_book) g_toc->Load(g_book->get_ocf_package());
    DumpBookRecord();


    // 更新设置
    auto& record = g_recorder->m_book_record;
    auto spine_id = record.lastSpineId;
    g_offsetY.store(record.lastOffset, std::memory_order_relaxed);
    g_cfg.font_size = record.fontSize > 0 ? record.fontSize : g_cfg.default_font_size;
    g_cfg.line_height = record.lineHeightMul > 0 ? record.lineHeightMul : g_cfg.default_line_height;
    g_cfg.document_width = record.docWidth > 0 ? record.docWidth : g_cfg.default_document_width;


    const auto& spine = g_book->get_spine();
    const int spine_size = (int)spine.size();
    // C2：空 spine（异常书）直接保护返回，避免下方索引越界
    if (spine_size <= 0) return;
    // C2：DB 记录的 lastSpineId 可能大于新书 spine 数量（旧书记录被新书复用）→ clamp
    spine_id = std::clamp(spine_id, 0, spine_size - 1);
    SendMessage(g_hViewScroll, SBM_SETSPINECOUNT, spine_size, 0);

    g_cfg.enableCSS = record.enableCSS;

    g_cfg.enableGlobalCSS = record.enableGlobalCSS;

    g_cfg.enableCustomFont = record.enableCustomFont;

    // B3 #19：菜单勾选同步走中性槽（wxMenuBar::Check），不再直连原生菜单句柄。
    if (g_menu_sync_sink) g_menu_sync_sink();

    g_cfg.font_name = record.fontName;
    g_vd->load_book();
    g_vd->load_html(g_book->get_spine()[spine_id].href);

    // F2.2：换书清空上一本的搜索结果浮窗/进度（0/0 回放 → ViewWindow 清态）
    plat::post_to_ui(g_hView, WM_SEARCH_UPDATE, 0, 0);

    UpdateCache();          // 复用前面给出的 UpdateCache()


    plat::post_to_ui(g_hWnd, WM_SIZE, 0, 0);

    SetStatus(STATUSBAR_INFO, L"加载完成");

    if (record.totalWords <= 0)
    {
        record.totalWords = g_book->get_total_words();
        g_recorder->flush();
        DumpBookRecord();

    }

    SetForegroundWindow(g_hWnd);          // 关键：把输入焦点抢过来
}

// B5：错误页渲染体（中性契约槽位与 Win 投递层共用；msg 为 UTF-16 错误文案）。
static void render_load_error_msg(std::uint64_t gen, const std::wstring& msg)
{
    sr_dbg("[on_book_load_error] gen=" + std::to_string(gen));
    // batch32 D2：加载失败同样是解析完成点，补开暂存请求
    flush_pending_open();
    if (gen != g_loadGeneration.load(std::memory_order_acquire)) return;
    if (!g_cMain) return;

    SetStatus(STATUSBAR_INFO, msg.c_str());
    OutputDebugStringW(msg.c_str());
    OutputDebugStringW(L"\n");
    // 加载失败页面：在阅读区渲染本地错误 HTML（此前仅状态栏一行字，提示不明显）
    {
        auto esc = [](const std::wstring& s) {
            std::wstring o;
            for (wchar_t c : s) {
                if (c == L'<') o += L"&lt;";
                else if (c == L'>') o += L"&gt;";
                else if (c == L'&') o += L"&amp;";
                else o += c;
            }
            return o;
        };
        const std::string html =
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
            "body{font-family:'Microsoft YaHei',sans-serif;background:#f7f7f9;margin:0;}"
            ".card{max-width:640px;margin:8vh auto;background:#fff;border:1px solid #e2e2e6;"
            "border-radius:10px;padding:32px 40px;box-shadow:0 6px 24px rgba(0,0,0,.06);}"
            "h1{font-size:22px;color:#d94f3d;margin:0 0 12px;}p{color:#444;line-height:1.7;}"
            "</style></head><body><div class=\"card\">"
            "<h1>&#9888; " + w2a(lang::tr_or("msg.load_failed_title", L"文件加载失败")) + "</h1>"
            "<p>" + w2a(lang::tr_or("msg.load_failed_body",
                L"无法打开该文件：可能是不支持的格式、文件损坏或解包器遇到错误。")) + "</p>"
            "<p>" + w2a(lang::tr_or("msg.load_failed_detail", L"详细信息：")) + "<b>" +
            w2a(esc(msg)) + "</b></p>"
            "<p>EPUB / MOBI / AZW3 / PDF / DJVU / CHM / CBZ / CBR / TXT / HTML / MD</p>"
            "</div></body></html>";
        if (g_cMain) {
            g_cMain->clear();
            auto doc = litehtml::document::createFromString(
                { html.c_str(), litehtml::encoding::utf_8 }, g_cMain.get(), litehtml::master_css, g_globalCSS);
            if (doc) {
                doc->render(g_cfg.document_width);
                g_cMain->m_doc = std::move(doc);
            }
        }
    }
    InvalidateRect(g_hView, nullptr, TRUE);
}

// Win 投递层旧入口：LPARAM 携带 CoTaskMemFree 堆串；释放后转中性错误页渲染体。
void on_book_load_error(WPARAM wp, LPARAM lp)
{
    wchar_t* msg = (wchar_t*)lp;
    render_load_error_msg(static_cast<std::uint64_t>(wp),
        msg ? std::wstring(msg) : std::wstring());
    CoTaskMemFree(msg);
}

void on_cache_updated(WPARAM wp, LPARAM lp)
{
    // B1 性能：每章文件日志已删除
    if (!g_vd || !g_cMain) return;   // 宿主已销毁时的收尾竞态防护

    // S-1 阶段 2：多实例消息路由——后台标签 worker 的装配消息不得污染激活视图。
    // ownerTag==0 为兼容旧路径（单例）；非 0 时必须与当前激活实例一致。
    const int owner = vd_cache_owner(wp);
    const TabDoc* activeTab = g_tabs ? g_tabs->active() : nullptr;
    const int activeTag = activeTab ? activeTab->ownerTag : 0;
    if (owner != 0 && owner != activeTag) return;
    wp &= EPUB_CACHE_FLAG_MASK;   // 去掉 owner 位，.flags 恢复为低 16 位

    // V-1：重排/锚点标志随消息（WPARAM 位）携带，per-task 无跨消息误消费
    if (wp & EPUB_CACHE_F_RELOAD) {
        float vd_height;
        {
            std::lock_guard<std::mutex> lk(g_vdStateMtx);
            vd_height = g_vd->m_height;
        }
        g_offsetY.store(g_vd->m_percent * vd_height,
            std::memory_order_relaxed);
    }

    float delta = vd_decode_cache_delta(lp);
    // 原子 += delta
    float old = g_offsetY.load(std::memory_order_relaxed);
    float desired;
    do {
        desired = old + delta;
    } while (!g_offsetY.compare_exchange_weak(old, desired,
        std::memory_order_relaxed,
        std::memory_order_relaxed));

    {
        // 分章渲染：从 VirtualDoc 取章节文档快照（shared_ptr 浅拷贝），重建前缀和
        std::vector<litehtml::document::ptr> docs;
        std::vector<float> heights;
        g_vd->snapshot_docs(docs, heights);
        g_cMain->adopt_docs(std::move(docs), std::move(heights));
    }

    if (wp & EPUB_CACHE_F_ANCHOR) {
        float gy = 0.0f;
        if (g_cMain->doc_of_id(g_vd->m_anchor_id.c_str(), &gy)) {
            g_offsetY.store(gy,
                std::memory_order_relaxed);
        }
    }

    // F2.2：分页模式下搜索跳转吸附到命中所在页页首（验收 5：经 goto_page 落页）
    if (g_vd->consume_search_page_snap()) {
        const int pg = g_vd->paged_current_page();
        if (pg >= 0) g_vd->goto_page(pg);
    }

    // F2.2：查找/搜索跳转链桥接——目标章装配完成后把待高亮查询交给容器
    //（锚点注入已把命中行置于视口顶部，present 消费 m_pending_highlight 时
    // 命中文本在当帧可见，find_and_select 才能命中——纯文本只含当帧可视文字）
    if (!g_find_pending.empty()) {
        g_cMain->m_pending_highlight = g_find_pending;
        g_find_pending.clear();
        // 高亮矩形在 present 尾部才计算（当帧已换页），定时补绘一帧
        SetTimer(g_hView, SR_FIND_HL_TIMER, 260, nullptr);
    }

    UpdateCache();

    InvalidateRect(g_hView, nullptr, TRUE);
}

// ================= 最小命令面（原 WM_COMMAND 各命令体搬移） =================

void goto_spine(int spine_id)
{
    // 与目录点击同一跳转路径："#page=N" 约定为第 N 个 spine 块（1 基，内部换算 0 基）
    if (!g_vd || !g_states.isLoaded) return;
    g_vd->OnTreeSelChanged("#page=" + std::to_string(spine_id + 1));
}

void reload()
{
    // 原 ID_EPUB_RELOAD 命令体：仅在书籍已加载时重排
    if (g_vd && g_states.isLoaded) { g_vd->reload(); }
}

void font_size_step(float delta)
{
    // 原 ID_FONT_BIGGER / ID_FONT_SMALLER 命令体：放大钳上限 72，缩小钳下限 8
    if (delta > 0) { g_cfg.font_size = std::min(g_cfg.font_size + delta, 72.0f); }   // 上限 72
    else           { g_cfg.font_size = std::max(g_cfg.font_size + delta, 8.0f); }    // 下限 8
    if (g_cMain) { g_cMain->clear_font_cache(); }
    if (g_vd) { g_vd->reload(); }   // 重新加载并排版
}

void font_size_reset()
{
    // 原 ID_FONT_RESET 命令体：恢复默认字号
    g_cfg.font_size = g_cfg.default_font_size;   // 默认字号
    if (g_cMain) { g_cMain->clear_font_cache(); }
    if (g_vd) { g_vd->reload(); }
}

void line_height_step(float delta)
{
    // 原 ID_LINE_HEIGHT_UP / ID_LINE_HEIGHT_DOWN 命令体：上限 3.0，下限 1.0
    if (delta > 0) { g_cfg.line_height = std::min(g_cfg.line_height + delta, 3.0f); }
    else           { g_cfg.line_height = std::max(g_cfg.line_height + delta, 1.0f); }
    if (g_vd) { g_vd->reload(); }
}

void line_height_reset()
{
    // 原 ID_LINE_HEIGHT_RESET 命令体：恢复默认行高
    g_cfg.line_height = g_cfg.default_line_height;  // 默认行高
    if (g_vd) { g_vd->reload(); }
}

void doc_width_step(float delta)
{
    // 原 ID_WIDTH_BIGGER / ID_WIDTH_SMALLER 命令体：上限 2000，下限 300
    if (delta > 0) { g_cfg.document_width = std::min(g_cfg.document_width + delta, 2000.0f); }
    else           { g_cfg.document_width = std::max(g_cfg.document_width + delta, 300.0f); }
    if (g_vd) { g_vd->reload(); }   // 仅重新排版即可
}

void doc_width_reset()
{
    // 原 ID_WIDTH_RESET 命令体：恢复默认宽度
    g_cfg.document_width = g_cfg.default_document_width;   // 默认宽度
    if (g_vd) { g_vd->reload(); }
}

void zoom_step(float delta)
{
    // 原 ID_ZOOM_BIGGER / ID_ZOOM_SMALLER 命令体：上限 5.0，下限 0.25
    if (!g_cMain) return;   // 与旧菜单命令同前置：宿主未创建时无缩放对象
    if (delta > 0) { g_cMain->m_zoom_factor = std::min(g_cMain->m_zoom_factor + delta, 5.0f); }
    else           { g_cMain->m_zoom_factor = std::max(g_cMain->m_zoom_factor - delta, 0.25f); }
    if (g_vd) { g_vd->reload(); }
}

void zoom_reset()
{
    // 原 ID_ZOOM_RESET 命令体：恢复 1.0
    if (!g_cMain) return;
    g_cMain->m_zoom_factor = 1.0f;
    if (g_vd) { g_vd->reload(); }
}

bool is_book_loaded()
{
    return g_states.isLoaded;
}
