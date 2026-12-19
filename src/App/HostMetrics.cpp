// HostMetrics.cpp — B1：全书高度索引（BookMetrics）子系统。
// 从 HostContract.cpp 提取，独立编译单元。改高度表逻辑只重编本文件。
#include "HostInternal.h"
#include "BookCache.h"   // metrics_cache_load/save/migrate

namespace ui_portable {

// ---- 阶段 2：全书高度索引（BookMetrics） -----------------------------------
// 仅流式连续阅读启用；页族书（每 spine 一页）继续用页带，不改既有滚动条口径。
bool book_metrics_active() {
    return g_host.active->bookMetricsReady && g_host.active->book &&
           g_host.active->bookMetricsBook == g_host.active->book.get() &&
           continuous_active() && reading::cont::mode_continuous(resolve_scroll_mode());
}

static bool book_metrics_key_current(int layoutW) {
    return g_host.active->bookMetricsFontSize == g_cfg.font_size &&
           g_host.active->bookMetricsLineHeight == g_cfg.line_height &&
           g_host.active->bookMetricsLayoutW == layoutW &&
           g_host.active->bookMetricsFontFamily == g_cfg.font_name &&
           g_host.active->bookMetricsBodyFont == g_cfg.body_font_override &&
           g_host.active->bookMetricsBodyFamily == g_cfg.body_font_family_override &&
           g_host.active->bookMetricsCont == continuous_active();
}

static void book_metrics_store_key(int layoutW) {
    g_host.active->bookMetricsFontSize = g_cfg.font_size;
    g_host.active->bookMetricsLineHeight = g_cfg.line_height;
    g_host.active->bookMetricsLayoutW = layoutW;
    g_host.active->bookMetricsFontFamily = g_cfg.font_name;
    g_host.active->bookMetricsBodyFont = g_cfg.body_font_override;
    g_host.active->bookMetricsBodyFamily = g_cfg.body_font_family_override;
    g_host.active->bookMetricsCont = continuous_active();
}

// ---- 高度表持久化：SQLite metrics_cache 表（book_cache.db）----
// 只缓存实测章（state=Measured）与字符数；开书命中则直接回填实测并重估未测章。
static uint64_t metrics_book_hash(Book* b) {
    if (!b) return 0;
    std::string s = b->get_book_path();
    uint64_t sz = 0, mt = 0;
    if (file_stamp(b->get_book_path(), sz, mt))
        s += "|" + std::to_string(sz) + "|" + std::to_string(mt);
    return fnv1a64(s);
}

uint64_t metrics_typography_hash(int layoutW) {
    std::string s = std::to_string(g_cfg.font_size) + "|" +
                    std::to_string(static_cast<int>(g_cfg.line_height * 100.0f + 0.5f)) + "|" +
                    std::to_string(layoutW) + "|" + g_cfg.font_name + "|" +
                    (g_cfg.body_font_override ? "1" : "0") +
                    (g_cfg.body_font_family_override ? "1" : "0") + "|" +
                    std::to_string(g_cfg.paragraph_spacing_px) + "|" +
                    std::to_string(static_cast<int>(g_cfg.first_line_indent_em * 100.0f + 0.5f)) + "|" +
                    (g_cfg.text_align_justify ? "1" : "0") + "|" +
                    std::to_string(g_cfg.document_width) + "|" +
                    std::to_string(g_cfg.width_mode) + "|" +
                    (continuous_active() ? "1" : "0");
    return fnv1a64(s);
}

static void metrics_try_load(int layoutW) {
    const ScrollMode m = resolve_scroll_mode();
    if (m != ScrollMode::ChapterStream) return;
    if (!g_host.active->book || !g_host.active->bookMetricsReady) return;
    const uint64_t bh = metrics_book_hash(g_host.active->book.get());
    const uint64_t th = metrics_typography_hash(layoutW);
    char key[40];
    std::snprintf(key, sizeof(key), "%016llx-%016llx",
                  static_cast<unsigned long long>(bh),
                  static_cast<unsigned long long>(th));
    const std::string skey(key);
    if (g_host.active->bookMetricsLoadedFile == skey) return;
    g_host.active->bookMetricsLoadedFile = skey;

    // 首次访问时一次性迁移旧 .bin 文件到 SQLite。
    static bool migrated = false;
    if (!migrated) { migrated = true; ui_portable::metrics_cache_migrate_files(); }

    const int n = g_host.active->bookMetrics.count();
    std::vector<uint32_t> chars;
    std::vector<float> heights;
    std::vector<uint8_t> states;
    if (!ui_portable::metrics_cache_load(bh, th, n, chars, heights, states)) return;

    g_host.active->bookMetrics = scrollmetrics::BookMetrics(
        static_cast<float>(std::max(8, g_cfg.font_size)),
        std::max(0.5f, g_cfg.line_height));
    g_host.active->bookMetrics.set_chapters(n, chars);
    for (int i = 0; i < n; ++i) {
        if (states[static_cast<size_t>(i)] ==
            static_cast<uint8_t>(scrollmetrics::MeasureState::Measured))
            g_host.active->bookMetrics.set_measured(i, heights[static_cast<size_t>(i)]);
    }
    g_host.active->bookMetrics.reestimate_all();
}

void metrics_save_now() {
    if (!g_host.active->book || g_host.active->book->is_paged() ||
        g_host.active->book->is_fxl()) return;
    if (!g_host.active->bookMetricsReady || !g_host.active->book ||
        g_host.active->bookMetricsBook != g_host.active->book.get() ||
        g_host.active->bookMetrics.count() <= 0) return;
    const int n = g_host.active->bookMetrics.count();
    if (g_host.active->bookMetricChars.size() != static_cast<size_t>(n)) return;
    const int layoutW = g_host.active->container ? g_host.active->container->layout_width() : 0;
    const uint64_t bh = metrics_book_hash(g_host.active->book.get());
    const uint64_t th = metrics_typography_hash(layoutW);
    std::vector<float> heights(static_cast<size_t>(n));
    std::vector<uint8_t> states(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        heights[static_cast<size_t>(i)] = g_host.active->bookMetrics.height(i);
        states[static_cast<size_t>(i)] =
            static_cast<uint8_t>(g_host.active->bookMetrics.chapter(i).state);
    }
    ui_portable::metrics_cache_save(bh, th, g_host.active->bookMetricChars,
                                    heights, states);
}

static void metrics_save_throttled() {
    static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(2)) return;
    last = now;
    metrics_save_now();
}

static bool book_metrics_rebuild_table() {
    const bool spread = spread_units_active();
    const int n = spread ? spread_unit_count()
                         : static_cast<int>(g_host.active->bookMetricChars.size());
    g_host.active->bookMetrics = scrollmetrics::BookMetrics(
        static_cast<float>(std::max(8, g_cfg.font_size)),
        std::max(0.5f, g_cfg.line_height));
    g_host.active->bookMetrics.set_chapters(n, g_host.active->bookMetricChars);
    if (resolve_scroll_mode() != ScrollMode::ChapterStream) {
        // 页族/跨页/FXL：单元高度只能靠兜底。兜底必须来自真实的画布高或已测页高，
        // 取不到就不建表（返回 false，让上层继续走「总高未知」的等待路径）。
        // 绝不写 1 px：1 px/单元会让 40 px 的滚动精确前进 40 页（D5）。
        // 跨页行高按视口 DIP 计（行几何不做 zoom 变换），兜底取画布高。
        const float canvasH = g_host.canvas
            ? static_cast<float>(g_host.canvas->GetClientSize().y) : 0.0f;
        float seed = spread ? canvasH
                            : (g_host.active->doc_h > 0.0f ? g_host.active->doc_h
                                                           : viewport_h_doc());
        // D5 诊断：强制把兜底高度设成指定值（默认关闭），用来复现「兜底退化 → 高度表
        // 每单元 1~2 px → 滚 40 px 前进 40 页」。只影响 SpanTab/页族的估算，实测命中后
        // 由 measurement 覆盖。
        if (const char* ov = std::getenv("SR_D5_FALLBACK")) {
            const double v = std::atof(ov);
            if (v > 0.0) seed = static_cast<float>(v);
        }
        if (!g_host.active->bookMetrics.set_fallback_height(static_cast<double>(seed))) {
            g_host.active->bookMetricsReady = false;   // 兜底不可信 ⇒ 表视为未建
            return false;
        }
    }
    return true;
}

// 开书后台统计完字符数后登记；ensure_book_metrics 在首次渲染时按当前排版参数建表。
void book_metrics_reset_for_book(const Book* book,
                                        const std::vector<uint32_t>& chars) {
    g_host.active->bookMetricsBook = book;
    g_host.active->bookMetricChars = chars;
    g_host.active->bookMetricsReady = false;
    g_host.active->bookMetricsFontSize = -1;
    g_host.active->bookMetricsLineHeight = -1.0f;
    g_host.active->bookMetricsLayoutW = -1;
    g_host.active->bookMetricsFontFamily.clear();
    g_host.active->bookMetricsBodyFont = false;
    g_host.active->bookMetricsBodyFamily = false;
    g_host.active->bookMetricsCont = false;
    g_host.active->bookMetricsLoadedFile.clear();
}

// 排版参数/版宽/连续态变化 → 整表回估算并换 px/字 初值；换书/字符数不符 → 重建。
void ensure_book_metrics() {
    if (!g_host.active->book) {
        g_host.active->bookMetricsReady = false;
        return;
    }
    if (!book_metrics_active() && g_host.active->bookMetricsBook != g_host.active->book.get()) {
        g_host.active->bookMetricsReady = false;
        return;
    }
    if (!reading::cont::mode_continuous(resolve_scroll_mode())) return;
    const bool spread = spread_units_active();
    const int n = spread ? spread_unit_count()
                         : static_cast<int>(g_host.active->book->get_spine().size());
    // 跨页行高取决于视口宽（槽宽适配），故键用画布宽而非版心宽。
    const int layoutW = spread
        ? (g_host.canvas ? g_host.canvas->GetClientSize().x : 0)
        : (g_host.active->container ? g_host.active->container->layout_width() : 0);
    const bool sameBook = g_host.active->bookMetricsBook == g_host.active->book.get();
    const bool charsMismatch = !spread &&
        static_cast<int>(g_host.active->bookMetricChars.size()) != n;
    if (!sameBook || charsMismatch) {
        // 字符表缺失（异常路径）：用 0 建表，实测仍可逐章修正。
        if (!spread && (!sameBook ||
            g_host.active->bookMetricChars.size() != static_cast<size_t>(n)))
            g_host.active->bookMetricChars.assign(static_cast<size_t>(n), 0u);
        const bool built = book_metrics_rebuild_table();
        g_host.active->bookMetricsBook = g_host.active->book.get();
        g_host.active->bookMetricsReady = built;
        book_metrics_store_key(layoutW);
        metrics_try_load(layoutW);
        return;
    }
    if (!g_host.active->bookMetricsReady || g_host.active->bookMetrics.count() != n ||
        !book_metrics_key_current(layoutW)) {
        g_host.active->bookMetricsReady = book_metrics_rebuild_table();
        book_metrics_store_key(layoutW);
        metrics_try_load(layoutW);
    }
    // 高度表若仍停在退化估算（建表早于画布就绪 → 每单元只有 1~2 px），按画布高重估。
    // 判据对所有**非文本**连续模式生效（PagedStack / FxlStack / SpreadStack）：曾经只
    // 覆盖 spread，PagedStack 一旦建出 1 px/单元的表就永不修复，表现为「滚 40 px 前进
    // 40 页」（D5）。已实测行不受影响。
    if (n > 0 && resolve_scroll_mode() != ScrollMode::ChapterStream) {
        const float canvasH = g_host.canvas
            ? static_cast<float>(g_host.canvas->GetClientSize().y) : 0.0f;
        const double saneUnit = std::max(64.0, static_cast<double>(canvasH) * 0.25);
        if (canvasH > 0.0f &&
            g_host.active->bookMetrics.total() < static_cast<double>(n) * saneUnit) {
            g_host.active->bookMetrics.set_fallback_height(canvasH);
            g_host.active->bookMetrics.reestimate_all();
        }
    }
}

// 实测回投 + 锚定：锚点内容保持不动（scroll_y 为章内偏移，天然稳定），
// 未测章按新 px/字 重估，只改 total/滚动条长度。
void metrics_record_measurement(int spine, float h) {
    ensure_book_metrics();
    if (!book_metrics_active() || !std::isfinite(h) || h <= 0.0f) return;
    if (spine < 0 || spine >= g_host.active->bookMetrics.count()) return;
    scrollmetrics::Anchor a;
    const int anchorUnit = stream_anchor_unit();
    a.spine = std::clamp(anchorUnit, 0, std::max(0, g_host.active->bookMetrics.count() - 1));
    a.local = g_host.active->scroll_y;
    a.global = g_host.active->bookMetrics.prefix(a.spine) + a.local;
    g_host.active->bookMetrics.apply_measurement(spine, h, a);
    g_host.active->bookMetrics.reestimate_all();
    if (spine == anchorUnit)
        g_host.active->scroll_y = static_cast<float>(std::max(0.0, a.local));
    metrics_save_throttled();
}

void metrics_measure_current() {
    if (!g_host.active->book || g_host.active->homeActive || g_host.active->doc_h <= 0.0f) return;
    // 跨页连续：表单元 = 行，cur_spine 是行首页号，doc_h 也不一定是该行高；
    // 行高只由 paint_spread_stream 按解码宽高实测回投，此处记会写错行。
    if (spread_units_active()) return;
    ensure_book_metrics();
    if (!book_metrics_active()) return;
    metrics_record_measurement(g_host.active->cur_spine, g_host.active->doc_h);
}

} // namespace ui_portable
