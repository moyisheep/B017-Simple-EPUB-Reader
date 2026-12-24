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

// 反臂开关：复原 tick 跨章重定基的旧算法（walkedDoc + 章内 [0, doc_h-vh] 钳制），
// 同一二进制做「摘修法必须复现 126 DIP 差」的反证。正常路径只认全局目标 gTarget。
static bool tick_rebase_old() {
    static const bool old = std::getenv("SR_TICK_REBASE_OLD") != nullptr;
    return old;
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
    // 挂起余量的续跑：只要本次消费的是挂起量，就仍走「章内递推」通道（见下），
    // 不能因为累计后超过 2 屏切换成全局坐标远跳——那时高度表里邻章还是估算值，
    // 全局坐标换算会落入 guard_reject 并丢掉整笔挂起量（实测 30×600 只剩 1200）。
    bool hadQueued = false;
    if (a->contPendingScroll != 0.0) {
        const double queued = a->contPendingScroll;
        a->contPendingScroll = 0.0;
        d5_scroll_trace("flush_q", queued);
        dyDoc += queued;
        hadQueued = true;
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
    if (std::fabs(static_cast<double>(dyDoc)) <= chainLimit || hadQueued) {
        // D2 反臂开关：复原「邻章未就绪时把整笔 remaining 排进 contPendingScroll」的旧算法。
        static const bool oldPending = std::getenv("SR_CONT_PENDING_OLD") != nullptr;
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
                // 挂起的只能是「这一章装不下、要到后续章继续走」的余量：本步已用
                // scroll_y = doc_h 吃掉 room，再排整笔 remaining 就会在邻章到位时
                // 多走一个 room（实测跨章漂 +458.9 px，且随预排版到达时序变化）。
                a->contPendingScroll += oldPending
                    ? remaining
                    : std::max(0.0, remaining - std::max(0.0, room));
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
                // 同上（向上）：已用 scroll_y = 0 吃掉 room，挂起量 = remaining + room（≤0）。
                a->contPendingScroll += oldPending
                    ? remaining
                    : std::min(0.0, remaining + std::max(0.0, room));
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

double smooth_now_ms() {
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
    // SIMP-97（WCAG 动效降级）：系统「减少动画」时平滑滚动直接跳落点。
    if (plat::ui_reduce_motion()) return false;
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

// ============================================================
// 平滑滚动 v2（SIMP-34 重设计；设计与常量出处见
// handoffs/SIMP-34/scroll-design-v2.md 与附录 B 的跨平台对照）
//
// 模型：输入 → 目标（doc px）→ 三次 Hermite 曲线（v_end = 0，起速 C1 接续）
//      → 每帧按预算推进一步（预算由刷新率 T 与实测单位行成本 c_row 推导）。
//
// 相对旧实现被删掉的：指数收敛 k=1-exp(-dt/50)、写死的 32 行/帧上限、
// 250 ms 速度下限、余量>1 屏的 jump_to_global 硬跳、4 ms 固定节拍（250 Hz 过采样）。
// 保留的底层能力：目标+曲线推进、条带基帧 memmove、按 32 行分桶重画、文字栅格化。
// ============================================================
namespace {

// 帧间隔 T：显示器刷新率（取不到 → 60）。SR_FRAME_T 覆盖（120 Hz 靶判据用）。
double scroll_frame_T_ms() {
    static const double T = [] {
        if (const char* e = std::getenv("SR_FRAME_T")) {
            const double v = std::atof(e);
            if (v >= 4.0 && v <= 40.0) return v;
        }
        int hz = plat::display_refresh_hz();
        if (hz < 40 || hz > 400) hz = 60;   // 取不到（0）或异常值一律按 60
        return 1000.0 / static_cast<double>(hz);
    }();
    return T;
}

// 成本模型必须按「桶」算，不能按行：条带绘制本身是 32 设备行分桶的
//（newH = (|d|+31)/32*32），1 行与 32 行的绘制成本几乎相同（固定开销占大头）。
// 按行摊会把成本算高十几倍 → L 塌到 1 行 → 单格要几十帧、120 Hz 上 342 ms。
// 所以：bucketMs = 单帧绘制耗时 / 桶数；budget 也按桶取整。
struct RowCostModel {
    double ring[16] = {0.0};
    int n = 0;
    int pos = 0;
    double bucketMs = 2.5;   // 每个 32 行桶的绘制成本（初值来自旧实现实测）
    double present = 4.0;    // 每帧落屏成本

    void add(double paintMs, int rows, double presentMs) {
        const int buckets = std::max(1, (rows + 31) / 32);
        const double perBucket = paintMs / static_cast<double>(buckets);
        if (perBucket > 0.0 && perBucket < 50.0) {
            ring[pos] = perBucket;
            pos = (pos + 1) & 15;
            if (n < 16) ++n;
        }
        if (presentMs > 0.0 && presentMs < 40.0) present = present * 0.8 + presentMs * 0.2;
        if (n >= 3) {
            double tmp[16];
            std::copy(ring, ring + n, tmp);
            std::sort(tmp, tmp + n);
            const double med = tmp[n / 2];
            double sum = 0.0;
            int cnt = 0;
            for (int i = 0; i < n; ++i)   // 剔除 >3×中位数的尖峰（文本绘制有 120× 尖峰）
                if (tmp[i] <= med * 3.0) { sum += tmp[i]; ++cnt; }
            if (cnt > 0) bucketMs = std::clamp(sum / static_cast<double>(cnt), 0.05, 40.0);
        }
    }
};

RowCostModel g_scrollCost;

struct ScrollCurve {
    bool active = false;
    double t0 = 0.0;      // 曲线起点（单调时钟 ms）
    double Td = 0.0;      // 曲线时长（ms）
    double p0 = 0.0;      // 起点位置（doc px）
    double v0 = 0.0;      // 起点速度（doc px/ms）
    double p1 = 0.0;      // 目标位置（doc px）
    int spine = -1;
    const void* doc = nullptr;
    float zoom = 1.0f;
    bool programmatic = false;   // 程序发起（两端零速）vs 输入冲量（起速接续）
    bool global = false;         // true = p1 由全书全局目标 gTarget 投影（连续流）
    double gTarget = 0.0;        // 连续流唯一真值：全书全局坐标 G（prefix + local）
};

ScrollCurve g_curve;

// 输入→首帧延迟取证（SIMP-34 判据 B）：只记两个绝对时刻，差值由读端算。
//   input   t=<绝对单调时刻 ms>
//   firstpix t_input=<输入时刻> t_first=<该输入之后第一帧落屏完成时刻> dt=<差值>
double g_lastInputMs = 0.0;
bool g_firstPixPending = false;
double g_stepCarry = 0.0;      // 整数吸附残差（设备行，|carry| < 1）

// 输入/节拍诊断（SR_SCROLL_INPUTS=1 → settings/scroll_inputs.txt）：用于「滚一次之后
// 要等上一次滚完才响应」这类症状——必须看清「第二次输入到达瞬间」的完整状态。
void scroll_input_log(const char* tag, const char* fmt, ...) {
    static const bool on = std::getenv("SR_SCROLL_INPUTS") != nullptr;
    if (!on) return;
    static FILE* fp = plat::fopen_utf8(settings_dir() + "scroll_inputs.txt", "wb");
    if (!fp) return;
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t0).count();
    std::fprintf(fp, "%s t=%.2f ", tag, t);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(fp, fmt, ap);
    va_end(ap);
    std::fputc(10, fp);
    std::fflush(fp);
}

// 逐帧全字段日志（SR_SCROLL_FRAMES=1 → settings/scroll_frames.txt）：
// 尖峰归因需要「那一帧 + 前后各几帧」的完整字段，只有 dt/step 看不出是长任务还是累积爆发。
void scroll_frame_log(double frameMs, int rows, double y, int inflight, long long wkL,
                      long long uiL, int spine) {
    static const bool on = std::getenv("SR_SCROLL_FRAMES") != nullptr;
    if (!on) return;
    static FILE* fp = plat::fopen_utf8(settings_dir() + "scroll_frames.txt", "wb");
    if (!fp) return;
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t0)
                         .count();
    const double wallAbs = std::chrono::duration<double, std::milli>(
                               std::chrono::system_clock::now().time_since_epoch()).count();
    std::fprintf(fp, "frame t=%.1f w=%.0f ms=%.2f rows=%d carry=%.3f y=%.1f spine=%d inflight=%d wkL=%lld uiL=%lld",
                 t, wallAbs, frameMs, rows, g_stepCarry, y, spine, inflight, wkL, uiL);
    std::fputc(10, fp);
    std::fflush(fp);
}

// 滚动取证环（SR_TRACE_RING=1）：纯旁路的固定容量环形缓冲，记「时刻 + scroll + 帧类型」。
// 用途：诊断管道一次往返约 500 ms，抓不到鼠标事件造成的瞬时位移（±1 闪）和滚动中的单帧；
// 只能让应用自己按帧记，事后一次 dump。关闭即 return，只有**记录**不参与任何绘制/滚动决策。
namespace {

struct TraceEntry {
    unsigned long long seq = 0;   // 单调序号 = 时间顺序（环路回绕后仍可还原顺序）
    double ms = 0.0;              // steady_clock 相对进程启动的毫秒
    float scroll = 0.0f;          // 记录时的 scroll_y（物理 px）
    int type = 0;                 // 0=动画帧 1=整帧绘制 2=条带绘制 3=注入点击
    int a1 = 0;                   // 条带绘制记 d（本帧位移），其余 0
    int a2 = 0;                   // 条带绘制记 stripRows，其余 0
};

constexpr int kTraceCap = 2048;
TraceEntry g_trace[kTraceCap];
int g_traceHead = 0;              // 下一个写入位
int g_traceCount = 0;             // 已写入条数（到容量封顶）
unsigned long long g_traceSeq = 0;

}  // namespace

// 落点取证（SR_ARRIVE_DBG=1，只读）：末段每帧记 p1 / 吸附前浮点位移 / 吸附结果 / carry /
// 帧后位置，用来判定「收尾回跳 1 设备像素」到底是曲线/吸附把它推过落点，还是 llround 在
// 落点附近跨了 0.5。只写日志，不改任何滚动决策；关闭即 return。
// 三次 Hermite：h00·p0 + h10·Td·v0 + h01·p1（末速为零，零过冲的结构性来源）。
double curve_pos(const ScrollCurve& c, double t) {
    if (c.Td <= 0.0) return c.p1;
    const double u = std::clamp((t - c.t0) / c.Td, 0.0, 1.0);
    const double h00 = 2.0 * u * u * u - 3.0 * u * u + 1.0;
    const double h10 = u * u * u - 2.0 * u * u + u;
    const double h01 = -2.0 * u * u * u + 3.0 * u * u;
    return h00 * c.p0 + h10 * c.Td * c.v0 + h01 * c.p1;
}

double curve_vel(const ScrollCurve& c, double t) {
    if (c.Td <= 0.0) return 0.0;
    const double u = std::clamp((t - c.t0) / c.Td, 0.0, 1.0);
    const double d00 = 6.0 * u * u - 6.0 * u;
    const double d10 = 3.0 * u * u - 4.0 * u + 1.0;
    const double d01 = -6.0 * u * u + 6.0 * u;
    return (d00 * c.p0 + d10 * c.Td * c.v0 + d01 * c.p1) / c.Td;
}

// 时长规律取自 Chromium cc/animation/scroll_offset_animation_curve.cc：Td ∝ √Δ
//（单格 ≈120 设备 px → 182 ms）。滚轮上限 200 ms、程序发起 300 ms ——
// 与 Firefox 的 durationMaxMS≈200 / pages 150–300 收敛在同一档（见文档附录 B）。
double curve_duration_ms(double deltaDev, bool programmatic) {
    const double ad = std::fabs(deltaDev);
    if (ad < 0.5) return 0.0;
    const double cap = programmatic ? 300.0 : 200.0;
    return std::clamp(1000.0 * std::sqrt(ad) / 60.0, 60.0, cap);
}

void scroll_curve_begin(double now, double p0, double v0, double p1, bool programmatic,
                        double gTarget = 0.0, bool global = false) {
    ScrollCurve c;
    c.active = true;
    c.t0 = now;
    c.p0 = p0;
    c.p1 = p1;
    c.v0 = programmatic ? 0.0 : v0;
    c.programmatic = programmatic;
    c.global = global;
    c.gTarget = gTarget;
    c.spine = g_host.active ? g_host.active->cur_spine : -1;
    c.doc = g_host.active ? g_host.active->doc.get() : nullptr;
    c.zoom = g_host.active ? g_host.active->zoom : 1.0f;
    const double zoom = std::max(0.25f, c.zoom);
    double td = curve_duration_ms((c.p1 - c.p0) * zoom, programmatic);
    // 单调性（Hermite 先冲后收 = 过冲）的必要条件是 Td ≥ 3|Δ|/|v0|。
    // **绝不用延长 Td 来满足它**：Td 的上限是已批规格的硬约束，突破上限会让连滚时
    // 「剩余时长」涨到秒级（实测 40 格 0.3 s 后 Td_remain 10.4 s，用户感受=滚一次要等它滚完）。
    // 正确做法是让「速度连续性」让步：需要更长的 Td 时，把起速清零、从静止重新加速。
    // 用户感觉到的是「时长」，不是「速度是否连续」；|v0| ≪ |Δ| 时保持连续也毫无意义。
    if (!programmatic && c.v0 != 0.0 && (c.p1 - c.p0) * c.v0 > 0.0) {
        const double needTd = 3.0 * std::fabs(c.p1 - c.p0) / std::fabs(c.v0);
        if (needTd > td) c.v0 = 0.0;      // 让步支：起速清零，Td 保持在上限内
    }
    c.Td = td;
    g_curve = c;
    auto& ss = g_host.smoothScroll;
    ss.active = true;
    ss.zoom = c.zoom;
    ss.spine = c.spine;
    ss.doc = c.doc;
    ss.global = global;
    ss.target = static_cast<float>(c.p1);
    ss.expected = g_host.active ? g_host.active->scroll_y : static_cast<float>(c.p0);
    ss.accum = 0.0f;
    ss.lastMs = now;
}

std::atomic<bool> g_scrollTickPosted{false};
uintptr_t g_scrollPreciseTimer = 0;
int g_scrollTimerPeriod = 0;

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
    const int period = std::max(4, static_cast<int>(std::lround(scroll_frame_T_ms())));
    if (g_scrollPreciseTimer != 0 && g_scrollTimerPeriod != period) {
        plat::stop_precise_timer(g_scrollPreciseTimer);
        g_scrollPreciseTimer = 0;
    }
    if (g_scrollPreciseTimer == 0) {
        g_scrollPreciseTimer = plat::start_precise_timer(period, true, scroll_precise_cb, nullptr);
        g_scrollTimerPeriod = period;
    }
    if (g_scrollPreciseTimer == 0 && g_host.scrollAnimTimer &&
        !g_host.scrollAnimTimer->IsRunning())
        g_host.scrollAnimTimer->Start(period);
}

void scroll_timer_stop() {
    if (g_scrollPreciseTimer != 0) {
        plat::stop_precise_timer(g_scrollPreciseTimer);
        g_scrollPreciseTimer = 0;
        g_scrollTimerPeriod = 0;
    }
    g_scrollTickPosted.store(false, std::memory_order_release);
    if (g_host.scrollAnimTimer) g_host.scrollAnimTimer->Stop();
}

} // namespace

void scroll_anim_shutdown() {
    g_curve = ScrollCurve{};
    g_host.smoothScroll.active = false;
    g_host.smoothScroll.accum = 0.0f;
    scroll_timer_stop();
}

void scroll_anim_stop(bool commit) {
    g_stepCarry = 0.0;
    if (!g_curve.active && !g_host.smoothScroll.active) return;
    smooth_dbg_log("stop", 0.0, 0, g_host.active ? g_host.active->scroll_y : -1.0f);
    g_curve.active = false;
    g_host.smoothScroll.active = false;
    g_host.smoothScroll.accum = 0.0f;
    scroll_timer_stop();
    if (!commit || !g_host.active || !g_host.canvas) return;
    // 滚动期间可能走了「重复上一帧」的兜底（章界整场景重画被推迟），
    // 停下后必须补一次完整重画，否则画面停在旧帧上。
    g_host.canvas->Refresh(false);
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = g_host.active->cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.active->scroll_y);
    }
    sync_nav();
}

// 测试钩子读数：动画是否在推进。
bool smooth_anim_active_for_test() { return g_curve.active; }

// 测试钩子读数：当前平滑滚动「目标」的全局位置（没有动画时就是当前位置）。
double smooth_target_g_for_test()
{
    if (!g_host.active) return 0.0;
    const double prefix = g_host.active->bookMetrics.prefix(g_host.active->cur_spine);
    const double here = prefix + static_cast<double>(g_host.active->scroll_y);
    if (!g_curve.active) return here;
    if (g_curve.global && !tick_rebase_old()) return g_curve.gTarget;
    return prefix + g_curve.p1;
}

// 测试钩子专用：把平滑滚动置成「active 但节拍不跑」（复现平台定时器被锁死），
// 断言滚轮会退化成普通滚动而不是失灵。
void smooth_scroll_stall_for_test()
{
    ScrollCurve c;
    c.active = true;
    c.spine = g_host.active ? g_host.active->cur_spine : -1;
    c.doc = g_host.active ? g_host.active->doc.get() : nullptr;
    c.zoom = g_host.active ? g_host.active->zoom : 1.0f;
    c.p0 = g_host.active ? g_host.active->scroll_y : 0.0;
    c.p1 = c.p0;
    c.t0 = smooth_now_ms() - 1000.0;
    c.Td = 1.0;
    g_curve = c;
    g_host.smoothScroll.active = true;
    scroll_timer_stop();
}

void smooth_scroll_wheel(int dy_px) {
    if (dy_px == 0) return;
    if (!smooth_scroll_allowed()) {
        scroll_anim_stop(true);
        scroll_by(dy_px);
        return;
    }
    const double now = smooth_now_ms();
    const float zoom = std::max(0.25f, g_host.active->zoom);
    const double cur = static_cast<double>(g_host.active->scroll_y);
    // 同一章/同一文档/同 zoom 视为同一串：保留目标并接续速度（C1 连续，无顿挫）。
    const bool sameCtx = g_curve.active && g_curve.doc == g_host.active->doc.get() &&
                         g_curve.spine == g_host.active->cur_spine &&
                         std::fabs(g_curve.zoom - g_host.active->zoom) < 1.0e-4f;
    const double base = sameCtx ? g_curve.p1 : cur;
    double v0 = sameCtx ? curve_vel(g_curve, now) : 0.0;
    double tgt = base + static_cast<double>(dy_px) / zoom;
    if ((tgt - cur) * v0 < 0.0) v0 = 0.0;      // 反向输入：刹住再走，不把反向速度带进新相位
    // 目标钳制：连续流按「全书全局坐标」钳制，允许目标越过本章进入后续章。旧实现按本章
    // doc_h-vh 钳制，章末时 tgt 被钉在 cur 上、又在下方的边界 early-return 里被丢掉，
    // 于是连续滚动永远推不动 continuous_scroll_stream 的章界晋升——表现为「章末/短章滚不动」。
    // 只有真到全书边界才允许丢掉这一次输入。曲线时长/步长等算法参数一律不动。
    // 反臂开关：SR_SMOOTH_WHEEL_OLDCLAMP=1 复原「章内局部钳制 + 边界 early-return」，
    // 用于同一二进制做「摘修法必须重现命中」的反证（否则要第二次编译）。
    static const bool oldClamp = std::getenv("SR_SMOOTH_WHEEL_OLDCLAMP") != nullptr;
    double distToLimit = 0.0;
    double gtgt = 0.0;
    bool useGlobal = false;
    if (!oldClamp && smooth_global_active()) {
        const auto& bm = g_host.active->bookMetrics;
        const double prefix = bm.prefix(g_host.active->cur_spine);
        const double gmax = std::max(0.0, bm.total() - static_cast<double>(viewport_h_doc()));
        const double gcur = prefix + cur;
        // 跨章后仍接续同一个全局目标（p1 是旧章的局部坐标，换章后不可再用）。
        double gbase;
        if (tick_rebase_old()) {
            gbase = prefix + base;             // 反臂：旧算法按同章局部 p1 接续
        } else {
            const bool sameAxis = g_curve.active && g_curve.global &&
                                  std::fabs(g_curve.zoom - zoom) < 1.0e-4f;
            gbase = sameAxis ? g_curve.gTarget : gcur;
        }
        gtgt = std::clamp(gbase + static_cast<double>(dy_px) / zoom, 0.0, gmax);
        tgt = gtgt - prefix;                   // 章内局部投影（可超出 doc_h，交给 tick 晋升）
        distToLimit = std::fabs(gtgt - gcur);
        useGlobal = true;
    } else {
        const double vmax = std::max(0.0, static_cast<double>(g_host.active->doc_h) - viewport_h_doc());
        tgt = std::clamp(tgt, 0.0, vmax);
        distToLimit = std::fabs(tgt - cur);
    }
    d5_scroll_trace("wheel_in", dy_px);
    scroll_input_log("in", "dy=%d cur=%.2f target=%.2f active=%d sameCtx=%d Td_remain=%.1f "
                           "v0=%.3f timer=%d posted=%d allowed=1 expected=%.2f",
                     dy_px, cur, g_curve.p1, g_curve.active ? 1 : 0, sameCtx ? 1 : 0,
                     g_curve.active ? (g_curve.t0 + g_curve.Td - now) : -1.0, v0,
                     g_scrollPreciseTimer != 0 ? 1 : 0,
                     g_scrollTickPosted.load(std::memory_order_relaxed) ? 1 : 0,
                     static_cast<double>(g_host.smoothScroll.expected));
    smooth_dbg_log("input", 0.0, dy_px, static_cast<float>(now));
    g_lastInputMs = now;
    g_firstPixPending = true;
    smooth_dbg_log("wheel_v2", static_cast<double>(dy_px), 0, static_cast<float>(tgt));
    if (distToLimit < 0.5) return;    // 真到全书边界：不拉起零长度曲线
    scroll_curve_begin(now, cur, v0, tgt, false, gtgt, useGlobal);
    scroll_timer_start();
}

void on_scroll_anim_tick() {
    auto& ss = g_host.smoothScroll;
    if (!g_curve.active) {
        scroll_timer_stop();
        return;
    }
    if (!g_host.active || !g_host.canvas || !g_host.active->doc || !smooth_scroll_allowed() ||
        std::fabs(g_curve.zoom - g_host.active->zoom) > 1.0e-4f) {
        scroll_anim_stop(true);
        return;
    }
    const auto tPaint0 = std::chrono::steady_clock::now();
    const double now = smooth_now_ms();
    auto msOf = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    const double zoom = std::max(0.25f, g_curve.zoom);
    const double cur = static_cast<double>(g_host.active->scroll_y);
    // 外部介入（拖动滚动条 / 跳转 / 重排）：曲线立即作废，不许把用户拉回去。
    if (std::fabs(cur - static_cast<double>(ss.expected)) > 0.75) {
        scroll_input_log("preempt", "cur=%.2f expected=%.2f target=%.2f", cur,
                         static_cast<double>(ss.expected), g_curve.p1);
        smooth_dbg_log("preempt", cur - ss.expected, 0, static_cast<float>(cur));
        scroll_anim_stop(true);
        return;
    }

    // 帧预算：L = ⌊(T − P − 0.1T) / c_row⌋（c_row / P 都是实测自适应值，不写死）。
    const double T = scroll_frame_T_ms();
    // 预算按桶：budgetBuckets = ⌊(T − P − 0.1T) / bucketMs⌋，至少 1 桶（32 行）。
    const double budgetBuckets =
        std::max(1.0, std::floor((T - g_scrollCost.present - 0.1 * T) /
                                 std::max(0.05, g_scrollCost.bucketMs)));
    const int capDev = static_cast<int>(std::clamp(budgetBuckets, 1.0, 8.0) * 32.0);

    const bool ended = (now - g_curve.t0) >= g_curve.Td;
    const double wantPos = ended ? g_curve.p1 : curve_pos(g_curve, now);
    const double dbgCur = static_cast<double>(g_host.active->scroll_y);
    const double dbgP1 = g_curve.p1;
    // 整数吸附走「同向 carry 累加」，不用每帧 llround 差值：后者在 (wantPos−cur)×zoom
    // 落在 ±0.5 附近时正负翻转，产生 ±1 设备像素的来回（观感=排版轻微抖动）。
    // 约束：|carry| < 1 设备行；输入/曲线反向时清零（否则变成延迟跟手）。
    const double wantDevRaw = (wantPos - cur) * zoom + g_stepCarry;
    int stepDev = static_cast<int>(std::llround(wantDevRaw));
    g_stepCarry = std::clamp(wantDevRaw - static_cast<double>(stepDev), -0.999, 0.999);
    if (std::abs(stepDev) > capDev) {
        stepDev = (stepDev > 0 ? capDev : -capDev);
        g_stepCarry = 0.0;               // 被预算截断时不留残差（下一步重新算）
    }
    // 落点帧不许越过 p1：曲线已到点（ended）时 llround 会在落点附近跨过 0.5，
    // 把位置画到落点之外最多半个设备行，下一帧再退回 1 设备像素——观感就是收尾抖一下。
    // 判据（SR_ARRIVE_DBG 实测）：wantRaw=+1.541 → step=+2 越过 p1 0.46 设备行，
    // 下一帧 wantRaw=−1.109 → step=−1 退回。单向钳制到不越过 p1 即可消除。
    if (ended) {
        const double exactDev = (wantPos - cur) * zoom;   // 不含 carry 的真实剩余
        int clamped = stepDev;
        if (exactDev >= 0.0 && stepDev > exactDev)
            clamped = static_cast<int>(std::floor(exactDev));
        if (exactDev <= 0.0 && stepDev < exactDev)
            clamped = static_cast<int>(std::ceil(exactDev));
        if (clamped != stepDev) {
            stepDev = clamped;
            g_stepCarry = 0.0;           // 钳制后残差无意义，落点帧不留 carry
        }
    }

    int moved = 0;
    if (stepDev != 0) {
        const int oldSpine = g_host.active->cur_spine;
        const void* oldDoc = g_host.active->doc.get();
        const double oldDocH = static_cast<double>(g_host.active->doc_h);
        const double remainBefore = g_curve.p1 - cur;
        const double vNow = ended ? 0.0 : curve_vel(g_curve, now);
        scroll_by_impl(stepDev, true);
        moved = stepDev;
        const double nowY = static_cast<double>(g_host.active->scroll_y);
        if (g_host.active->cur_spine != oldSpine || g_host.active->doc.get() != oldDoc) {
            // 换章：把曲线重定基到新章的局部坐标。连续流的全局目标 gTarget 是唯一真值，
            // 投影 local = gTarget − prefix(新章)（可越章，交由链式推进继续）；不再用
            // walkedDoc 递推（旧式与真值恒差 H1−vh）或把目标钳到旧章的 doc_h−vh。
            // 章界既不重置目标也不硬跳（观感是连着滑过去）。
            const bool wasGlobal = g_curve.global;
            const double gTarget = g_curve.gTarget;
            double tgt;
            if (wasGlobal && !tick_rebase_old()) {
                tgt = gTarget - g_host.active->bookMetrics.prefix(g_host.active->cur_spine);
            } else {
                const double walkedDoc = (nowY - cur) + (oldDocH - static_cast<double>(g_host.active->doc_h));
                double remain = remainBefore - walkedDoc;
                if (std::fabs(remain) < 0.5) remain = 0.0;
                const double vmaxNow = std::max(0.0, static_cast<double>(g_host.active->doc_h) -
                                                       viewport_h_doc());
                tgt = std::clamp(nowY + remain, 0.0, vmaxNow);
            }
            scroll_curve_begin(now, nowY, vNow, tgt, false, gTarget, wasGlobal);
        }
    }

    // 收尾：曲线到点且剩余不足半行 → 精确吸附目标并停表。
    const double remainDev = (g_curve.p1 - static_cast<double>(g_host.active->scroll_y)) * zoom;
    const bool arriving = (now - g_curve.t0) >= g_curve.Td && std::fabs(remainDev) < 0.5;
    if (arriving) {
        const int rest = static_cast<int>(std::llround(remainDev));
        if (rest != 0) scroll_by_impl(rest, true);
        arrive_dbg_log(now - g_curve.t0, dbgP1, dbgCur, wantDevRaw, stepDev, g_stepCarry,
                       capDev, ended, static_cast<double>(g_host.active->scroll_y), rest, true);
        smooth_dbg_log("tick", now - ss.lastMs, moved, g_host.active->scroll_y);
        if (g_host.canvas && g_host.canvas->IsShownOnScreen()) g_host.canvas->Update();
        scroll_anim_stop(true);
        return;
    }

    const auto t1 = std::chrono::steady_clock::now();
    if (g_host.canvas && g_host.canvas->IsShownOnScreen()) g_host.canvas->Update();
    const auto t2 = std::chrono::steady_clock::now();
    if (g_firstPixPending) {
        g_firstPixPending = false;
        const double tFirst = plat::last_present_done_ms > 0.0 ? plat::last_present_done_ms
                                                              : smooth_now_ms();
        // dt 只在这里算一次并落盘：读端拿到的是「输入→首帧落屏完成」的真差值，
        // 不用两端各自换算时钟（跨进程时钟不可比）。
        smooth_dbg_log("firstpix", tFirst - g_lastInputMs, 0, static_cast<float>(tFirst));
    }
    const int rows = std::abs(moved);
    if (rows > 0) {
        // 成本模型必须是「固定 + 线性」两段：total = P + c_row·rows。
        // 直接 total/rows 会把固定落屏成本摊进单位行成本，c_row 被抬高一个数量级，
        // 于是 L 塌到 1 行、单格要几百毫秒才走完（实测 120 Hz 下单格 1007 ms）。
        const double updMs = msOf(t2 - t1);
        const double paintMs = std::max(0.0, msOf(t2 - tPaint0) - updMs);
        g_scrollCost.add(paintMs, rows, updMs);
    }
    scroll_input_log("tick", "rows=%d cur=%.2f target=%.2f cap=%d budgetBuckets=%.2f bucketMs=%.2f "
                             "present=%.2f dt=%.1f",
                     rows, static_cast<double>(g_host.active->scroll_y), g_curve.p1, capDev,
                     budgetBuckets, g_scrollCost.bucketMs, g_scrollCost.present, now - ss.lastMs);
    smooth_dbg_log("tick", now - ss.lastMs, moved, g_host.active->scroll_y);
    smooth_dbg_log("dur", msOf(t2 - tPaint0), rows, 0.0f);
    arrive_dbg_log(now - g_curve.t0, dbgP1, dbgCur, wantDevRaw, stepDev, g_stepCarry,
                   capDev, ended, static_cast<double>(g_host.active->scroll_y), 0, false);
    scroll_trace_record(0, static_cast<float>(g_host.active->scroll_y), static_cast<int>(rows), 0);
    scroll_frame_log(msOf(t2 - tPaint0), rows, static_cast<double>(g_host.active->scroll_y),
                     static_cast<int>(g_prelaidRequested.size()), worker_layout_count(),
                     ui_layout_count(), g_host.active->cur_spine);
    ss.expected = g_host.active->scroll_y;
    ss.lastMs = now;
    ss.target = static_cast<float>(g_curve.p1);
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

void scroll_trace_record(int type, float scroll, int a1, int a2)
{
    static const bool on = std::getenv("SR_TRACE_RING") != nullptr;
    if (!on) return;
    static const auto t0 = std::chrono::steady_clock::now();
    TraceEntry& e = g_trace[g_traceHead];
    e.seq = ++g_traceSeq;
    e.ms = std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - t0).count();
    e.scroll = scroll;
    e.type = type;
    e.a1 = a1;
    e.a2 = a2;
    g_traceHead = (g_traceHead + 1) % kTraceCap;
    if (g_traceCount < kTraceCap) ++g_traceCount;
}

// 落盘：环路会打乱顺序，按 seq（=时间）复原后再写；未写满时的空槽 seq 为 0，自然排最前并被截掉。
void scroll_trace_dump(const std::string& dir)
{
    static const bool on = std::getenv("SR_TRACE_RING") != nullptr;
    if (!on) return;
    TraceEntry* buf = new TraceEntry[static_cast<size_t>(g_traceCount) + 1];
    int n = 0;
    for (int i = 0; i < kTraceCap; ++i) {
        if (g_trace[i].seq != 0 && n < g_traceCount) buf[n++] = g_trace[i];
    }
    std::sort(buf, buf + n, [](const TraceEntry& a, const TraceEntry& b) {
        return a.seq < b.seq;
    });
    FILE* fp = plat::fopen_utf8(dir + "scroll_trace.txt", "wb");
    if (fp) {
        for (int i = 0; i < n; ++i) {
            std::fprintf(fp, "t=%.3f scroll=%.2f type=%d a1=%d a2=%d",
                         buf[i].ms, static_cast<double>(buf[i].scroll),
                         buf[i].type, buf[i].a1, buf[i].a2);
            std::fputc(10, fp);
        }
        std::fclose(fp);
    }
    FILE* rf = plat::fopen_utf8(dir + "scroll_trace_result.txt", "wb");
    if (rf) {
        std::fprintf(rf, "entries=%d span_ms=%.1f t_min=%.3f t_max=%.3f",
                     n, n > 0 ? buf[n - 1].ms - buf[0].ms : 0.0,
                     n > 0 ? buf[0].ms : 0.0, n > 0 ? buf[n - 1].ms : 0.0);
        std::fputc(10, rf);
        std::fclose(rf);
    }
    delete[] buf;
}

void arrive_dbg_log(double nowMs, double p1, double cur, double wantRaw, int step,
                    double carry, int cap, bool ended, double yAfter, int rest, bool arriving)
{
    static const bool on = std::getenv("SR_ARRIVE_DBG") != nullptr;
    if (!on) return;
    static FILE* fp = plat::fopen_utf8(settings_dir() + "arrive_dbg.txt", "wb");
    if (!fp) return;
    std::fprintf(fp, "t=%.1f p1=%.3f cur=%.3f wantRaw=%.3f step=%d carry=%.3f cap=%d "
                     "ended=%d yAfter=%.3f rest=%d arriving=%d",
                 nowMs, p1, cur, wantRaw, step, carry, cap,
                 ended ? 1 : 0, yAfter, rest, arriving ? 1 : 0);
    std::fputc(10, fp);
    std::fflush(fp);
}

} // namespace ui_portable
