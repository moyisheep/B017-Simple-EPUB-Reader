// HostScroll.cpp — B1：滚动引擎子系统。
// 从 HostContract.cpp 提取，独立编译单元。改滚动逻辑只重编本文件。
#include "HostInternal.h"
#include "FlowPlan.h"

namespace ui_portable {

// 平滑滚动是否跑全局坐标：只有连续流（章带模型 + 高度表就绪）才有 G。
static bool smooth_global_active() {
    return g_host.active && g_host.active->book && stream_scroll_active() &&
           book_metrics_active();
}

// 当前视口顶的全局坐标 G。
static double smooth_global_pos() {
    return g_host.active->bookMetrics.prefix(g_host.active->cur_spine) +
           static_cast<double>(g_host.active->scroll_y);
}

static double smooth_global_max() {
    return flow::max_global(g_host.active->bookMetrics, viewport_h_doc());
}

// D5 诊断：滚动账目打点（SR_SCROLL_TRACE=1）。一次滚动要看清「滚动量 → 位移 → 页码」
// 三段的中间量：模式、当前单元高度、高度表总高/前缀、章内偏移，缺一项就无法判断
// 是「局部 px 被换算成全局坐标」出错还是「高度表本身退化」。
// 面包屑：滚动/晋升这类「操作序列」在偶发崩溃时要能重放（见主循环异常处理器）。
void scroll_crumb(const char* kind, double dy)
{
    if (!g_host.active) return;
    obs::crumb(std::string("scroll/") + kind,
               "dy=" + std::to_string(static_cast<int>(dy)) +
                   " spine=" + std::to_string(g_host.active->cur_spine) +
                   " y=" + std::to_string(static_cast<int>(g_host.active->scroll_y)) +
                   " doc_h=" + std::to_string(static_cast<int>(g_host.active->doc_h)));
}

void d5_scroll_trace(const char* tag, double dy)
{
    static const bool on = std::getenv("SR_SCROLL_TRACE") != nullptr;
    if (!on || !g_host.active || !g_host.active->book) return;
    scrollmetrics::BookMetrics& bm = g_host.active->bookMetrics;
    const int spine = g_host.active->cur_spine;
    const bool measured = bm.count() > 0 &&
        bm.chapter(spine).state == scrollmetrics::MeasureState::Measured;
    std::fprintf(stderr,
        "[scroll] %-8s dy=%.1f mode=%d stream=%d paged=%d gAct=%d spine=%d scroll=%.1f "
        "doc_h=%.1f total=%.1f units=%d h(spine)=%.2f prefix=%.1f measured=%d vh=%.1f zoom=%.2f\n",
        tag, dy, static_cast<int>(resolve_scroll_mode()), (int)stream_scroll_active(),
        (int)pg_is_paged(), (int)smooth_global_active(), spine,
        static_cast<double>(g_host.active->scroll_y), static_cast<double>(g_host.active->doc_h),
        bm.total(), bm.count(), bm.height(spine), bm.prefix(spine), (int)measured,
        static_cast<double>(viewport_h_doc()), static_cast<double>(g_host.active->zoom));
    std::fflush(stderr);
}

float scroll_limit_doc() {
    const ScrollMode mode = resolve_scroll_mode();
    const float vh = pg_is_paged() ? pg_viewport_h_doc() : viewport_h_doc();
    if (reading::cont::mode_continuous(mode)) {
        if (!book_metrics_active()) return std::max(0.0f, g_host.active->doc_h - vh);
        return static_cast<float>(std::max(
            0.0, g_host.active->bookMetrics.total() - static_cast<double>(vh)));
    }
    const float next = mode_continuous(mode) ? cont_next_height() : 0.0f;
    return reading::cont::scroll_limit(g_host.active->doc_h, next, vh, mode);
}

float stream_anchor_max_y() {
    return std::max(0.0f, g_host.active->doc_h);
}

float continuous_max_y() {
    return std::max(0.0f, g_host.active->doc_h - viewport_h_doc());
}

void spread_scroll_stream(float dy) {
    TabState* a = g_host.active;
    if (!a || !a->book) return;
    ensure_book_metrics();
    if (!book_metrics_active()) return;
    scrollmetrics::BookMetrics& bm = a->bookMetrics;
    const int units = bm.count();
    if (units <= 0) return;
    const float vh = g_host.canvas
        ? static_cast<float>(g_host.canvas->GetClientSize().y) : viewport_h_doc();
    const double maxG = std::max(0.0, bm.total() - static_cast<double>(vh));
    const int unit = std::clamp(stream_anchor_unit(), 0, units - 1);
    const double g = bm.prefix(unit) + static_cast<double>(a->scroll_y);
    const double g2 = std::clamp(g + static_cast<double>(dy), 0.0, maxG);
    const scrollmetrics::ChapterPos pos = bm.locate(g2);
    if (pos.spine < 0) return;
    const int target = std::clamp(pos.spine, 0, units - 1);
    a->spreadIndex = target;
    const int first = spread_unit_first_spine(target);
    const int n = static_cast<int>(a->book->get_spine().size());
    const int newCur = first >= 0 ? std::clamp(first, 0, std::max(0, n - 1)) : a->cur_spine;
    if (newCur != a->cur_spine) {
        float h = 0.0f;
        stream_ensure_doc(newCur, h);
        cont_promote(newCur > a->cur_spine ? 1 : -1, 0.0f, newCur);
        if (a->cur_spine != newCur) return;
    }
    a->scroll_y = static_cast<float>(std::max(0.0, g2 - bm.prefix(target)));
    a->doc_h = static_cast<float>(bm.height(target));
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = a->cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(a->scroll_y);
    }
    if (g_host.canvas) g_host.canvas->Refresh(false);
    sync_nav();
}

void continuous_scroll_stream(float dyDoc, bool light) {
    TabState* a = g_host.active;
    if (!a || !a->book) return;
    const int n = static_cast<int>(a->book->get_spine().size());
    if (n <= 0) return;
    ensure_book_metrics();
    const float vh = viewport_h_doc();
    if (!book_metrics_active()) {
        // 总高未知（开书早期）：整量排队，等高度表建好再一次性补上。
        // 不在这里做局部滚动——那会让同一份量在补发时被算两次。
        // 旧行为是**直接返回**（滚动被静默丢弃），表现为「刚打开时滚不动」。
        a->contPendingScroll += static_cast<double>(dyDoc);
        d5_scroll_trace("queued", a->contPendingScroll);
        return;
    }
    if (a->contPendingScroll != 0.0) {
        const double queued = a->contPendingScroll;
        a->contPendingScroll = 0.0;
        d5_scroll_trace("flush_q", queued);
        dyDoc += queued;
    }
    scrollmetrics::BookMetrics& bm = a->bookMetrics;
    // 坐标只在「表与真实文档高度同源」时成立：g = prefix(表) + scroll_y(真实)。
    // 开书早期/远跳刚落地时表里锚点章还是估算值，两个数不同源 -> 200 px 被换成
    // 跨若干章（实测同一步 200 px 跨 7 章、章末 200 px 落到 8 章之后）。真实高度
    // 已知就先回投，并对「前缀累加与总数自洽」做一次廉价的同源判定。
    if (a->doc_h > 0.0f) {
        const double tableH = bm.height(a->cur_spine);
        const double realH = static_cast<double>(a->doc_h);
        const double prefixEnd = bm.prefix(a->cur_spine) + tableH;
        if (std::fabs(tableH - realH) > 0.5 || std::fabs(prefixEnd - bm.total()) > 0.5 ||
            bm.prefix(a->cur_spine) < -0.5)
            metrics_record_measurement(a->cur_spine, a->doc_h);
    }
    // 小步（<=2 屏）只在章内空间里递推：按真实 doc_h 推进，一次最多跨一章，且必须
    // 该章文档已就绪；未就绪就钉在本章边界并把余量排队，绝不拿旧坐标去新表里换算。
    const double chainLimit = 2.0 * static_cast<double>(vh);
    if (std::fabs(static_cast<double>(dyDoc)) <= chainLimit) {
        double remaining = static_cast<double>(dyDoc);
        int guard = 0;
        while (remaining > 0.0 && guard++ <= n) {
            const double room = static_cast<double>(a->doc_h) - static_cast<double>(a->scroll_y);
            if (remaining < room) {
                a->scroll_y = static_cast<float>(static_cast<double>(a->scroll_y) + remaining);
                remaining = 0.0;
                break;
            }
            if (a->cur_spine + 1 >= n) {   // 书末：停在最后一章末
                a->scroll_y = std::max(0.0f, a->doc_h);
                remaining = 0.0;
                break;
            }
            const int next = a->cur_spine + 1;
            float nextH = 0.0f;
            if (!stream_ensure_doc(next, nextH)) {
                a->scroll_y = std::max(0.0f, a->doc_h);
                a->contPendingScroll += remaining;
                d5_scroll_trace("chain_wait", a->contPendingScroll);
                remaining = 0.0;
                break;
            }
            remaining -= std::max(0.0, room);
            cont_promote(+1, 0.0f, next);
        }
        while (remaining < 0.0 && guard++ <= n) {
            const double room = static_cast<double>(a->scroll_y);
            if (-remaining < room) {
                a->scroll_y = static_cast<float>(static_cast<double>(a->scroll_y) + remaining);
                remaining = 0.0;
                break;
            }
            if (a->cur_spine <= 0) {   // 书首：停在第一章顶
                a->scroll_y = 0.0f;
                remaining = 0.0;
                break;
            }
            const int prev = a->cur_spine - 1;
            float prevH = 0.0f;
            if (!stream_ensure_doc(prev, prevH)) {
                a->scroll_y = 0.0f;
                a->contPendingScroll += remaining;
                d5_scroll_trace("chain_wait", a->contPendingScroll);
                remaining = 0.0;
                break;
            }
            remaining += std::max(0.0, room);
            cont_promote(-1, 0.0f, prev);
            a->scroll_y = std::max(0.0f, a->doc_h);   // 新锚点从该章末继续向上
        }
        a->contPendingG = -1.0;
        stream_request_window();
        if (g_recorder) {
            g_recorder->m_book_record.lastSpineId = a->cur_spine;
            g_recorder->m_book_record.lastOffset = static_cast<int>(a->scroll_y);
        }
        scroll_crumb("chain", dyDoc);
        if (g_host.canvas) g_host.canvas->Refresh(false);
        if (!light) sync_nav();
        return;
    }
    // 远距离（>2 屏）：仍走高度表 + 逐章晋升；落点必须落在目标章内，
    // 落不进就这一帧不动并留痕——宁可少滚一帧，也不许跳到若干章之外。
    const double total = bm.total();
    const double maxG = std::max(0.0, total - static_cast<double>(vh));
    const double g = bm.prefix(a->cur_spine) + static_cast<double>(a->scroll_y);
    const double pendingG = a->contPendingG;
    a->contPendingG = -1.0;
    const double g2 = (dyDoc == 0.0f && pendingG >= 0.0)
        ? std::clamp(pendingG, 0.0, maxG)
        : std::clamp(g + static_cast<double>(dyDoc), 0.0, maxG);

    bool placed = false;
    for (int round = 0; round < 3 && !placed; ++round) {
        const scrollmetrics::ChapterPos pos = bm.locate(g2);
        if (pos.spine < 0) break;
        const int target = std::clamp(pos.spine, 0, n - 1);
        int guard = 0;
        bool blocked = false;
        while (a->cur_spine != target && guard++ <= n) {
            const int step = (target > a->cur_spine) ? 1 : -1;
            const int nxt = a->cur_spine + step;
            float h = 0.0f;
            litehtml::document* d = stream_ensure_doc(nxt, h);
            if (!d) {
                // 文档还没回投：钉在锚点章边界等它，位置只前进不后退（pending_g 保留）。
                a->contPendingG = g2;
                a->scroll_y = (step > 0) ? std::max(0.0f, a->doc_h) : 0.0f;
                blocked = true;
                break;
            }
            // h == 0 的空章/空白页也照此跨过：它不占高度，循环会继续走到真正的
            // 落点单元。旧判据把 h<=0 和「未就绪」混写，空章会让晋升永远卡死。
            cont_promote(step, 0.0f, nxt);
        }
        if (blocked) break;
        const double local = g2 - bm.prefix(a->cur_spine);
        if (local >= -1.0e-3 && local <= static_cast<double>(a->doc_h) + 1.0e-3) {
            a->scroll_y = std::clamp(static_cast<float>(local), 0.0f,
                                     std::max(0.0f, a->doc_h));
            placed = true;
        } else {
            // 结构性护栏：换算结果落不进目标章说明表与真实高度又不同源了。
            // 这一帧不动并留痕（trace 可见），不允许「滚 200 px 跳到 8 章之后」。
            d5_scroll_trace("guard_reject", local);
        }
    }
    scroll_crumb("global", dyDoc);
    stream_request_window();
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = a->cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(a->scroll_y);
    }
    if (g_host.canvas) g_host.canvas->Refresh(false);
    if (!light) sync_nav();
}

static void continuous_scroll(float dyDoc, bool light) {
    if (!stream_scroll_active()) return;
    if (std::fabs(dyDoc) < 1.0e-4f) { stream_apply_pending(); return; }
    extern int gPrefetchDirection;
    gPrefetchDirection = dyDoc > 0.0f ? 1 : -1;
    continuous_scroll_stream(dyDoc, light);
}

static void smooth_dbg_log(const char* tag, double dt, int step, float y);

void scroll_by_impl(int dy, bool light) {
    if (!g_host.canvas) return;
    d5_scroll_trace("by_in", dy);
    if (std::getenv("SR_BACKEND_TRACE")) {
        std::fprintf(stderr, "[scrollby] dy=%d scroll_y=%.1f home=%d\n", dy,
                     g_host.active ? g_host.active->scroll_y : -1.0f,
                     (g_host.active && g_host.active->homeActive) ? 1 : 0);
        std::fflush(stderr);
    }
    if (dy != 0) g_host.lastBandDir = dy > 0 ? 1 : -1;
    extern void scroll_prefetch_schedule();
    scroll_prefetch_schedule();
    if (spread_units_active()) {
        spread_scroll_stream(static_cast<float>(dy));
        return;
    }
    extern bool g_plCurrentPending;
    extern bool g_plJumpPending;
    extern double g_plJumpLocal;
    if (g_plCurrentPending && !g_host.active->doc) return;
    if (g_plJumpPending) {
        const float dyDoc = static_cast<float>(dy) / std::max(0.25f, g_host.active->zoom);
        const float vh = viewport_h_doc();
        g_plJumpLocal = std::clamp(g_plJumpLocal + static_cast<double>(dyDoc), 0.0,
                                   static_cast<double>(std::max(0.0f, g_host.active->doc_h - vh)));
        g_host.active->scroll_y = static_cast<float>(g_plJumpLocal);
        g_host.canvas->Refresh(false);
        return;
    }
    // 连续文本流走滚动条带复用：基帧按 scroll_y 差值平移复用，不能每帧作废
    // （换章/缩放/重排等身份变化由基帧元数据键兜底触发整帧重建）。
    const auto invT0 = std::chrono::steady_clock::now();
    if (!stream_scroll_active()) invalidate_base_frame();
    invalidate_hover_cache();
    smooth_dbg_log("inv", std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - invT0).count(), 0, 0.0f);
    if (pg_is_paged()) {
        const int h = std::max(1, g_host.canvas->GetClientSize().GetHeight());
        g_host.active->scroll_y = std::clamp(g_host.active->scroll_y + static_cast<float>(dy),
                                     0.0f, std::max(0.0f, g_host.active->doc_h - h));
    } else {
        const float dyDoc = static_cast<float>(dy) / std::max(0.25f, g_host.active->zoom);
        if (stream_scroll_active()) {
            const auto csT0 = std::chrono::steady_clock::now();
            d5_scroll_trace("cs_in", dyDoc);
            continuous_scroll(dyDoc, light);
            d5_scroll_trace("cs_out", dyDoc);
            const double csMs = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - csT0).count();
            smooth_dbg_log("cs", csMs, dy, g_host.active->scroll_y);
            return;
        }
        extern bool paged_single_handoff(float);
        if (paged_single_handoff(dyDoc)) return;
        g_host.active->scroll_y = std::clamp(g_host.active->scroll_y + dyDoc,
                                     0.0f, scroll_limit_doc());
    }
    if (g_recorder && !light) {
        g_recorder->m_book_record.lastSpineId = g_host.active->cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.active->scroll_y);
    }
    g_host.canvas->Refresh(false);
    if (!light) sync_nav();
}

void scroll_by(int dy) { scroll_by_impl(dy, false); }

static double smooth_now_ms() {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

static void smooth_dbg_log(const char* tag, double dt, int step, float y) {
    static const bool enabled = std::getenv("SR_SMOOTH_DBG") != nullptr;
    if (!enabled) return;
    static double t0 = smooth_now_ms();
    static FILE* fp = plat::fopen_utf8(settings_dir() + "smooth_debug.txt", "wb");
    if (!fp) return;
    std::fprintf(fp, "%s dt=%.1f step=%d y=%.1f @%.1f\n", tag, dt, step, y,
                 smooth_now_ms() - t0);
    std::fflush(fp);
}

static bool smooth_scroll_allowed() {
    if (!g_cfg.enableScrollAnimation) return false;
    if (!g_host.canvas || !g_host.active || !g_host.active->doc) return false;
    if (g_host.active->homeActive) return false;
    if (g_cfg.autoscroll_px > 0) return false;
    if (reading_comic_spread_active() || reading_fxl_spread_active() ||
        reading_vertical_active()) return false;
    if (pg_is_paged()) return false;
    extern bool g_plJumpPending;
    extern bool g_plCurrentPending;
    if (g_plJumpPending) return false;
    if (g_plCurrentPending && !g_host.active->doc) return false;
    return true;
}

// 平滑滚动节拍：wxTimer 在 Windows 上受 WM_TIMER 系统粒度限制（实测仍 ~15.6ms），
// 改用平台精确定时器（Win: timeSetEvent / Linux: 条件变量线程）按 4ms（~250Hz）触发；
// 回调线程只投递一次 UI 任务（合并标记防堆积），由 UI 线程推进动画并立即出帧。
// 4ms 周期 + 合并投递：单帧绘制约 5~6ms 自然成为节拍上限（~140-160fps），
// 绘制期间定时器只置合并标记不堆积，出帧节奏跟随真实绘制节奏。
namespace {
std::atomic<bool> g_scrollTickPosted{false};
uintptr_t g_scrollPreciseTimer = 0;

void scroll_precise_cb(void*) {
    if (g_scrollTickPosted.exchange(true)) return;
    if (!wxTheApp) {
        g_scrollTickPosted.store(false, std::memory_order_release);
        return;
    }
    wxTheApp->CallAfter([] {
        g_scrollTickPosted.store(false, std::memory_order_release);
        if (!g_host.canvas || !g_host.active) return;
        on_scroll_anim_tick();
    });
}

void scroll_timer_start() {
    if (g_scrollPreciseTimer == 0)
        g_scrollPreciseTimer = plat::start_precise_timer(4, true, scroll_precise_cb, nullptr);
    // 平台精确定时器不可用时退回 wxTimer（~66fps 兜底）。
    if (g_scrollPreciseTimer == 0 && g_host.scrollAnimTimer &&
        !g_host.scrollAnimTimer->IsRunning())
        g_host.scrollAnimTimer->Start(8);
}

void scroll_timer_stop() {
    if (g_scrollPreciseTimer != 0) {
        plat::stop_precise_timer(g_scrollPreciseTimer);
        g_scrollPreciseTimer = 0;
    }
    g_scrollTickPosted.store(false, std::memory_order_release);
    if (g_host.scrollAnimTimer) g_host.scrollAnimTimer->Stop();
}
} // namespace

void scroll_anim_shutdown() {
    g_host.smoothScroll.active = false;
    g_host.smoothScroll.accum = 0.0f;
    scroll_timer_stop();
}

void scroll_anim_stop(bool commit) {
    auto& ss = g_host.smoothScroll;
    if (!ss.active) return;
    smooth_dbg_log("stop", 0.0, 0, g_host.active ? g_host.active->scroll_y : -1.0f);
    ss.active = false;
    ss.accum = 0.0f;
    scroll_timer_stop();
    if (!commit || !g_host.active || !g_host.canvas) return;
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = g_host.active->cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.active->scroll_y);
    }
    sync_nav();
}

// 测试钩子读数：当前平滑滚动「目标」的全局位置。滚轮加速度这类判据要比的是
// 「这一次事件让应用决定滚多少」，用 target 而不是最终落点：target 在同一调用栈里
// 就能读到，不受重绘耗时、章高回投（prefix 漂移）影响。
// 测试钩子读数：动画是否在推进（「平滑滚动不平滑」专项要比「开/不开」两条腿）。
bool smooth_anim_active_for_test() { return g_host.smoothScroll.active; }

double smooth_target_g_for_test()
{
    const auto& ss = g_host.smoothScroll;
    if (!g_host.active) return 0.0;
    const double here = g_host.active->bookMetrics.prefix(g_host.active->cur_spine) +
                        static_cast<double>(g_host.active->scroll_y);
    if (!ss.active) return here;          // 没有动画时「目标」就是当前位置（不是过期 targetG）
    if (ss.global) return ss.targetG;
    return g_host.active->bookMetrics.prefix(g_host.active->cur_spine) +
           static_cast<double>(ss.target);
}

// 测试钩子专用（SIMP-34 F3）：把平滑滚动置成「active 但没有节拍」。
// 复现「平台定时器被别的消费者锁死」这种故障形态，断言滚轮会退化成普通滚动。
void smooth_scroll_stall_for_test()
{
    auto& ss = g_host.smoothScroll;
    ss.active = true;
    ss.global = smooth_global_active();
    ss.zoom = g_host.active ? g_host.active->zoom : 1.0f;
    ss.spine = g_host.active ? g_host.active->cur_spine : -1;
    ss.doc = g_host.active ? g_host.active->doc.get() : nullptr;
    ss.expected = g_host.active ? g_host.active->scroll_y : 0.0f;
    ss.target = ss.expected;
    ss.expectedG = smooth_global_pos();
    ss.targetG = ss.expectedG;
    ss.accum = 0.0f;
    ss.lastMs = smooth_now_ms() - 1000.0;   // 1000 ms 没有任何节拍
    scroll_timer_stop();
}

void smooth_scroll_wheel(int dy_px) {
    if (dy_px == 0) return;
    auto& ss = g_host.smoothScroll;
    if (!smooth_scroll_allowed()) {
        scroll_anim_stop(true);
        scroll_by(dy_px);
        return;
    }
    // SIMP-34 F3 节拍看门狗：动画 active 但上一次节拍已经过去 >250 ms，说明节拍丢了
    // （平台定时器被别的消费者锁死/系统挂起）。此时绝不吞输入：清掉动画状态，把这一次
    // 滚轮当普通滚动执行 —— 手感退化成「无动画」，而不是「滚轮失灵」。
    if (ss.active && smooth_now_ms() - ss.lastMs > 250.0) {
        smooth_dbg_log("stall", smooth_now_ms() - ss.lastMs, dy_px,
                       g_host.active ? g_host.active->scroll_y : -1.0f);
        scroll_anim_stop(false);
        ss.active = false;
        scroll_by(dy_px);
        return;
    }
    const bool global = smooth_global_active();
    d5_scroll_trace("wheel_in", dy_px);
    // 全局坐标系下换章（锚点/document 变化）不是上下文切换：目标与余量都还在
    // G 上，继续走就行，否则每过一章动画就重启一次（观感即章界顿一下）。
    const bool same_ctx =
        ss.active && ss.global == global &&
        (global ? true
                : ss.doc == g_host.active->doc.get() &&
                  ss.spine == g_host.active->cur_spine) &&
        std::fabs(ss.zoom - g_host.active->zoom) < 1.0e-4f;
    if (!same_ctx) {
        // 上下文切换（换文档/换章/全局↔局部）不能把没走完的余量丢掉：
        // 连发滚轮时每次切换都会丢一段，用户感受就是「滚不动」。
        float carry = 0.0f;
        if (ss.active) {
            if (ss.global) {
                carry = static_cast<float>(ss.targetG - smooth_global_pos());
            } else if (ss.doc == g_host.active->doc.get() &&
                       std::fabs(ss.zoom - g_host.active->zoom) < 1.0e-4f) {
                carry = ss.target - g_host.active->scroll_y;
            }
        }
        scroll_anim_stop(true);
        ss.active = true;
        ss.global = global;
        ss.target = g_host.active->scroll_y;
        ss.expected = g_host.active->scroll_y;
        ss.zoom = g_host.active->zoom;
        ss.spine = g_host.active->cur_spine;
        ss.doc = g_host.active->doc.get();
        ss.lastMs = smooth_now_ms();
        ss.accum = 0.0f;
        if (global) {
            ss.targetG = smooth_global_pos() + static_cast<double>(carry);
            ss.expectedG = smooth_global_pos();
        } else {
            ss.target += carry;
        }
        scroll_timer_start();
    }
    const float zoom = std::max(0.25f, ss.zoom);
    if (global) {
        // 目标直接落在全局坐标上并按「整本书」钳制：章界不再是动画边界，
        // 也就没有原来那条「越界即停止动画 + 一次 scroll_by 硬跳」的分支。
        const float prevRemain = static_cast<float>(ss.targetG - smooth_global_pos());
        if (prevRemain * static_cast<float>(dy_px) < 0.0f) ss.accum = 0.0f;
        ss.targetG = flow::clamp_global(g_host.active->bookMetrics,
                                       ss.targetG + static_cast<double>(dy_px) / zoom,
                                       viewport_h_doc());
        smooth_dbg_log("wheelG", 0.0, dy_px, static_cast<float>(ss.targetG));
        ss.target = g_host.active->scroll_y;
        ss.expected = g_host.active->scroll_y;
        ss.spine = g_host.active->cur_spine;
        ss.doc = g_host.active->doc.get();
        return;
    }
    float minY = 0.0f;
    float maxY = std::max(0.0f, g_host.active->doc_h - viewport_h_doc());
    if (continuous_handoff_eligible()) {
        float vmin = 0.0f, vmax = 0.0f;
        extern void band_virtual_bounds(float&, float&);
        band_virtual_bounds(vmin, vmax);
        const float nextH = vmax - g_host.active->doc_h;
        minY = vmin;
        maxY = std::max(maxY, vmax - viewport_h_doc());
        if (nextH > 0.0f) maxY = std::max(maxY, g_host.active->doc_h);
    }
    {
        const float prevRemain = ss.target - g_host.active->scroll_y;
        if (prevRemain * static_cast<float>(dy_px) < 0.0f) ss.accum = 0.0f;
    }
    ss.target += static_cast<float>(dy_px) / zoom;
    smooth_dbg_log("wheel", 0.0, dy_px, ss.target);
    if (ss.target < minY - 1.0e-3f || ss.target > maxY + 1.0e-3f) {
        const float cur = g_host.active->scroll_y;
        const int flush = static_cast<int>(std::lround((ss.target - cur) * zoom));
        ss.target = cur;
        if (flush != 0) {
            scroll_anim_stop(true);
            scroll_by(flush);
        }
    }
}

void on_scroll_anim_tick() {
    // SR_SMOOTH_DBG：整条 tick（推进 + 刷新 + Update 内的绘制）耗时
    struct TickDur {
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~TickDur() {
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0).count();
            smooth_dbg_log("dur", ms, 0, 0.0f);
        }
    } tickDur;
    auto& ss = g_host.smoothScroll;
    if (!ss.active) {
        scroll_timer_stop();
        return;
    }
    if (!g_host.active || !g_host.canvas || !g_host.active->doc ||
        std::fabs(ss.zoom - g_host.active->zoom) > 1.0e-4f || !smooth_scroll_allowed()) {
        scroll_anim_stop(true);
        return;
    }
    const bool global = ss.global;
    if (!global && (ss.doc != g_host.active->doc.get() ||
                    ss.spine != g_host.active->cur_spine)) {
        scroll_anim_stop(true);
        return;
    }
    const double now = smooth_now_ms();
    const double rawDt = now - ss.lastMs;
    ss.lastMs = now;
    if (rawDt > 250.0) {
        // 节拍中断（定时器被抢 / 系统挂起）后第一次回来：把余量一次性补上再收尾，
        // 不按「一帧最多 32 行」逐帧追（那会让用户看到一段很长的追赶动画）。
        const double zoomNow = std::max(0.25f, ss.zoom);
        double remDev = 0.0;
        if (global) remDev = (ss.targetG - smooth_global_pos()) * zoomNow;
        else remDev = (static_cast<double>(ss.target) - g_host.active->scroll_y) * zoomNow;
        const int step = static_cast<int>(std::lround(remDev));
        smooth_dbg_log("resume", rawDt, step, g_host.active ? g_host.active->scroll_y : -1.0f);
        scroll_anim_stop(false);
        if (step != 0) scroll_by_impl(step, true);
        if (g_host.canvas && g_host.canvas->IsShownOnScreen()) g_host.canvas->Update();
        return;
    }
    double dt = std::clamp(rawDt, 1.0, 64.0);
    float remain = 0.0f;
    if (global) {
        // 全局坐标下的余量：锚点章怎么换都不影响它，跨章因此自然连续。
        // 高度表在后台回投时 total 会变，目标每帧跟着上限收一次，不会滑出书尾。
        ss.targetG = std::clamp(ss.targetG, 0.0, smooth_global_max());
        const double gNow = smooth_global_pos();
        if (std::fabs(gNow - ss.expectedG) > 0.75) {
            scroll_anim_stop(true);
            return;
        }
        remain = static_cast<float>(ss.targetG - gNow);
    } else {
        const float cur = g_host.active->scroll_y;
        if (std::fabs(cur - ss.expected) > 0.75f) {
            scroll_anim_stop(true);
            return;
        }
        remain = ss.target - cur;
    }
    const float zoom = std::max(0.25f, ss.zoom);
    const float remPhys = remain * zoom;
    const float absRem = std::fabs(remPhys);
    if (absRem <= 2.0f) {
        const int step = static_cast<int>(std::lround(remPhys));
        if (step != 0) scroll_by_impl(step, true);
        if (g_host.canvas && g_host.canvas->IsShownOnScreen()) g_host.canvas->Update();
        scroll_anim_stop(true);
        return;
    }
    // 单帧位移上限 32 行（设备行）是条带重绘成本约束：一屏 ≈ 714 行要 22 帧 ≈ 0.4 s，
    // 十屏要 4.7 s，逐帧追完的观感就是「滚不动」。所以超过 kInstantJumpScreens 屏的余量
    // 不再逐帧追，本帧收尾并把目标交给 jump_to_global（带跨章晋升与待办队列，S5 已验精度）。
    // 这是刻意取舍：让长距离仍然跟手，就必须牺牲那段过渡动画（触控板中段量会感到一次硬切）。
    // 「一次性 scroll_by 大步」试过并否掉：一次调用最多推进到「下一章文档未就绪」处、把目标
    // 挂进 contPendingG，十屏只走 1058 px。
    constexpr float kMaxPhysStep = 32.0f;
    constexpr double kInstantJumpScreens = 1.0;
    const float instantJumpRows =
        std::max(1.0f, static_cast<float>(viewport_h_doc() * zoom * kInstantJumpScreens));
    if (absRem > instantJumpRows) {
        const double targetG = global
            ? ss.targetG
            : g_host.active->bookMetrics.prefix(g_host.active->cur_spine) +
              static_cast<double>(ss.target);
        smooth_dbg_log("jump", 0.0, static_cast<int>(std::lround(remPhys)), remain);
        scroll_anim_stop(true);
        jump_to_global(targetG);
        return;
    }
    const float k = 1.0f - std::exp(-static_cast<float>(dt) / 50.0f);
    // 按“位移绝对值 + 方向符号”计算步长：余量始终沿目标方向单调推进，
    // 避免有符号取整在尾段产生 ±1 来回过冲（观感为收尾抖动/卡顿）。
    // 单帧位移上限（设备行）：条带重绘代价随露出行数线性增长，限到 64 行内
    // 才能把每帧绘制压在 120+fps 预算里；余量在后续帧继续收敛。
    // 一屏以内：加一条速度下限（250 ms 走完剩余量），远一点的滚轮不拖沓。
    constexpr double kMaxAnimMs = 250.0;
    const float speedFloor = static_cast<float>(absRem * dt / kMaxAnimMs);
    const float wantMag = std::max(absRem * k + ss.accum, speedFloor);
    int mag = 0;
    if (wantMag >= kMaxPhysStep) {
        mag = static_cast<int>(kMaxPhysStep);
        ss.accum = 0.0f;
    } else {
        mag = static_cast<int>(std::lround(wantMag));
        if (mag < 1) mag = 1;
        ss.accum = std::clamp(wantMag - static_cast<float>(mag), -1.0f, 1.0f);
    }
    const int keep = static_cast<int>(std::floor(absRem));
    if (mag > keep) mag = std::max(1, keep);
    const int step = remain > 0.0f ? mag : -mag;
    const int old_spine = g_host.active->cur_spine;
    const void* old_doc = g_host.active->doc.get();
    const float old_h = g_host.active->doc_h;
    scroll_by_impl(step, true);
    ss.expected = g_host.active->scroll_y;
    const bool promoted =
        g_host.active->doc.get() != old_doc && g_host.active->cur_spine != old_spine;
    if (global) {
        // G 不随锚点改变：只同步身份，目标与余量原样保留（章界不再有 promo 重定基）。
        ss.expectedG = smooth_global_pos();
        ss.spine = g_host.active->cur_spine;
        ss.doc = g_host.active->doc.get();
        if (promoted) smooth_dbg_log("promoG", 0.0, step, static_cast<float>(ss.expectedG));
    } else if (promoted) {
        ss.target += g_host.active->cur_spine > old_spine ? -old_h : g_host.active->doc_h;
        ss.spine = g_host.active->cur_spine;
        ss.doc = g_host.active->doc.get();
        ss.accum = 0.0f;
        smooth_dbg_log("promo", 0.0, step, ss.expected);
    }
    smooth_dbg_log("tick", dt, step, ss.expected);
    if (g_host.canvas && g_host.canvas->IsShownOnScreen()) g_host.canvas->Update();
}

void on_scroll_prefetch_tick() {
    if (!g_host.canvas || !g_host.active || !g_host.active->doc) return;
    if (g_host.smoothScroll.active) return;
    extern bool band_cache_eligible();
    if (!band_cache_eligible() || !continuous_handoff_eligible()) return;
    TabState* a = g_host.active;
    if (a->doc.get() != g_host.prefetchDoc || a->cur_spine != g_host.prefetchSpine ||
        std::fabs(a->scroll_y - g_host.prefetchScrollY) > 0.5f ||
        !g_host.canvas->IsShownOnScreen())
        return;
    const wxSize sz = g_host.canvas->GetClientSize();
    const int w = std::max(1, sz.GetWidth());
    const int h = std::max(1, sz.GetHeight());
    const float dsf = static_cast<float>(g_host.canvas->GetContentScaleFactor());
    const int w_phys = std::max(1, static_cast<int>(std::lround(static_cast<float>(w) * dsf)));
    const int h_phys = std::max(1, static_cast<int>(std::lround(static_cast<float>(h) * dsf)));
    extern int band_find_slot(float, float, int, int);
    const int cur = band_find_slot(a->scroll_y, dsf, w_phys, h_phys);
    if (cur < 0) return;
    const BandSlotState& cb = g_host.bands[cur];
    const float scale = std::max(0.001f, a->zoom * dsf);
    const float span = static_cast<float>(cb.rows) / scale;
    const int other = 1 - cur;
    const float desired = g_host.lastBandDir >= 0 ? cb.base + span : cb.base - span;
    const BandSlotState& ob = g_host.bands[other];
    extern bool band_slot_meta_current(const BandSlotState&, int, int, float);
    if (band_slot_meta_current(ob, w_phys, h_phys, dsf) && ob.rows > 0) {
        const float ospan = static_cast<float>(ob.rows) / scale;
        const float vh = viewport_h_doc();
        if ((a->scroll_y >= ob.base - 0.01f && a->scroll_y + vh <= ob.base + ospan + 0.01f) ||
            std::fabs(ob.base - desired) < span * 0.5f)
            return;
    }
    extern bool band_render_slot(int, int, int, int, int, float, float, bool);
    (void)band_render_slot(other, w, h, w_phys, h_phys, dsf, desired, false);
}

} // namespace ui_portable
