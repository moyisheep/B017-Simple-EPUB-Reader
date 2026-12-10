#include "HostInternal.h"

#include "../Render/SkiaMetrics.h"      // G10①：skia_detail::lookup_font / cjk_fallback_for
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkRect.h"

namespace ui_portable {

// ============================================================
// E1 阅读体验功能批：F8 自动滚屏 / F6 双页 / F18 竖排 / F5 FXL
// 中性几何/状态在 render/reading_layout.*；本块只做 wx 宿主接线。
// ============================================================
namespace {
// 码点 → UTF-8（F18 逐字形 draw_text 用）。
std::string e1_utf8_encode(uint32_t cp) {
    std::string s;
    if (cp < 0x80) s.push_back(static_cast<char>(cp));
    else if (cp < 0x800) {
        s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return s;
}
}  // namespace

void reading_prefs_reload() {
    // B-1：按书身份键读新节；缺节时回落旧版原始路径节（升级兼容），再回落全局。
    g_host.active->viewPrefs = reading::ReadingViewPrefs::load(
        current_book_prefs_key(), current_book_prefs_legacy_key());
    g_host.active->viewPrefsLoaded = true;
    // 权威加载后立即镜像进 g_cfg：save_global 全量重建 [reading_view] 节时
    // 不因镜像滞后把磁盘 layout_mode 覆盖回默认单页（漂移修复）。
    g_cfg.reading_layout_mode = g_host.active->viewPrefs.layout_mode;
    g_cfg.reading_two_page = g_host.active->viewPrefs.two_page;
    g_cfg.reading_vertical = g_host.active->viewPrefs.vertical;
    g_cfg.reading_fxl_dual = g_host.active->viewPrefs.fxl_dual;
    // 分页设计 B：新布尔轴 continuous 为权威，镜像回 [view] page_mode（0=连续/1=分页），
    // 使既有 pg_* / scroll / page_delta 链路自动跟随四模式 × continuous 组合。
    g_cfg.reading_continuous = g_host.active->viewPrefs.continuous;
    g_cfg.page_mode = g_host.active->viewPrefs.continuous ? 0 : 1;
}

void reading_features_sync() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    autoscroll_sync();
}

void reading_set_layout_mode(int mode) {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    mode = std::clamp(mode, 0, 3);   // 0=Single 1=Facing 2=Book 3=Comic（A1 四模式）
    if (g_host.active->viewPrefs.layout_mode == mode) return;
    g_host.active->viewPrefs.layout_mode = mode;
    g_host.active->viewPrefs.sync_derived();
    g_host.active->viewPrefs.dirty = true;   // P1a：标记脏，按书分节落盘
    // A3：per-tab 内存快照，落盘延迟（防全局 [reading_view] 串标签）
    g_cfg.reading_two_page = g_host.active->viewPrefs.two_page;   // 镜像进 g_cfg：save_global 不回退本节
    g_cfg.reading_layout_mode = g_host.active->viewPrefs.layout_mode;
    g_host.active->spreadIndex = 0;   // 模式切换重置 spread 定位（§2.4 收尾，与旧 toggle 同口径）
    g_host.active->scroll_y = 0.0f;
    g_host.active->verticalScrollX = 0.0f;
    render_current_chapter();
}

// 分页设计 B：连续/分页正交轴切换（与四模式单选组互不干涉）。
void reading_set_continuous(bool on) {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    if (g_host.active->viewPrefs.continuous == on) return;
    g_host.active->viewPrefs.continuous = on;
    g_host.active->viewPrefs.dirty = true;   // P1a：标记脏，按书分节落盘
    // A3：per-tab 模式下 save() 写全局 [reading_view] 会串标签——只保留内存
    // 快照（TabState.viewPrefs），落盘延迟到关标签/退出（snapshot_save_active）。
    g_cfg.reading_continuous = on;
    g_cfg.page_mode = on ? 0 : 1;   // 既有 pg_*/scroll 链路镜像
    g_host.active->scroll_y = 0.0f;
    g_host.active->offset_y_doc = 0.0f;
    g_host.active->spreadIndex = 0;
    g_host.active->verticalScrollX = 0.0f;
    g_host.active->contNextSpine = -1;      // 连续页带相邻页缓存按模式切换失效
    g_host.active->contNextHeight = 0.0f;
    // 阶段 12：连续/分页两轴的预处理样式（continuous_css）不同，未采纳文档作废。
    prelayout_clear_unadopted();
    render_current_chapter();
}

void reading_toggle_two_page() {
    // 旧双页总开关（sr_test_two_page 取证钩子仍走此链路）：关→书籍视图
    //（与现状图像/FXL 通道 cover_offset=true 行为一致），开→单页。
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    reading_set_layout_mode(g_host.active->viewPrefs.two_page_active() ? 0 : 2);
}

void reading_toggle_vertical() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    g_host.active->viewPrefs.vertical = !g_host.active->viewPrefs.vertical;
    g_host.active->viewPrefs.dirty = true;   // P1a：标记脏，按书分节落盘
    // A3：per-tab 内存快照，落盘延迟
    g_cfg.reading_vertical = g_host.active->viewPrefs.vertical;   // 镜像进 g_cfg：save_global 不回退本节
    g_host.active->scroll_y = 0.0f;
    g_host.active->verticalScrollX = 0.0f;
    if (g_host.active->verticalFont && g_host.active->metrics) {
        g_host.active->metrics->delete_font(g_host.active->verticalFont);
        g_host.active->verticalFont = 0;
        g_host.active->verticalFontSize = -1;
        g_host.active->verticalFontFamily.clear();
    }
    render_current_chapter();
}

void reading_toggle_fxl_dual() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    g_host.active->viewPrefs.fxl_dual = !g_host.active->viewPrefs.fxl_dual;
    g_host.active->viewPrefs.dirty = true;   // P1a：标记脏，按书分节落盘
    // A3：per-tab 内存快照，落盘延迟
    g_cfg.reading_fxl_dual = g_host.active->viewPrefs.fxl_dual;   // 镜像进 g_cfg：save_global 不回退本节
    render_current_chapter();
}

// ---------------- F8 自动滚屏 ----------------
void autoscroll_sync() {
    if (!g_host.autoScrollTimer) return;
    const bool want = g_cfg.autoscroll_px > 0 && g_host.active->book && !g_host.active->homeActive;
    g_host.active->autoScroll.set_speed_px_per_sec(static_cast<float>(g_cfg.autoscroll_px));
    g_host.active->autoScroll.set_enabled(want);
    if (want && !g_host.autoScrollTimer->IsRunning()) g_host.autoScrollTimer->Start(16);
    if (!want && g_host.autoScrollTimer->IsRunning()) g_host.autoScrollTimer->Stop();
}

void autoscroll_note_interaction() {
    if (g_host.active->autoScroll.enabled())
        g_host.active->autoScroll.note_interaction(
            static_cast<int64_t>(wxGetLocalTimeMillis().GetValue()));
}

void advance_spine_forward() {
    if (!g_host.active->book) return;
    const int n = static_cast<int>(g_host.active->book->get_spine().size());
    if (g_host.active->cur_spine + 1 < n) {
        g_host.active->cur_spine++;
        g_host.active->scroll_y = 0.0f;
        g_host.active->verticalScrollX = 0.0f;
        render_current_chapter();
    } else {
        // 末章到底：停止定时器（不回写 g_cfg，用户再次开启仍可）。
        g_host.active->autoScroll.set_enabled(false);
        if (g_host.autoScrollTimer) g_host.autoScrollTimer->Stop();
    }
}

void autoscroll_on_timer() {
    // 每帧同步开关与速度：菜单 Faster/Slower/Toggle 改 g_cfg 后即时生效，无需等重绘。
    autoscroll_sync();
    if (!g_host.canvas || !g_host.active->book || g_host.active->homeActive) {
        return;
    }
    static int64_t s_lastMs = 0;
    static int64_t s_lastPageMs = 0;
    const int64_t now = static_cast<int64_t>(wxGetLocalTimeMillis().GetValue());
    const double dt = s_lastMs > 0 ? (now - s_lastMs) / 1000.0 : 0.016;
    s_lastMs = now;
    const int vhPx = std::max(1, g_host.canvas->GetClientSize().GetHeight());
    // 漫画/图像序列书按物理 px；分页文本书与连续模式同口径 vh_doc=h/zoom。
    const bool vhPhysical = reading_comic_spread_active();
    const double vh = vhPhysical ? static_cast<double>(vhPx)
                                 : static_cast<double>(viewport_h_doc());

    // 分页/图像序列书（CBZ/CBR/PDF，含 F6 双页 spread）：像素滚动无意义，
    // 按速度折算翻页间隔，到点安全翻下一页/spread；暂停/交互暂停仍由控制器判定。
    if (reading_comic_spread_active() || pg_is_paged()) {
        const auto probe = g_host.active->autoScroll.tick(dt, now, static_cast<float>(vh),
                                                  static_cast<float>(vh), 0.0f);
        if (probe.paused) return;
        const float speed = std::max(1.0f, g_host.active->autoScroll.speed_px_per_sec());
        const int64_t interval =
            std::max<int64_t>(300, static_cast<int64_t>(1000.0f * static_cast<float>(vh) / speed));
        if (s_lastPageMs == 0) s_lastPageMs = now;
        if (now - s_lastPageMs >= interval) {
            s_lastPageMs = now;
            if (reading_comic_spread_active()) spread_nav(+1);
            else page_delta(+1);
        }
        return;
    }
    s_lastPageMs = 0;

    // 流式书（EPUB/TXT/…）：恒速像素滚动，到底安全衔接下一章。
    const float contentH = g_host.active->doc_h;
    const auto r = g_host.active->autoScroll.tick(dt, now, static_cast<float>(vh),
                                          contentH, g_host.active->scroll_y);
    if (r.paused) return;
    if (r.dy > 0.0f) scroll_by(static_cast<int>(r.dy));
    if (r.hit_bottom) {
        if (continuous_active()) {
            // 无缝连续：用 1px 正向步进触发章带衔接（章末 carried 进下一章），
            // 不走 advance_spine_forward 的 scroll 归零跳变；书末自然停稳。
            scroll_by(1);
        } else if (g_host.active->scroll_y >= continuous_max_y() - 0.5f) {
            advance_spine_forward();
        }
    }
}

// ---------------- F6 双页模式 ----------------
bool reading_comic_spread_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    // 漫画（CBZ/CBR）与 PDF 均以 is_paged()=true 标识图像序列页；EPUB 流式不进此分支。
    // A1：双页总开关由页布局模式派生（Facing/Book/Comic 任一非单页模式激活）。
    return g_host.active->viewPrefs.two_page_active() && g_host.active->book && !g_host.active->homeActive &&
           g_host.active->book->is_paged();
}

void spread_nav(int delta) {
    if (!g_host.active->book || !g_host.canvas) return;
    const int n = static_cast<int>(g_host.active->book->get_spine().size());
    if (n <= 0) return;
    // A3：封面偏移由页布局模式派生（Book/Comic=true，Facing=false），不再硬编码。
    const bool coverOff = g_host.active->viewPrefs.cover_offset_active();
    const int cnt = reading::spread_count(n, coverOff);
    g_host.active->spreadIndex = std::clamp(g_host.active->spreadIndex + delta, 0, cnt - 1);
    const int first = reading::first_page_of_spread(g_host.active->spreadIndex, coverOff);
    if (first >= 0) g_host.active->cur_spine = std::clamp(first, 0, n - 1);
    g_host.active->scroll_y = 0.0f;
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = g_host.active->cur_spine;
        g_recorder->m_book_record.lastOffset = 0;
    }
    g_host.canvas->Refresh(false);
    sync_nav();
}

// ============================================================
// P1b 连续流式（ChapterStream）视口窗口
//
// 旧三章带模型的坐标是「带内相对坐标 + 坐标搬运」，短章簇下后向晋升守卫
// （s + vh <= cur_h）永远不成立 → 向上滚动永久卡死。P1b 改为：
//   - 坐标真身 = 锚点 (spine, local)：视口顶所在章 + 章内偏移；
//   - 全局坐标 g = BookMetrics::prefix(spine) + local（派生量，滚动条口径）；
//   - 视口可跨任意多章（短章簇不再是特例），绘制按 visible_range 交集驱动。
// 本块只服务 ChapterStream；页族书（PagedStack）与 FXL（FxlStack）保持原状。
// ============================================================

bool stream_scroll_active() {
    return reading::cont::mode_continuous(resolve_scroll_mode());
}

// 锚点派生的全局坐标（视口顶）。无高度索引时退化为章内偏移。
double stream_global_y() {
    TabState* a = g_host.active;
    if (!a) return 0.0;
    if (!book_metrics_active()) return static_cast<double>(a->scroll_y);
    return a->bookMetrics.prefix(stream_anchor_unit()) + static_cast<double>(a->scroll_y);
}

// 只查窗口池（不触发 worker 提交）：绘制路径用，避免在绘制帧提交任务。
static litehtml::document* stream_pool_doc(int spine, float& out_height) {
    out_height = 0.0f;
    TabState* a = g_host.active;
    if (!a) return nullptr;
    if (spine == a->cur_spine) { out_height = a->doc_h; return a->doc.get(); }
    auto it = a->contStream.find(spine);
    if (it == a->contStream.end() || !it->second.doc) return nullptr;
    out_height = it->second.height;
    return it->second.doc.get();
}

// 窗口池是否持有该文档（预排版保活判据：litehtml 文档的容器随 alive 条目保活）。
bool stream_pool_holds(const void* doc) {
    if (!doc) return false;
    TabState* a = g_host.active;
    if (!a) return false;
    for (const auto& kv : a->contStream)
        if (kv.second.doc.get() == doc) return true;
    return false;
}

static void stream_pool_put(int spine, litehtml::document::ptr doc,
                            std::shared_ptr<PortableContainer> container, float height);

// 页族/FXL 单元按需同步排版（口径与旧页带一致：页族原始 HTML，文本走预处理）。
static litehtml::document::ptr sync_layout_unit(int spine, float& out_height) {
    out_height = 0.0f;
    TabState* a = g_host.active;
    if (!a || !a->book || !a->container || spine < 0) return nullptr;
    const auto& sv = a->book->get_spine();
    if (spine >= static_cast<int>(sv.size())) return nullptr;
    const std::string html = (a->book->is_paged() || a->book->is_fxl())
        ? a->book->get_content(sv[static_cast<size_t>(spine)].href).html
        : prepare_chapter_cached(a->book.get(), spine);
    if (html.empty()) return nullptr;
    const int layoutW = a->container->layout_width();
    const std::string prevBase = a->container->resource_base();
    const std::string pageBase = a->book->content_base(sv[static_cast<size_t>(spine)].href);
    if (!pageBase.empty()) a->container->set_resource_base(pageBase);
    litehtml::document::ptr doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 },
        a->container.get(), litehtml::master_css,
        build_user_css(single_page_geometry_active()));
    if (doc) {
        a->container->sync_private_fonts();
        doc->render(static_cast<litehtml::pixel_t>(layoutW));
        out_height = static_cast<float>(doc->height());
    }
    if (!pageBase.empty()) a->container->set_resource_base(prevBase);
    return doc;
}

// 绘制/呈现侧取可视单元：页族/FXL 同步排版（否则新进入视口的单元要等下一次
// 晋升才进池，边界后半屏长期空白）；文本流式仍只查池，由 worker 补齐后重绘。
litehtml::document* stream_unit_doc(int spine, float& out_height) {
    const ScrollMode m = resolve_scroll_mode();
    if (m == ScrollMode::PagedStack || m == ScrollMode::FxlStack)
        return stream_ensure_doc(spine, out_height);
    return stream_pool_doc(spine, out_height);
}

// 取窗口单元文档：命中池直接返回；未就绪按模式获取（文本→worker，页族/FXL→同步）。
litehtml::document* stream_ensure_doc(int spine, float& out_height) {
    litehtml::document* d = stream_pool_doc(spine, out_height);
    if (d) return d;
    TabState* a = g_host.active;
    if (!a || !a->book) return nullptr;
    const int n = static_cast<int>(a->book->get_spine().size());
    if (spine < 0 || spine >= n) return nullptr;
    if (resolve_scroll_mode() == ScrollMode::ChapterStream ||
        resolve_scroll_mode() == ScrollMode::FlowStack) {
        // 流式文本邻章必须走 worker（UI 线程禁止同步排版）。
        prelayout_submit_spine(spine, false);
        return nullptr;
    }
    float h = 0.0f;
    litehtml::document::ptr doc = sync_layout_unit(spine, h);
    if (!doc || h <= 0.0f) return nullptr;
    stream_pool_put(spine, std::move(doc), nullptr, h);
    return stream_pool_doc(spine, out_height);
}

// 装入窗口单元文档（worker 回投 / 同步排版共用）。container 随文档保活；
// 同步排版的文档建在 tab 级容器上，container 传空即可。
static void stream_pool_put(int spine, litehtml::document::ptr doc,
                            std::shared_ptr<PortableContainer> container, float height) {
    TabState* a = g_host.active;
    if (!doc || !a || !a->book) return;
    ContStreamDoc slot;
    slot.doc = std::move(doc);
    slot.container = std::move(container);
    // FlowStack：单元高 = 行单元显示高 U(H)；绘制侧仍直接取文档真实高。
    const float unitH = flow_stream_active()
        ? reading::flow_display_height(height, flow_slot_h()) : height;
    slot.height = unitH;
    slot.layoutW = a->container ? a->container->layout_width() : 0;
    slot.book = a->book.get();
    a->contStream[spine] = std::move(slot);
    ++a->contStreamEpoch;
    // 实测回投：单元高进高度索引 → prefix 更新 → 全局坐标与绘制位置一致。
    // 跨页连续（SpreadStack）单元 = 行：spine 与文档高都不对应行单元，
    // 行高只由 paint_spread_stream / paint_doc_row_stream 实测回投。
    if (!spread_units_active()) metrics_record_measurement(spine, unitH);
    // 窗口外旧单元释放（只保留锚点附近，内存不随书增长）。
    const int cur = a->cur_spine;
    const int keep = std::max(2, stream_window_radius() + 1);
    for (auto it = a->contStream.begin(); it != a->contStream.end(); ) {
        if (std::abs(it->first - cur) > keep) it = a->contStream.erase(it);
        else ++it;
    }
}

void stream_install_doc(int spine, litehtml::document::ptr doc,
                        std::shared_ptr<PortableContainer> container, float height) {
    stream_pool_put(spine, std::move(doc), std::move(container), height);
}

// 需要的窗口半径：按高度索引估算视口跨越的章数（短章簇 → 半径自动变大）。
int stream_window_radius() {
    if (!book_metrics_active()) return 2;
    // FlowStack 高度表是显示 px（行单元 U），视口也按画布高计；其余是文档 px。
    const float vh = flow_stream_active() && g_host.canvas
        ? static_cast<float>(g_host.canvas->GetClientSize().y) : viewport_h_doc();
    const double g = stream_global_y();
    int first = -1, last = -1;
    g_host.active->bookMetrics.visible_range(g, vh, first, last);
    const int span = (first >= 0 && last >= first) ? (last - first + 1) : 1;
    return std::clamp(span + 1, 2, kStreamWindowRadius);
}

// 向 worker 申请窗口内的章预排版（视口跨章数自适应）。
void stream_request_window() {
    TabState* a = g_host.active;
    if (!a || !a->book) return;
    if (!stream_scroll_active()) return;
    // 页族/FXL 单元走按需同步排版（stream_ensure_doc），此处不急切请求，
    // 避免滚动帧内同步排版抖动。
    if (resolve_scroll_mode() != ScrollMode::ChapterStream &&
        resolve_scroll_mode() != ScrollMode::FlowStack) return;
    const int n = static_cast<int>(a->book->get_spine().size());
    const int cur = a->cur_spine;
    const int r = stream_window_radius();
    for (int d = 1; d <= r; ++d) {
        const int cands[2] = { cur - d, cur + d };
        for (int s : cands) {
            if (s < 0 || s >= n) continue;
            if (a->contStream.count(s)) continue;   // 池里已有
            prelayout_submit_spine(s, false);
        }
    }
}

// 邻章文档到位后继续推进挂起的全局目标（章边界处不吞滚动输入）。
void stream_apply_pending() {
    TabState* a = g_host.active;
    if (!a) return;
    if (a->contPendingG < 0.0) return;
    if (!stream_scroll_active()) { a->contPendingG = -1.0; return; }
    continuous_scroll_stream(0.0f);
}

// 交集驱动绘制：visible_range 给出视口相交章区间；逐章按「章顶在屏上的 y」
// （y = prefix(i) - g）定位；clip 只覆盖该章的可见带——否则 litehtml 根背景
// 会按 clip 整幅铺开，把已绘内容刷白。
void paint_cont_stream(int w, int h) {
    TabState* a = g_host.active;
    if (!a || !a->book || !a->target) return;
    if (!book_metrics_active()) return;
    // 视口高取本次绘制的画布高（文档系）：带缓存烘焙时 h 是带高而非窗口高，
    // 若沿用 viewport_h_doc() 只会画到真实视口为止，带下半段后续单元全空白。
    const float vh = std::max(1.0f, static_cast<float>(h) / std::max(0.25f, a->zoom));
    const double g = stream_global_y();
    int first = -1, last = -1;
    a->bookMetrics.visible_range(g, vh, first, last);
    if (first < 0 || last < first) return;
    const int n = static_cast<int>(a->book->get_spine().size());
    // 锚点章已由 on_paint 绘制（y = -scroll_y）；此处补画其后的可视章。
    double covered = -static_cast<double>(a->scroll_y) + static_cast<double>(a->doc_h);
    for (int i = std::max(first, a->cur_spine + 1); i < n; ++i) {
        if (i > last && covered >= vh) break;   // 交集区间已画完且视口已覆盖
        double top = a->bookMetrics.prefix(i) - g;
        // 索引低估（未测章）时不得覆盖锚点章已绘尾部：取实际已覆盖下沿。
        if (top < covered) top = covered;
        if (top >= vh) break;                   // 该章已在视口下方
        const double hgt = a->bookMetrics.height(i);
        const double bandTop = std::max(0.0, top);
        const double bandBottom = std::min(static_cast<double>(vh), top + hgt);
        if (bandBottom > bandTop) {
            float hh = 0.0f;
            litehtml::document* d = stream_unit_doc(i, hh);
            if (d) {
                ensure_doc_target(d);
                a->target->set_transform_scale(a->zoom, a->zoom, 0.0f, 0.0f);
                litehtml::position clip{ 0.0f, static_cast<float>(bandTop),
                                         static_cast<float>(w) / a->zoom,
                                         static_cast<float>(bandBottom - bandTop) };
                d->draw(0, a->offset_x_doc, static_cast<float>(top), &clip);
            }
        }
        covered = std::max(covered, top + hgt);
    }
}

// ============================================================
// 分页设计 B：Single + Continuous 页族书连续页带
// 每 spine = 一页；相邻下一页文档按需解码/排版并缓存（含真实高度），绘制时接在
// 当前页正下方（y = doc_h - scroll_y），因此两页可同时进入视口且边界无空隙。
// 书名/布局宽/书指针任一变化即失效；末页无下一页返回 nullptr。
// ============================================================
litehtml::document* ensure_cont_next_doc(int spine, float& out_height) {
    out_height = 0.0f;
    // P1b 连续流式：邻章文档统一走视口窗口池（视口可跨多章，单槽装不下）。
    if (stream_scroll_active()) return stream_ensure_doc(spine, out_height);
    if (!g_host.active->book || !g_host.active->container || spine < 0) return nullptr;
    const auto& spineVec = g_host.active->book->get_spine();
    if (spine >= static_cast<int>(spineVec.size())) return nullptr;
    const int layoutW = g_host.active->container->layout_width();
    if (g_host.active->contNextDoc && g_host.active->contNextSpine == spine &&
        g_host.active->contNextBook == g_host.active->book.get() &&
        g_host.active->contNextLayoutW == layoutW) {
        out_height = g_host.active->contNextHeight;
        return g_host.active->contNextDoc.get();
    }
    // 阶段 3：文本书相邻章一律 worker 排版，UI 线程不做 createFromString+render。
    // 未就绪返回 nullptr（next_h=0，页带暂不越过当前章），完成后回投并刷新。
    if (!g_host.active->book->is_paged() && continuous_active() &&
        continuous_handoff_eligible()) {
        prelayout_install_neighbor(spine);
        if (g_host.active->contNextDoc && g_host.active->contNextSpine == spine &&
            g_host.active->contNextBook == g_host.active->book.get() &&
            g_host.active->contNextLayoutW == layoutW) {
            out_height = g_host.active->contNextHeight;
            return g_host.active->contNextDoc.get();
        }
        prelayout_submit_spine(spine, false);
        return nullptr;
    }
    // 文本书：相邻章与当前章走同一条预处理（JS/Math/SVG/media/连续样式），
    // 并命中预排版队列的 ±2 预处理缓存；页族书保持原始 HTML（无需预处理）。
    const std::string html = g_host.active->book->is_paged()
        ? g_host.active->book->get_content(spineVec[static_cast<size_t>(spine)].href).html
        : prepare_chapter_cached(g_host.active->book.get(), spine);
    if (html.empty()) return nullptr;
    // B1：邻章文档按自己的资源基址建/排，完成后恢复容器原基址。
    const std::string prevBase = g_host.active->container->resource_base();
    const std::string pageBase =
        g_host.active->book->content_base(spineVec[static_cast<size_t>(spine)].href);
    if (!pageBase.empty()) g_host.active->container->set_resource_base(pageBase);
    g_host.active->contNextDoc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 },
        g_host.active->container.get(), litehtml::master_css, build_user_css(single_page_geometry_active()));
    if (g_host.active->contNextDoc) {
        g_host.active->container->sync_private_fonts();
        g_host.active->contNextDoc->render(static_cast<litehtml::pixel_t>(layoutW));
        g_host.active->contNextHeight = static_cast<float>(g_host.active->contNextDoc->height());
    } else {
        g_host.active->contNextHeight = 0.0f;
    }
    if (!pageBase.empty()) g_host.active->container->set_resource_base(prevBase);
    if (!g_host.active->book->is_paged())
        metrics_record_measurement(spine, g_host.active->contNextHeight);
    g_host.active->contNextSpine = spine;
    g_host.active->contNextBook = g_host.active->book.get();
    g_host.active->contNextLayoutW = layoutW;
    out_height = g_host.active->contNextHeight;
    return g_host.active->contNextDoc.get();
}

// 无缝连续的上一章文档缓存（与 ensure_cont_next_doc 镜像）；书首返回 nullptr。
litehtml::document* ensure_cont_prev_doc(int spine, float& out_height) {
    out_height = 0.0f;
    // P1b 连续流式：邻章文档统一走视口窗口池（视口可跨多章，单槽装不下）。
    if (stream_scroll_active()) return stream_ensure_doc(spine, out_height);
    if (!g_host.active->book || !g_host.active->container || spine < 0) return nullptr;
    const auto& spineVec = g_host.active->book->get_spine();
    if (spine >= static_cast<int>(spineVec.size())) return nullptr;
    const int layoutW = g_host.active->container->layout_width();
    if (g_host.active->contPrevDoc && g_host.active->contPrevSpine == spine &&
        g_host.active->contPrevBook == g_host.active->book.get() &&
        g_host.active->contPrevLayoutW == layoutW) {
        out_height = g_host.active->contPrevHeight;
        return g_host.active->contPrevDoc.get();
    }
    if (!g_host.active->book->is_paged() && continuous_active() &&
        continuous_handoff_eligible()) {
        prelayout_install_neighbor(spine);
        if (g_host.active->contPrevDoc && g_host.active->contPrevSpine == spine &&
            g_host.active->contPrevBook == g_host.active->book.get() &&
            g_host.active->contPrevLayoutW == layoutW) {
            out_height = g_host.active->contPrevHeight;
            return g_host.active->contPrevDoc.get();
        }
        prelayout_submit_spine(spine, false);
        return nullptr;
    }
    const std::string html = g_host.active->book->is_paged()
        ? g_host.active->book->get_content(spineVec[static_cast<size_t>(spine)].href).html
        : prepare_chapter_cached(g_host.active->book.get(), spine);
    if (html.empty()) return nullptr;
    // B1：邻章文档按自己的资源基址建/排，完成后恢复容器原基址。
    const std::string prevBase = g_host.active->container->resource_base();
    const std::string pageBase =
        g_host.active->book->content_base(spineVec[static_cast<size_t>(spine)].href);
    if (!pageBase.empty()) g_host.active->container->set_resource_base(pageBase);
    g_host.active->contPrevDoc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 },
        g_host.active->container.get(), litehtml::master_css, build_user_css(single_page_geometry_active()));
    if (g_host.active->contPrevDoc) {
        g_host.active->container->sync_private_fonts();
        g_host.active->contPrevDoc->render(static_cast<litehtml::pixel_t>(layoutW));
        g_host.active->contPrevHeight = static_cast<float>(g_host.active->contPrevDoc->height());
    } else {
        g_host.active->contPrevHeight = 0.0f;
    }
    if (!pageBase.empty()) g_host.active->container->set_resource_base(prevBase);
    if (!g_host.active->book->is_paged())
        metrics_record_measurement(spine, g_host.active->contPrevHeight);
    g_host.active->contPrevSpine = spine;
    g_host.active->contPrevBook = g_host.active->book.get();
    g_host.active->contPrevLayoutW = layoutW;
    out_height = g_host.active->contPrevHeight;
    return g_host.active->contPrevDoc.get();
}

// 相邻下一章高度（文档 px）；末章为 0。ensure_cont_next_doc 自带缓存判重，
// 逐滚轮档调用只是一次指针/尺寸比对，不触发解码/排版（已预取时）。
float cont_next_height() {
    if (!cont_band_active() || !g_host.active->book) return 0.0f;
    const int n = static_cast<int>(g_host.active->book->get_spine().size());
    if (g_host.active->cur_spine + 1 >= n) return 0.0f;
    float nextH = 0.0f;
    (void)ensure_cont_next_doc(g_host.active->cur_spine + 1, nextH);
    return std::max(0.0f, nextH);
}

// 相邻上一章高度（文档 px）；首章为 0。
float cont_prev_height() {
    if (!cont_band_active() || !g_host.active->book) return 0.0f;
    if (g_host.active->cur_spine <= 0) return 0.0f;
    float prevH = 0.0f;
    (void)ensure_cont_prev_doc(g_host.active->cur_spine - 1, prevH);
    return std::max(0.0f, prevH);
}

// 页族页 HTML 里的图片地址（漫画/PDF 为 #img=N，DjVu 为 #page=N）。
// 只做字符串提取，不排版文档——供邻行预解码使用。
static std::string page_image_src(int spine) {
    TabState* a = g_host.active;
    if (!a || !a->book || spine < 0) return {};
    const auto& sv = a->book->get_spine();
    if (spine >= static_cast<int>(sv.size())) return {};
    const std::string html = a->book->get_content(sv[static_cast<size_t>(spine)].href).html;
    const size_t p = html.find("src=\"");
    if (p == std::string::npos) return {};
    const size_t q = html.find('"', p + 5);
    if (q == std::string::npos) return {};
    return html.substr(p + 5, q - p - 5);
}

// P3 跨页连续（行单元）：单元 = 行，行内各页为独立 litehtml 文档，文档取窗口池、
// 未就绪同步排版。宽高比来源两档：FXL 有 OPF viewport 用固定页尺寸；其余（缺 meta
// 的 pre-paginated FXL、页族漫画/PDF/DjVu 的 <img> 页）用文档实际排版高——页族
// 页 HTML 的图片按布局宽排版，文档高即显示高（实测与旧图像路径行高一致）。
static bool paint_doc_row_stream(int w, int h) {
    TabState* a = g_host.active;
    if (!a || !a->book || !a->target || !a->container) return false;
    const bool fxl = a->book->is_fxl();
    float pw = 0.0f, ph = 0.0f;
    const bool fixed = fxl && a->book->get_fxl_page_size(pw, ph) && pw > 0.0f && ph > 0.0f;
    const int n = static_cast<int>(a->book->get_spine().size());
    if (n <= 0 || !book_metrics_active()) return false;
    const bool coverOff = a->viewPrefsLoaded ? a->viewPrefs.cover_offset_active()
                                             : (reading_prefs_reload(), a->viewPrefs.cover_offset_active());
    // 漫画方向是用户配置（g_cfg.comic_rtl），FXL 是书元数据（spine 页序）。
    const bool rtl = fxl ? a->book->is_rtl_spine() : g_cfg.comic_rtl;
    const double g = stream_global_y();
    int first = -1, last = -1;
    a->bookMetrics.visible_range(g, static_cast<double>(h), first, last);
    if (first < 0 || last < first) return false;
    a->target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    const int units = a->bookMetrics.count();
    for (int row = first; row <= last && row < units; ++row) {
        int pages[2] = {-1, -1};
        const int cnt = reading::spread_row_pages(row, n, coverOff, pages);
        if (cnt <= 0) continue;
        litehtml::document* docs[2] = {nullptr, nullptr};
        float dw[2] = {0.0f, 0.0f};
        float dh[2] = {0.0f, 0.0f};
        float aspects[2] = {0.0f, 0.0f};
        for (int i = 0; i < cnt; ++i) {
            float hgt = 0.0f;
            docs[i] = stream_ensure_doc(pages[i], hgt);
            if (!docs[i] || hgt <= 0.0f) { docs[i] = nullptr; continue; }
            if (fixed) {
                dw[i] = pw;
                dh[i] = ph;
            } else {
                // 宽高都取文档自身渲染结果：池里文档可能按旧布局宽排版（滚动条出现/消失），
                // 用当前 layout_width 会与文档高错配，行高随窗口状态漂移。
                dw[i] = static_cast<float>(docs[i]->width());
                dh[i] = static_cast<float>(docs[i]->height());
            }
            if (dh[i] <= 0.0f) { docs[i] = nullptr; continue; }
            aspects[i] = dw[i] / dh[i];
        }
        const auto lay = reading::compute_spread_row(static_cast<float>(w), pages, aspects, cnt, rtl);
        if (lay.row_h > 0.0f &&
            std::fabs(lay.row_h - a->bookMetrics.height(row)) > 0.5f)
            metrics_record_measurement(row, lay.row_h);
        const float top = static_cast<float>(a->bookMetrics.prefix(row) - g);
        for (int i = 0; i < cnt; ++i) {
            const auto& sl = lay.slots[i];
            if (!docs[i] || sl.w <= 0.0f || sl.h <= 0.0f) continue;
            const float scale = std::min(sl.w / dw[i], sl.h / dh[i]);
            if (scale <= 0.0f) continue;
            const float dx = sl.x + (sl.w - dw[i] * scale) * 0.5f;
            const float dy = top + sl.y + (sl.h - dh[i] * scale) * 0.5f;
            a->target->set_transform_scale(scale, scale, 0.0f, 0.0f);
            // clip 与 draw 的 x/y 同处平移后坐标：litehtml 用 bounds+(x,y) 与 clip 相交裁剔除，
            // 传文档本地 {0,0,dw,dh} 会把右槽（x 偏移 > 文档宽）整页裁掉。
            litehtml::position clip{dx / scale, dy / scale, dw[i], dh[i]};
            ensure_doc_target(docs[i]);
            docs[i]->draw(0, dx / scale, dy / scale, &clip);
        }
    }
    // 邻行预解码：快速滚动时下一行两页通常整行未解码，等 draw 同步解码/光栅化
    // （PDF 每次取图 = pdfium 光栅化）会闪白。只排布局外一行，不建文档。
    {
        static auto lastTick = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (now - lastTick >= std::chrono::milliseconds(250)) {
            lastTick = now;
            const int cand[2] = {last + 1, first - 1};
            for (int r : cand) {
                if (r < 0 || r >= units) continue;
                int pg[2] = {-1, -1};
                const int c = reading::spread_row_pages(r, n, coverOff, pg);
                for (int i = 0; i < c; ++i) {
                    const std::string src = page_image_src(pg[i]);
                    if (!src.empty()) a->container->prefetch_image(src.c_str());
                }
            }
        }
    }
    a->doc_h = static_cast<float>(a->bookMetrics.height(stream_anchor_unit()));
    return true;
}

bool paint_spread_stream(int w, int h) {
    if (!g_host.active || !g_host.active->book || !g_host.active->target || !g_host.canvas)
        return false;
    if (!book_metrics_active()) return false;
    return paint_doc_row_stream(w, h);
}

bool paint_comic_spread(int w, int h) {
    if (!g_host.active->book || !g_host.active->target || !g_host.canvas) return false;
    const int n = static_cast<int>(g_host.active->book->get_spine().size());
    if (n <= 0) return false;
    const bool rtl = g_cfg.comic_rtl;
    const bool fitW = g_cfg.comic_fit_width;
    // A3：封面偏移按页布局模式派生（漫画/书籍视图=true，双页 Facing=false）。
    const bool coverOff = g_host.active->viewPrefs.cover_offset_active();
    const int cnt = reading::spread_count(n, coverOff);
    g_host.active->spreadIndex = std::clamp(g_host.active->spreadIndex, 0, cnt - 1);

    // 解码并缓存槽位图像（CBZ/CBR/PDF 均支持 "#img=N" 1 基原始字节）。
    auto ensure_slot = [&](int slot, int page0) -> bool {
        if (page0 < 0 || page0 >= n) return false;
        if (g_host.active->spreadCachePage[slot] == page0 &&
            !g_host.active->spreadCacheRgba[slot].empty())
            return true;
        g_host.active->spreadCacheRgba[slot].clear();
        g_host.active->spreadCacheW[slot] = g_host.active->spreadCacheH[slot] = 0;
        const std::string url = "#img=" + std::to_string(page0 + 1);
        std::vector<std::uint8_t> bytes = g_host.active->book->get_binary("", url);
        if (bytes.empty()) { g_host.active->spreadCachePage[slot] = page0; return false; }
        int iw = 0, ih = 0;
        unsigned char* px = stbi_load_from_memory(
            bytes.data(), static_cast<int>(bytes.size()), &iw, &ih, nullptr, 4);
        if (!px || iw <= 0 || ih <= 0) {
            if (px) stbi_image_free(px);
            g_host.active->spreadCachePage[slot] = page0;
            return false;
        }
        g_host.active->spreadCacheRgba[slot].assign(px, px + static_cast<size_t>(iw) * ih * 4);
        g_host.active->spreadCacheW[slot] = iw;
        g_host.active->spreadCacheH[slot] = ih;
        g_host.active->spreadCachePage[slot] = page0;
        stbi_image_free(px);
        return true;
    };

    // 先按未知宽高比取槽位页号并解码，再用首槽真实宽高比重算几何。
    auto prelim = reading::compute_spread(n, static_cast<float>(w), static_cast<float>(h),
                                          0.0f, coverOff, rtl, fitW, g_host.active->spreadIndex);
    float aspect = 0.0f;
    for (size_t i = 0; i < prelim.slots.size() && i < 2; ++i) {
        ensure_slot(static_cast<int>(i), prelim.slots[i].page);
        if (aspect <= 0.0f && g_host.active->spreadCacheH[i] > 0)
            aspect = static_cast<float>(g_host.active->spreadCacheW[i]) /
                     static_cast<float>(g_host.active->spreadCacheH[i]);
    }
    auto layout = reading::compute_spread(n, static_cast<float>(w), static_cast<float>(h),
                                         aspect, coverOff, rtl, fitW, g_host.active->spreadIndex);
    // 槽位矩形已是视口 DIP 坐标（compute_spread 内 contain 适配），变换归零避免与 zoom 双重缩放。
    g_host.active->target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    for (size_t i = 0; i < layout.slots.size() && i < 2; ++i) {
        const auto& s = layout.slots[i];
        if (s.page < 0) continue;
        ensure_slot(static_cast<int>(i), s.page);
        if (g_host.active->spreadCacheRgba[i].empty()) continue;
        g_host.active->target->draw_image_rgba(
            s.x, s.y, s.w, s.h, g_host.active->spreadCacheRgba[i].data(),
            static_cast<std::size_t>(g_host.active->spreadCacheW[i]) * 4,
            g_host.active->spreadCacheH[i]);
    }
    return true;
}

// ---------------- F6 EPUB/TXT 流式双栏 ----------------
bool reading_flow_spread_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    // 仅流式书（非图像分页、非 FXL 固定版式、非竖排）走双栏切片；
    // FXL 由 F5 fit 缩放 + fxl_dual 处理，竖排由 F18 分支处理，漫画/PDF 走 comic 分支。
    // A1：双页总开关由页布局模式派生；流式双栏 v1 恒 cover_offset=false（§8.1）。
    // 方案 A：流式书连续模式统一单栏（FlowStack 停用）；双页仅在分页模式生效。
    if (continuous_active()) return false;
    return g_host.active->viewPrefs.two_page_active() && g_host.active->book && !g_host.active->homeActive &&
           !g_host.active->book->is_paged() && !g_host.active->book->is_fxl() &&
           !g_host.active->viewPrefs.vertical;
}

// 两等宽槽几何（RTL 时先读位在右）；与中性 compute_spread 同口径。
static void e1_flow_slots(int w, int h, bool rtl,
                          float& slotW, float& slotH,
                          float& x0, float& x1, float& y0) {
    auto lay = reading::compute_spread(2, static_cast<float>(w), static_cast<float>(h),
                                       0.0f, false, rtl, false, 0);
    slotW = lay.slots[0].w;
    slotH = lay.slots[0].h;
    x0 = lay.slots[0].x;
    y0 = lay.slots[0].y;
    x1 = lay.slots.size() > 1 ? lay.slots[1].x : x0 + slotW + 10.0f;
}

bool paint_flow_spread(int w, int h) {
    if (!g_host.active->book || !g_host.active->target || !g_host.active->doc) return false;
    const bool rtl = g_host.active->book->is_rtl_spine();
    float slotW = 0.0f, slotH = 0.0f, x0 = 0.0f, x1 = 0.0f, y0 = 0.0f;
    e1_flow_slots(w, h, rtl, slotW, slotH, x0, x1, y0);
    if (slotW <= 1.0f || slotH <= 1.0f) return false;
    // 流式双栏固定 zoom=1：版心已按半宽排版（见 render_current_chapter），槽位即视口 DIP。
    g_host.active->zoom = 1.0f;
    g_host.active->target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    const int colW = std::max(1, static_cast<int>(std::lround(slotW)));
    const int colH = std::max(1, static_cast<int>(std::lround(slotH)));
    // 先读位槽显示 [scroll_y, scroll_y+slotH]，次位槽显示紧随的下一纵切片；
    // 两次调用复用同一 litehtml 文档与生产 doc->draw 原语，仅平移/裁剪不同。
    for (int i = 0; i < 2; ++i) {
        const float slotX = (i == 0) ? x0 : x1;
        const float sliceY = g_host.active->scroll_y + static_cast<float>(i) * slotH;
        litehtml::position clip{0.0f, 0.0f, static_cast<float>(colW), static_cast<float>(colH)};
        // 槽位裁剪下推到画布：doc->draw 的 clip 仅作为 litehtml 元素相交提示，不会
        // 形成 Skia 画布裁剪；未收窄的溢出元素（宽表/pre/裸图）会越入中缝或邻槽。
        // 这里按槽位矩形 push_clip，两栏各自不越界；纵向切片仍由上面的 clip 控制。
        litehtml::position slotRect{slotX, y0, slotW, slotH};
        const litehtml::border_radiuses noRadius;
        g_host.active->target->push_clip(slotRect, noRadius);
        ensure_doc_target(g_host.active->doc.get());
        g_host.active->doc->draw(0, slotX, -sliceY, &clip);
        g_host.active->target->pop_clip();
    }
    return true;
}

// FlowStack：行单元交集绘制。单元 = 章，显示高 U = ceil(H/2S)·S；
// 视口顶在锚点章内偏移 local = g − prefix(i)，行相位 f = local mod S：
// 行 r 的屏幕顶 = prefix(i) + rS − g，两列切片 = [2rS+f, +S)、[2rS+S+f, +S)。
// 章边界（U 为 S 整数倍）行带自动对齐，后续章 local<0 时 f 归零、章顶即内容 0。
bool paint_flow_stream(int w, int h) {
    TabState* a = g_host.active;
    if (!a || !a->book || !a->target || !a->doc) return false;
    if (!book_metrics_active()) return false;
    const bool rtl = a->book->is_rtl_spine();
    float slotW = 0.0f, slotH = 0.0f, x0 = 0.0f, x1 = 0.0f, y0 = 0.0f;
    e1_flow_slots(w, h, rtl, slotW, slotH, x0, x1, y0);
    if (slotW <= 1.0f || slotH <= 1.0f) return false;
    a->zoom = 1.0f;
    a->target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    const int colW = std::max(1, static_cast<int>(std::lround(slotW)));
    const int colH = std::max(1, static_cast<int>(std::lround(slotH)));
    const float vh = static_cast<float>(h);
    const double g = stream_global_y();
    int first = -1, last = -1;
    a->bookMetrics.visible_range(g, vh, first, last);
    if (first < 0 || last < first) return false;
    const int n = static_cast<int>(a->book->get_spine().size());
    for (int i = std::max(0, first); i <= std::min(last, n - 1); ++i) {
        float hh = 0.0f;
        litehtml::document* d = stream_unit_doc(i, hh);
        if (!d) continue;
        const float H = static_cast<float>(d->height());
        if (H <= 0.0f) continue;
        const double local = g - a->bookMetrics.prefix(i);
        float f = 0.0f;
        int r0 = 0;
        const int rows = static_cast<int>(std::ceil(H / (2.0f * slotH)));
        if (local >= 0.0) {
            const double rr = std::floor(local / slotH);
            r0 = static_cast<int>(rr);
            f = static_cast<float>(local - rr * static_cast<double>(slotH));
        }
        // 行内偏移 f 只作用于锚点行的命中：屏幕 0 显示的面板 = 2rS+f（flow_row_at 口径）。
        // 行本身按 f 上移（rowTop = (r−r0)·S − f），其余行切片固定 2rS——
        // 若每行切片都 +f，则视觉位移 2px/滚轮 px（两栏各 2px），1:1 手感丢失。
        const float rowBase = (local >= 0.0)
            ? (-f - static_cast<float>(r0) * slotH) : -static_cast<float>(local);
        ensure_doc_target(d);
        // 行顶量化到整数设备像素：与 P2 行带缓存（行带按整数行落屏）同口径，
        // 滚动跨帧文字不再按分数偏移反复重栅格化（亚像素抖动）。
        const float dsf = std::max(0.01f, g_host.canvas
            ? static_cast<float>(g_host.canvas->GetContentScaleFactor()) : 1.0f);
        const float rowBaseQ = std::round(rowBase * dsf) / dsf;
        for (int r = std::max(0, r0); r < rows; ++r) {
            const float rowTop = rowBaseQ + static_cast<float>(r) * slotH;
            if (rowTop >= vh) break;
            if (rowTop + slotH <= 0.0f) continue;
            const float s0 = 2.0f * static_cast<float>(r) * slotH;
            if (s0 >= H) break;
            for (int c = 0; c < 2; ++c) {
                const float slice = s0 + static_cast<float>(c) * slotH;
                if (slice >= H) continue;
                const float slotX = (c == 0) ? x0 : x1;
                // canvas 槽位裁剪（真实越界约束）+ litehtml 相交剪枝（同屏幕坐标）。
                litehtml::position slotRect{slotX, rowTop, slotW, slotH};
                const litehtml::border_radiuses noRadius;
                a->target->push_clip(slotRect, noRadius);
                litehtml::position clip{slotX, rowTop,
                                        static_cast<float>(colW), static_cast<float>(colH)};
                d->draw(0, slotX, rowTop - slice, &clip);
                a->target->pop_clip();
            }
        }
    }
    return true;
}
bool reading_fxl_spread_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    // FXL 固定版式书 + 双页类模式 + fxl_dual 联动；F18 竖排优先关闭。
    // A1：双页总开关由页布局模式派生。
    return g_host.active->viewPrefs.two_page_active() && g_host.active->viewPrefs.fxl_dual &&
           g_host.active->book && !g_host.active->homeActive && g_host.active->book->is_fxl() &&
           !g_host.active->viewPrefs.vertical;
}

void fxl_spread_nav(int delta) {
    if (!g_host.active->book || !g_host.canvas) return;
    const int n = static_cast<int>(g_host.active->book->get_spine().size());
    if (n <= 0) return;
    const int cur = std::clamp(g_host.active->cur_spine, 0, n - 1);
    // A3：封面偏移按页布局模式派生（书籍视图=true，双页 Facing=false）。
    const bool coverOff = g_host.active->viewPrefs.cover_offset_active();
    const int cnt = reading::spread_count(n, coverOff);
    int idx = reading::spread_index_for_page(cur, coverOff);
    idx = std::clamp(idx + delta, 0, cnt - 1);
    const int first = reading::first_page_of_spread(idx, coverOff);
    if (first >= 0) g_host.active->cur_spine = std::clamp(first, 0, n - 1);
    g_host.active->scroll_y = 0.0f;
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = g_host.active->cur_spine;
        g_recorder->m_book_record.lastOffset = 0;
    }
    // FXL 主文档按当前 spine 重建（render_current_chapter 内按原始 viewport 尺寸排版）。
    render_current_chapter();
    sync_nav();
}

bool paint_fxl_spread(int w, int h) {
    if (!g_host.active->book || !g_host.active->target || !g_host.active->doc || !g_host.active->container) return false;
    float pw = 0.0f, ph = 0.0f;
    if (!g_host.active->book->get_fxl_page_size(pw, ph) || pw <= 0.0f || ph <= 0.0f) return false;
    const int n = static_cast<int>(g_host.active->book->get_spine().size());
    if (n <= 0) return false;
    const bool rtl = g_host.active->book->is_rtl_spine();
    const int cur = std::clamp(g_host.active->cur_spine, 0, n - 1);
    // A3：封面偏移按页布局模式派生（书籍视图=true，双页 Facing=false）。
    const bool coverOff = g_host.active->viewPrefs.cover_offset_active();
    const int cnt = reading::spread_count(n, coverOff);
    int idx = reading::spread_index_for_page(cur, coverOff);
    idx = std::clamp(idx, 0, cnt - 1);

    // 次位槽（相邻 spine）文档缓存；主槽直接用 render_current_chapter 建好的 g_host.active->doc。
    auto ensure_other = [&](int page) -> litehtml::document* {
        if (page < 0 || page >= n) return nullptr;
        const int layoutW = static_cast<int>(std::lround(pw));
        if (g_host.active->fxlDocOther && g_host.active->fxlDocOtherSpine == page &&
            g_host.active->fxlDocOtherBook == g_host.active->book.get() &&
            g_host.active->fxlDocOtherLayoutW == layoutW) {
            return g_host.active->fxlDocOther.get();
        }
        const auto& spine = g_host.active->book->get_spine();
        if (page >= static_cast<int>(spine.size())) return nullptr;
        const std::string html = g_host.active->book->get_content(spine[page].href).html;
        if (html.empty()) return nullptr;
        const std::string prevBase = g_host.active->container->resource_base();
        const std::string pageBase = g_host.active->book->content_base(spine[page].href);
        if (!pageBase.empty()) g_host.active->container->set_resource_base(pageBase);
        g_host.active->fxlDocOther = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 },
            g_host.active->container.get(), litehtml::master_css, build_user_css(single_page_geometry_active()));
        if (g_host.active->fxlDocOther) {
            g_host.active->container->sync_private_fonts();
            g_host.active->fxlDocOther->render(static_cast<litehtml::pixel_t>(layoutW));
        }
        if (!pageBase.empty()) g_host.active->container->set_resource_base(prevBase);
        g_host.active->fxlDocOtherSpine = page;
        g_host.active->fxlDocOtherBook = g_host.active->book.get();
        g_host.active->fxlDocOtherLayoutW = layoutW;
        return g_host.active->fxlDocOther.get();
    };

    // 与 F6 漫画双页完全一致的槽位几何：封面单页偏移 + (1,2)(3,4) 配对 + RTL 先读位。
    // A3：封面偏移由页布局模式派生，不再硬编码 true。
    auto layout = reading::compute_fxl_spread(n, static_cast<float>(w), static_cast<float>(h),
                                              pw / ph, coverOff, rtl, idx);
    g_host.active->target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    for (size_t i = 0; i < layout.slots.size() && i < 2; ++i) {
        const auto& s = layout.slots[i];
        if (s.page < 0) continue;
        litehtml::document* d = (s.page == cur) ? g_host.active->doc.get() : ensure_other(s.page);
        if (!d) continue;
        const float scale = std::min(s.w / pw, s.h / ph);
        if (scale <= 0.0f) continue;
        const float dw = pw * scale, dh = ph * scale;
        const float dx = s.x + (s.w - dw) * 0.5f;
        const float dy = s.y + (s.h - dh) * 0.5f;
        // 变换以原点为中心缩放；draw 的 x/y 为文档坐标，除以 scale 换算到槽位偏移。
        g_host.active->target->set_transform_scale(scale, scale, 0.0f, 0.0f);
        // clip 需与 draw 平移同坐标系（litehtml 以 bounds+(x,y) 相交剔除），
        // 否则右槽整页落在 {0,0,pw,ph} 之外被裁掉。
        litehtml::position clip{dx / scale, dy / scale, pw, ph};
        ensure_doc_target(d);
        d->draw(0, dx / scale, dy / scale, &clip);
    }
    return true;
}

// C5/C6：把当前 spread 模式的各槽位反算为选区映射段。
// 流式双栏：同一 doc 的两列各显示不同纵向切片（scale=1，dy 携带切片偏移）；
// FXL 双文档：两槽各自独立 doc + contain 缩放，屏幕→文档需除 scale。
bool spread_selection_segs(std::vector<SpreadSelSeg>& out)
{
    out.clear();
    if (!g_host.canvas || !g_host.active->book || g_host.active->homeActive || !g_host.active->doc) return false;
    const int w = std::max(1, g_host.canvas->GetClientSize().GetWidth());
    const int h = std::max(1, g_host.canvas->GetClientSize().GetHeight());

    if (flow_stream_active() && book_metrics_active()) {
        // 连续双栏：与 paint_flow_stream 同几何，逐章逐行两槽落段（可跨章）。
        const bool rtl = g_host.active->book->is_rtl_spine();
        float sw = 0.0f, sh = 0.0f, x0 = 0.0f, x1 = 0.0f, y0 = 0.0f;
        e1_flow_slots(w, h, rtl, sw, sh, x0, x1, y0);
        if (sw <= 1.0f || sh <= 1.0f) return false;
        const float vh = static_cast<float>(h);
        const double g = stream_global_y();
        int first = -1, last = -1;
        g_host.active->bookMetrics.visible_range(g, vh, first, last);
        if (first < 0 || last < first) return false;
        const int n = static_cast<int>(g_host.active->book->get_spine().size());
        for (int i = std::max(0, first); i <= std::min(last, n - 1); ++i) {
            float th = 0.0f;
            litehtml::document* d = stream_pool_doc(i, th);
            if (!d) continue;
            const float H = static_cast<float>(d->height());
            if (H <= 0.0f) continue;
            const double local = g - g_host.active->bookMetrics.prefix(i);
            float f = 0.0f;
            int r0 = 0;
            if (local >= 0.0) {
                const double rr = std::floor(local / sh);
                r0 = static_cast<int>(rr);
                f = static_cast<float>(local - rr * static_cast<double>(sh));
            }
            const int rows = static_cast<int>(std::ceil(H / (2.0f * sh)));
            const float rowBase = (local >= 0.0)
                ? (-f - static_cast<float>(r0) * sh) : -static_cast<float>(local);
            for (int r = std::max(0, r0); r < rows; ++r) {
                const float rowTop = rowBase + static_cast<float>(r) * sh;
                if (rowTop >= vh) break;
                if (rowTop + sh <= 0.0f) continue;
                for (int c = 0; c < 2; ++c) {
                    const float slice = 2.0f * static_cast<float>(r) * sh
                                        + static_cast<float>(c) * sh;
                    if (slice >= H) continue;
                    const float slotX = (c == 0) ? x0 : x1;
                    out.push_back(SpreadSelSeg{ d, slotX, rowTop - slice, 1.0f, i });
                }
            }
        }
        return !out.empty();
    }

    if (reading_flow_spread_active()) {
        const bool rtl = g_host.active->book->is_rtl_spine();
        float sw = 0.0f, sh = 0.0f, x0 = 0.0f, x1 = 0.0f, y0 = 0.0f;
        e1_flow_slots(w, h, rtl, sw, sh, x0, x1, y0);
        if (sw <= 1.0f || sh <= 1.0f) return false;
        for (int i = 0; i < 2; ++i) {
            const float slotX = (i == 0) ? x0 : x1;
            const float sliceY = g_host.active->scroll_y + static_cast<float>(i) * sh;
            out.push_back(SpreadSelSeg{ g_host.active->doc.get(), slotX, y0 - sliceY,
                                        1.0f, g_host.active->cur_spine });
        }
        return true;
    }

    if (reading_fxl_spread_active()) {
        float pw = 0.0f, ph = 0.0f;
        if (!g_host.active->book->get_fxl_page_size(pw, ph) || pw <= 0.0f || ph <= 0.0f) return false;
        const int n = static_cast<int>(g_host.active->book->get_spine().size());
        if (n <= 0) return false;
        const bool rtl = g_host.active->book->is_rtl_spine();
        const bool coverOff = g_host.active->viewPrefs.cover_offset_active();
        const int cur = std::clamp(g_host.active->cur_spine, 0, n - 1);
        int idx = reading::spread_index_for_page(cur, coverOff);
        idx = std::clamp(idx, 0, reading::spread_count(n, coverOff) - 1);
        auto layout = reading::compute_fxl_spread(n, static_cast<float>(w), static_cast<float>(h),
                                                  pw / ph, coverOff, rtl, idx);
        for (size_t i = 0; i < layout.slots.size() && i < 2; ++i) {
            const auto& s = layout.slots[i];
            if (s.page < 0) continue;
            litehtml::document* d = (s.page == cur)
                ? g_host.active->doc.get() : g_host.active->fxlDocOther.get();
            if (!d) continue;
            const float scale = std::min(s.w / pw, s.h / ph);
            if (scale <= 0.0f) continue;
            const float dx = s.x + (s.w - pw * scale) * 0.5f;
            const float dy = s.y + (s.h - ph * scale) * 0.5f;
            out.push_back(SpreadSelSeg{ d, dx, dy, scale, s.page });
        }
        return !out.empty();
    }
    return false;
}

// ---------------- F18 竖排排版 ----------------
bool reading_vertical_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    // 竖排仅作用于流式文本书（EPUB/TXT/HTML/MD）；图像漫画走 F6 双页；
    // FXL 固定版式走 F5 双 spine 并排，不做竖排重排。
    return g_host.active->viewPrefs.vertical && g_host.active->book && !g_host.active->homeActive &&
           !g_host.active->book->is_paged() && !g_host.active->book->is_fxl();
}

void vertical_scroll_by(float dx) {
    if (!g_host.canvas) return;
    invalidate_base_frame();   // P1：竖排横向滚动 → 基帧重建
    const int w = std::max(1, g_host.canvas->GetClientSize().GetWidth());
    const float maxX = std::max(0.0f, g_host.active->verticalContentW - static_cast<float>(w));
    g_host.active->verticalScrollX = std::clamp(g_host.active->verticalScrollX + dx, 0.0f, maxX);
    g_host.canvas->Refresh(false);
}

// G10①：Skia bounds 竖排度量提供者（宿主侧接线；布局层纯函数不依赖 Skia）。
// 按字形实际 ink bounds 在 em 框内纵向居中；字体记录经 shared_ptr 保活，句柄无效走 0.10em 回退。
struct VerticalSkiaMetrics : public reading::IVerticalMetrics {
    litehtml::uint_ptr hf = 0;
    explicit VerticalSkiaMetrics(litehtml::uint_ptr hFont) : hf(hFont) {}

    reading::VerticalPunctMetrics vertical_metrics(uint32_t cp, float font_size) const override {
        reading::VerticalPunctMetrics out;
        auto rec = render::skia_detail::lookup_font(hf);
        if (!rec) { obs::crumb("vertmetrics", "lookup_font null"); out.center_y_em = 0.10f; return out; }
        const std::string u8 = e1_utf8_encode(cp);
        const sk_sp<SkTypeface> tf =
            render::skia_detail::cjk_fallback_for(rec->typeface.get(), u8.c_str(),
                                                  &rec->css_chain);
        SkFont font(tf ? tf : rec->typeface, rec->size);
        SkFontMetrics fm;
        font.getMetrics(&fm);
        const SkGlyphID gid = font.unicharToGlyph(static_cast<SkUnichar>(cp));
        SkRect bounds[1];
        SkGlyphID gids[1] = {gid};
        font.getBounds(gids, 1, bounds, nullptr);
        const float em = rec->size > 0.0f ? rec->size : font_size;
        const float boxH = fm.fDescent - fm.fAscent;   // em 框高 = 下行 − 上行（非求和）
        const float inkH = bounds[0].height();
        const float centeredTop = fm.fAscent + (boxH - inkH) * 0.5f;
        out.center_y_em = (centeredTop - bounds[0].fTop) / em;
        out.advance_em = 1.0f;
        return out;
    }
};

bool paint_vertical_reading(int w, int h) {
    if (!g_host.active->book || !g_host.active->target || !g_host.active->metrics) return false;
    const float fs = static_cast<float>(g_cfg.font_size);
    // G8 悬挂 0.35em 突出列顶/底，另留 0.15em 列内顶垫；上下边距按 0.5em 放宽，
    // 保证悬挂 ink 不被画布边缘裁切（render/reading_layout 权属内不变）。
    const float margin = std::max(18.0f, fs * 0.50f);
    const float colH = std::max(50.0f, static_cast<float>(h) - 2.0f * margin);

    // 字体句柄按字号/族缓存，变化时重建。
    if (!g_host.active->verticalFont || g_host.active->verticalFontSize != g_cfg.font_size ||
        g_host.active->verticalFontFamily != g_cfg.font_name) {
        if (g_host.active->verticalFont) g_host.active->metrics->delete_font(g_host.active->verticalFont);
        litehtml::font_description fd;
        fd.family = g_cfg.font_name.empty() ? "sans-serif" : g_cfg.font_name;
        fd.size = fs;
        fd.weight = 400;
        litehtml::font_metrics fm{};
        g_host.active->verticalFont = g_host.active->metrics->create_font(fd, &fm);
        g_host.active->verticalFontSize = g_cfg.font_size;
        g_host.active->verticalFontFamily = g_cfg.font_name;
    }
    if (!g_host.active->verticalFont) return false;

    const std::u32string text = reading::decode_utf8(g_host.active->chapterPlain);
    VerticalSkiaMetrics provider(g_host.active->verticalFont);
    auto layout = reading::layout_vertical(text, colH, fs, g_cfg.line_height, 14.0f,
                                           static_cast<float>(w) - margin, true, &provider);
    g_host.active->verticalContentW = layout.width;
    const float maxX = std::max(0.0f, layout.width - static_cast<float>(w));
    g_host.active->verticalScrollX = std::clamp(g_host.active->verticalScrollX, 0.0f, maxX);

    const auto& tok = theme::current();
    // text_primary 为 ColorRGBA8（a,r,g,b 序，值域 0-255）；web_color 为 r,g,b,a 序。
    const litehtml::web_color ink(tok.text_primary.r, tok.text_primary.g,
                                  tok.text_primary.b, tok.text_primary.a);
    g_host.active->target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    for (const auto& col : layout.columns) {
        for (const auto& g : col.glyphs) {
            const std::string ch = e1_utf8_encode(g.cp);
            litehtml::position pos(g.x + g.dx - g_host.active->verticalScrollX,
                                   g.y + g.dy + margin, fs, fs);
            g_host.active->target->draw_text(g_host.active->verticalFont, ch.c_str(), ink, pos);
        }
    }
    return true;
}

}  // namespace ui_portable

