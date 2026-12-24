#include "HostInternal.h"
#include "DocGraveyard.h"
#include "FlowPlan.h"

#include "../Book/ImageBudget.h"   // S5：解码前尺寸预检（80MP 上限）
#include "../Engine/MathLayout.h"    // srmath::rewrite_mathjax_scripts
#include "../Core/Lang.h"             // 公式源码标识文案
#include "../Render/SdlFont.h"          // G10①：sdl_detail::lookup_font / fallback_face_cp（FreeType）

#include <algorithm>   // std::max / std::clamp
#include <cmath>   // 列轴滚动量对齐：std::fmod / std::floor / std::round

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
    // SIMP-29：视图偏好镜像完毕后再叠书本层——「本书使用自定义设置」若开着，
    // 用该书的覆盖值改写排版字段镜像并发布一次（文档/度量缓存随指纹失效）。
    reading_apply_book_layer();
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
    if (want && !g_host.autoScrollTimer->running()) g_host.autoScrollTimer->start(16);
    if (!want && g_host.autoScrollTimer->running()) g_host.autoScrollTimer->stop();
}

void autoscroll_note_interaction() {
    if (g_host.active->autoScroll.enabled())
        g_host.active->autoScroll.note_interaction(
            static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()));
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
        if (g_host.autoScrollTimer) g_host.autoScrollTimer->stop();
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
    const int64_t now = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    const double dt = s_lastMs > 0 ? (now - s_lastMs) / 1000.0 : 0.016;
    s_lastMs = now;
    const int vhPx = std::max(1, g_host.canvas->client_size().y);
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
    g_host.canvas->invalidate();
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
//
// **返回值可能超出 G 的合法域 [0, max_global]（max_global = total - viewport_h）**：
// scroll_y 的合法上限是章高（stream_anchor_max_y），末章附近 prefix(anchor)+scroll_y
// 可以大于 max_global。本函数**不**做域钳制，这是既有约定，消费方必须自己钳：
//   ① flow::plan() 内部 clamp_global（paint_flow_slices / flow_view_key）；
//   ② BookMetrics::visible_range() 内部 std::min(g, total)（窗口半径 / 页族铺帧 / spread 行）；
//   ③ 需要「合法 G」时用 nav_global_now()，它显式 clamp_global。
// 另：末章到底后继续向下滚不会出现「画面不动而 scroll_y 继续涨」的空转段
// （A 组 5 次滚轮 scroll_y 与像素均 0 变化，B 组首格立刻动；SIMP-22 2026-12-22 实测）。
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
    SegScope seg(g_segLayout);
    out_height = 0.0f;
    TabState* a = g_host.active;
    if (!a || !a->book || !a->container || spine < 0) return nullptr;
    const auto& sv = a->book->get_spine();
    if (spine >= static_cast<int>(sv.size())) return nullptr;
    std::string html = (a->book->is_paged() || a->book->is_fxl())
        ? a->book->get_content(sv[static_cast<size_t>(spine)].href).html
        : prepare_chapter_cached(a->book.get(), spine);
    if (html.empty()) return nullptr;
    // 页族/FXL 走原始 HTML（不经过文本预处理）：MathJax 脚本同样要降级为可见文本。
    if (a->book->is_paged() || a->book->is_fxl())
        html = srmath::rewrite_mathjax_scripts(html, lang::tr_or("math.tex_source", "TeX"));
    const int layoutW = a->container->layout_width();
    const std::string prevBase = a->container->resource_base();
    const std::string pageBase = a->book->content_base(sv[static_cast<size_t>(spine)].href);
    if (!pageBase.empty()) a->container->set_resource_base(pageBase);
    litehtml::document::ptr doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 },
        a->container.get(), litehtml::master_css,
        build_user_css(single_page_geometry_active()));
    disable_litehtml_selection(doc);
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
    if (resolve_scroll_mode() == ScrollMode::ChapterStream) {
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

// 窗口池保留区间：按「视口 + 上下各约 0.75 屏余量」覆盖到的 spine 区间计算，
// 不再固定保留 cur±r。单章 HTML 过 MB 时渲染高度可达数十万像素、DOM 常驻数百 MB，
// 固定半径会把 7~19 章同时压在内存里，顶爆物理内存触发系统换页。
void stream_keep_range(int& first, int& last)
{
    TabState* a = g_host.active;
    const int cur = a ? a->cur_spine : 0;
    first = last = cur;
    if (!a || !a->book) return;
    const int n = static_cast<int>(a->book->get_spine().size());
    if (n <= 0) return;
    const float vh = viewport_h_doc();
    if (book_metrics_active() && vh > 0.0f) {
        const double g = stream_global_y();
        const double bandStart = std::max(0.0, g - static_cast<double>(vh) * 0.75);
        const double bandSpan = static_cast<double>(vh) * 2.5;
        int f = -1, l = -1;
        a->bookMetrics.visible_range(bandStart, bandSpan, f, l);
        if (f >= 0 && l >= f) {
            first = std::min(first, f);
            last = std::max(last, l);
        }
    }
    first = std::clamp(first, 0, n - 1);
    last = std::clamp(last, 0, n - 1);
}

void stream_pool_trim(int protect)
{
    TabState* a = g_host.active;
    if (!a || a->contStream.empty()) return;
    int first = 0, last = 0;
    stream_keep_range(first, last);
    bool changed = false;
    for (auto it = a->contStream.begin(); it != a->contStream.end(); ) {
        if (it->first != protect && (it->first < first || it->first > last)) {
            DocGraveyard::instance().push(std::move(it->second));
            it = a->contStream.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) ++a->contStreamEpoch;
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
    slot.height = height;
    slot.layoutW = a->container ? a->container->layout_width() : 0;
    slot.book = a->book.get();
    auto oldIt = a->contStream.find(spine);
    if (oldIt != a->contStream.end()) {
        DocGraveyard::instance().push(std::move(oldIt->second));
        a->contStream.erase(oldIt);
    }
    a->contStream[spine] = std::move(slot);
    ++a->contStreamEpoch;
    // 实测回投：单元高进高度索引 → prefix 更新 → 全局坐标与绘制位置一致。
    // 跨页连续（SpreadStack）单元 = 行：spine 与文档高都不对应行单元，
    // 行高只由 paint_spread_stream / paint_doc_row_stream 实测回投。
    if (!spread_units_active()) metrics_record_measurement(spine, height);
    stream_pool_trim(spine);
}

void stream_install_doc(int spine, litehtml::document::ptr doc,
                        std::shared_ptr<PortableContainer> container, float height) {
    stream_pool_put(spine, std::move(doc), std::move(container), height);
}

// 需要的窗口半径：按高度索引估算视口跨越的章数（短章簇 → 半径自动变大）。
int stream_window_radius() {
    if (!book_metrics_active()) return 2;
    const float vh = viewport_h_doc();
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
    if (resolve_scroll_mode() != ScrollMode::ChapterStream) return;
    int first = 0, last = 0;
    stream_keep_range(first, last);
    stream_pool_trim();
    for (int s = first; s <= last; ++s) {
        if (s == a->cur_spine) continue;
        if (a->contStream.count(s)) continue;   // 池里已有
        prelayout_submit_spine(s, false);
    }
}

// 邻章文档到位后继续推进挂起的全局目标（章边界处不吞滚动输入）。
void stream_apply_pending() {
    TabState* a = g_host.active;
    if (!a) return;
    // 两种挂起都要续：全局目标（远距离）与章内余量（邻章未就绪时排队的小步）。
    if (a->contPendingG < 0.0 && a->contPendingScroll == 0.0) return;
    if (!stream_scroll_active()) {
        a->contPendingG = -1.0;
        a->contPendingScroll = 0.0;
        return;
    }
    continuous_scroll_stream(0.0f, false);
}

// 连续流统一绘制：flow::plan 的切片表是唯一几何来源。
//
// 锚点章与后续各章走同一份 y/clip，不再有「锚点画在 -scroll_y、其余章
// top = prefix(i) - g 再按 covered 夹取」两套算法；plan 保证相邻切片边界是
// 同一个 double 值，宿主按设备像素截断裁剪时恰好拼合（无空白带/重叠）。
// 未就绪单元留背景占位（不阻塞滚动），worker 回投后重绘补齐。
// 返回 false = 高度表未就绪/表为空/单页纵向偏移帧——调用方回退单文档绘制。
bool paint_flow_slices(int w, int h) {
    TabState* a = g_host.active;
    if (!a || !a->book || !a->target) return false;
    if (!stream_scroll_active() || !book_metrics_active()) return false;
    if (a->offset_y_doc != 0.0f) return false;   // 单页 contain 帧有纵偏移，不走流式计划
    const float zoom = std::max(0.25f, a->zoom);
    // 视口高取本次绘制的画布高（文档系）：条带复用烘焙时 h 是条带高而非窗口高。
    const double vh = std::max(1.0, static_cast<double>(h) / static_cast<double>(zoom));
    const flow::Plan viewport_plan = flow::plan(a->bookMetrics, stream_global_y(), vh);
    if (viewport_plan.slices.empty()) return false;
    const float colW = a->container
        ? static_cast<float>(std::max(1, a->container->layout_width()))
        : std::max(1.0f, static_cast<float>(w) / zoom);
    const float clipW = static_cast<float>(w) / zoom;
    // 切片的绘制偏移与裁剪带必须落在同一设备行网格：相邻两章的公共边界只有
    // 在设备行上对齐，才不会出现 1 设备行的缝/叠（章高多为非整数像素）。
    const double device = static_cast<double>(host_device_scale());
    auto snap_rows = [device](double value) {
        if (!(device > 0.0)) return value;
        return std::round(value * device) / device;
    };
    litehtml::border_radiuses noRadii;
    bool painted = false;
    for (const flow::Slice& slice : viewport_plan.slices) {
        const double band_top = snap_rows(slice.clip_top);
        const double band_bottom = snap_rows(slice.clip_top + slice.clip_height);
        const double band_height = band_bottom - band_top;
        if (!(band_height > 0.0)) continue;   // 量化后退化为零设备行：无可见内容
        const double draw_y = snap_rows(slice.top);
        float height = 0.0f;
        litehtml::document* doc = stream_unit_doc(slice.unit, height);
        if (!doc) continue;   // 未就绪：留背景占位
        ensure_doc_target(doc);
        a->target->set_transform_scale(a->zoom, a->zoom, 0.0f, 0.0f);
        litehtml::position clip{ 0.0f, static_cast<float>(band_top), clipW,
                                 static_cast<float>(band_height) };
        // 版心硬裁剪（与主绘制同口径）：超出版心的宽元素不越入留白/邻章。
        litehtml::position colClip{ a->offset_x_doc, static_cast<float>(band_top),
                                    colW, static_cast<float>(band_height) };
        a->target->push_clip(colClip, noRadii);
        doc->draw(0, a->offset_x_doc, static_cast<float>(draw_y), &clip);
        a->target->pop_clip();
        painted = true;
    }

    return painted;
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
    // 文本书：相邻章与当前章走同一条预处理（Math/SVG/media/连续样式），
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
    disable_litehtml_selection(g_host.active->contNextDoc);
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
    disable_litehtml_selection(g_host.active->contPrevDoc);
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
            if (!docs[i] || sl.width <= 0.0f || sl.height <= 0.0f) continue;
            const float scale = std::min(sl.width / dw[i], sl.height / dh[i]);
            if (scale <= 0.0f) continue;
            const float dx = sl.x + (sl.width - dw[i] * scale) * 0.5f;
            const float dy = top + sl.y + (sl.height - dh[i] * scale) * 0.5f;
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
        // S5：解码前按头部声明尺寸预检（不分配像素内存），超大图直接降级为「本页不画」，
        // 不再把 48MP 以上、或声明数万像素见方的畸形图直接推进解码分配。
        const bookutil::ImageHeader hdr =
            bookutil::probe_image_header(bytes.data(), bytes.size());
        if (!hdr.ok) {
            plat::debug_log("[comic] page " + std::to_string(page0 + 1) +
                            " skipped: " + hdr.reason +
                            " (" + std::to_string(hdr.width) + "x" +
                            std::to_string(hdr.height) + ")");
            g_host.active->spreadCachePage[slot] = page0;
            return false;
        }
        unsigned char* px = stbi_load_from_memory(
            bytes.data(), static_cast<int>(bytes.size()), &iw, &ih, nullptr, 4);
        if (!px || iw <= 0 || ih <= 0) {
            if (px) stbi_image_free(px);
            g_host.active->spreadCachePage[slot] = page0;
            return false;
        }
        // S5：落缓存这一段会分配 iw*ih*4 字节，内存紧张时 bad_alloc。
        // 以前没人接 → 直接 terminate；现在统一走 copy_decoded_pixels：失败即降级为
        // 「本页不画」，并把原因记进 bookutil 的拒绝槽（可观测，不是静默吞掉）。
        if (!bookutil::copy_decoded_pixels(px, iw, ih, g_host.active->spreadCacheRgba[slot])) {
            stbi_image_free(px);
            plat::debug_log("[comic] page " + std::to_string(page0 + 1) +
                            " not cached: image budget reject=" +
                            std::to_string(static_cast<int>(bookutil::last_image_reject())) +
                            " (" + std::to_string(iw) + "x" + std::to_string(ih) + ")");
            g_host.active->spreadCachePage[slot] = page0;
            return false;
        }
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
            s.x, s.y, s.width, s.height, g_host.active->spreadCacheRgba[i].data(),
            static_cast<std::size_t>(g_host.active->spreadCacheW[i]) * 4,
            g_host.active->spreadCacheH[i], render::ScaleContext::SpreadSlot);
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

// 方案 A：流式书连续模式恒单栏（ChapterStream），双页布局单选在该状态下
// 静默无效——菜单层据此置灰。判定与 reading_flow_spread_active 的连续提前
// 返回同源：连续开启且是流式书（非图像分页、非 FXL）。
bool reading_flow_continuous_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    if (!continuous_active()) return false;
    return g_host.active->book && !g_host.active->homeActive &&
           !g_host.active->book->is_paged() && !g_host.active->book->is_fxl();
}

// 两等宽槽几何（RTL 时先读位在右）：版心宽只取 document_width（与窗口解耦），
// 两栏（colW*2+10）整组在视口水平居中；窄窗贴左、右侧裁剪。
static void e1_flow_slots(int w, int h, bool rtl,
                          float& slotW, float& slotH,
                          float& x0, float& x1, float& y0) {
    const int docW = std::max(200, g_cfg.document_width);
    const int colW = std::max(1, (docW - 10) / 2);
    const float gap = 10.0f;
    const float totalW = static_cast<float>(colW) * 2.0f + gap;
    const float left = std::max(0.0f, (static_cast<float>(w) - totalW) * 0.5f);
    slotW = static_cast<float>(colW);
    slotH = std::max(1.0f, static_cast<float>(h) - 20.0f);
    y0 = 10.0f;
    if (rtl) { x0 = left + slotW + gap; x1 = left; }
    else { x0 = left; x1 = left + slotW + gap; }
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
    // 先读位槽显示 [scroll_y, scroll_y+slotH]，次位槽显示紧随的下一纵切片；
    // 两次调用复用同一 litehtml 文档与生产 doc->draw 原语，仅平移/裁剪不同。
    for (int i = 0; i < 2; ++i) {
        const float slotX = (i == 0) ? x0 : x1;
        const float sliceY = g_host.active->scroll_y + static_cast<float>(i) * slotH;
        // litehtml 的 clip 与 draw 平移同处屏幕坐标（bounds+(x,y) 与 clip 相交剔除）：
        // 必须给槽位屏幕矩形，否则 x 以 0 起仅覆盖左槽左缘、右槽 x1>colW 整槽被剔。
        litehtml::position clip{slotX, y0, slotW, slotH};
        // 槽位裁剪下推到画布：doc->draw 的 clip 仅作为 litehtml 元素相交提示，不会
        // 形成 Skia 画布裁剪；未收窄的溢出元素（宽表/pre/裸图）会越入中缝或邻槽。
        // 这里按槽位矩形 push_clip，两栏各自不越界；纵向切片仍由上面的 clip 控制。
        litehtml::position slotRect{slotX, y0, slotW, slotH};
        const litehtml::border_radiuses noRadius;
        g_host.active->target->push_clip(slotRect, noRadius);
        ensure_doc_target(g_host.active->doc.get());
        g_host.active->doc->draw(0, slotX, y0 - sliceY, &clip);
        g_host.active->target->pop_clip();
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
        disable_litehtml_selection(g_host.active->fxlDocOther);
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
        const float scale = std::min(s.width / pw, s.height / ph);
        if (scale <= 0.0f) continue;
        const float dw = pw * scale, dh = ph * scale;
        const float dx = s.x + (s.width - dw) * 0.5f;
        const float dy = s.y + (s.height - dh) * 0.5f;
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
    const int w = std::max(1, g_host.canvas->client_size().x);
    const int h = std::max(1, g_host.canvas->client_size().y);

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
            const float scale = std::min(s.width / pw, s.height / ph);
            if (scale <= 0.0f) continue;
            const float dx = s.x + (s.width - pw * scale) * 0.5f;
            const float dy = s.y + (s.height - ph * scale) * 0.5f;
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
           !g_host.active->book->is_paged() && !g_host.active->book->is_fxl() &&
           !g_host.active->chapterHasGraphics;
}

// 竖排版心宽（一个「页」的列向可见宽度）：视口宽减两侧版心边距，与横排同一份口径
//（横排版心 = container 的 layout_width，offset_x_doc 正是把它的两侧留白算出来的）。
// 用 container 的 layout_width 会在放大后偏大：那时 offset_x_doc 已为 0、
// 版心要按视口宽重排，写死 layout_width 会让右侧若干列被推到画布外。
// 列布局与翻页步进都从这里取，不各算一份。
float vertical_page_width() {
    return std::max(50.0f, viewport_w_doc() - 2.0f * g_host.active->offset_x_doc);
}

// 列轴可滚范围：内容总宽减去一页可见宽。绘制侧钳制与滚动侧钳制共用这一处，
// 否则「滚到底」与「渲染允许的范围」会错开一页里的一截。
float vertical_max_scroll(float content_w, float page_w) {
    return std::max(0.0f, content_w - page_w);
}

// 竖排列间距 = 行距留出的那部分：列内字进恒为 1 em，行距（line_height）决定的是
// **列距**（列与列之间的推进），所以 gap = 字号 × (行距 − 1)。1.5 时就是 0.5 em。
// 旧实现写死 14 px，与字号/行距都不联动，列距恒 = 1.875 em（与浏览器 1.5 em 不符）。
float vertical_col_gap() {
    const float fs = static_cast<float>(g_cfg.font_size);
    return fs * (std::max(1.0f, g_cfg.line_height) - 1.0f);
}

// 列距（相邻两列的步进）= 列宽（字号）+ 列间距，与 layout_vertical 里
// `colW + colGap` 同一口径。列布局与翻页步进都从这里取（单一口径）。
float vertical_pitch() {
    return static_cast<float>(g_cfg.font_size) + vertical_col_gap();
}

// 一页能放下的**整列数**。页宽必须是列距的整数倍：那样每页的左右边界都落在列间隙里，
// 翻页时不会在页缘切出半截字（804 窗口、600 版心、30 列距 = 20 整列）。
// 不足一列的余量（< 列距）留在右侧留白，不参与排版。
int vertical_page_columns(float page_w) {
    const float pitch = vertical_pitch();
    if (!(pitch > 0.5f)) return 1;
    return std::max(1, static_cast<int>(std::floor(page_w / pitch)));
}

// 列轴合成偏移 = 页原点（整页步进）+ 连续平移残差。绘制、命中、探针都从这里取，
// 避免「绘制用一份、命中用另一份」。
float vertical_offset_x() {
    return g_host.active->verticalScrollX + g_host.active->verticalPanX;
}

// 列轴连续平移：只动 verticalPanX，页原点保持整页步进。
// 平移是连续量（可以停在半列），翻页时由 vertical_scroll_by 把残差吸收掉，
// 所以「平移后按 PgDn」仍然落在整列上。两端钳在 [0, maxX]：到顶/到底不露空白。
void vertical_pan_by(float phys_px) {
    if (!g_host.canvas || phys_px == 0.0f) return;
    const float page_w = static_cast<float>(vertical_page_columns(vertical_page_width())) *
                         vertical_pitch();
    if (!(page_w > 0.5f)) return;
    const float max_x = vertical_max_scroll(g_host.active->verticalContentW, page_w);
    const float zoom = std::max(0.25f, g_host.active->zoom);
    // 方向与横排 pan_x_by 同语义：physPx > 0 = 内容右移（中键向右拖 = 内容跟着右移）。
    // 绘制口径 屏幕X = zoom*(docX + 列轴偏移 + offsetX)，所以内容右移 = 列轴偏移增大。
    const float next = std::clamp(vertical_offset_x() + phys_px / zoom, 0.0f, max_x);
    if (next == vertical_offset_x()) return;
    // 归一化：页原点保持整页步进的整数倍，余量进平移残差（< 一页）。
    const int pages = static_cast<int>(std::floor(next / page_w));
    g_host.active->verticalScrollX = std::min(static_cast<float>(pages) * page_w, max_x);
    g_host.active->verticalPanX = next - g_host.active->verticalScrollX;
    invalidate_base_frame();
    g_host.canvas->invalidate();
}

// 竖排总页数：一页 = pageCols 个整列，总页数 = 列数 / 页列数 向上取整。
// 与绘制同源（列数来自同一份 layout，页列数来自 vertical_page_columns）。
int vertical_page_count() {
    if (!g_host.active->verticalLayoutValid) return 1;
    const int page_cols = vertical_page_columns(vertical_page_width());
    const int cols = static_cast<int>(g_host.active->verticalLayout.columns.size());
    if (cols <= 0 || page_cols <= 0) return 1;
    return (cols + page_cols - 1) / page_cols;
}

// 竖排当前页索引（0 基）：页原点按页宽步进，所以 scroll / pageW 就是页号。
// 末页 scroll 钳在 maxX（未必是页宽整数倍），四舍五入正好落在最后一页。
int vertical_page_index() {
    const float page_w = static_cast<float>(vertical_page_columns(vertical_page_width())) *
                         vertical_pitch();
    if (!(page_w > 0.5f)) return 0;
    const int index = static_cast<int>(std::lround(vertical_offset_x() / page_w));
    return std::clamp(index, 0, vertical_page_count() - 1);
}

// 整页翻动：章内走一页版心宽；到章末/章首再衔接相邻 spine（与横排 page_delta 同语义）。
// 只让列组滚动而不换章时，竖排会永远停在第一章（列尽头之后没有任何可达路径）。
void vertical_page_turn(int delta) {
    if (delta == 0 || !g_host.active->book) return;
    const float pageW = static_cast<float>(vertical_page_columns(vertical_page_width())) *
                        vertical_pitch();
    const float maxX = vertical_max_scroll(g_host.active->verticalContentW, pageW);
    const bool at_end = vertical_offset_x() >= maxX - 0.5f;
    const bool at_start = vertical_offset_x() <= 0.5f;
    if ((delta > 0 && !at_end) || (delta < 0 && !at_start)) {
        vertical_scroll_by(delta * pageW);
        return;
    }
    const int count = static_cast<int>(g_host.active->book->get_spine().size());
    if (count <= 0) return;
    const int target = std::clamp(g_host.active->cur_spine + (delta > 0 ? 1 : -1), 0, count - 1);
    if (target == g_host.active->cur_spine) return;   // 全书首/末页：原地不动
    g_host.active->cur_spine = target;
    g_host.active->verticalScrollX = 0.0f;
    g_host.active->verticalPanX = 0.0f;
    g_host.active->scroll_y = 0.0f;
    g_host.active->verticalLandEnd = delta < 0;       // 回退进上一章的末页
    g_host.active->verticalLayoutValid = false;       // 旧章几何作废，等本帧重排
    render_current_chapter();
    invalidate_base_frame();
    if (g_host.canvas) g_host.canvas->invalidate();
    sync_nav();
}

// dx 正 = 向前（文字流向：下一个版心宽的列组）；滚动量从 0（本章第一组列）递增。
void vertical_scroll_by(float dx) {
    if (!g_host.canvas) return;
    invalidate_base_frame();   // P1：竖排横向滚动 → 基帧重建
    const float page_w = static_cast<float>(vertical_page_columns(vertical_page_width())) *
                         vertical_pitch();
    const float maxX = vertical_max_scroll(g_host.active->verticalContentW, page_w);
    const float before = vertical_offset_x();
    // 从合成偏移起步：连续平移的残差在这里被吸收，页原点回到页宽整数倍，
    // 所以「平移后按 PgDn」仍然整列进出（= Captain 口径：平移连续、翻页落整列）。
    float next = std::clamp(before + dx, 0.0f, maxX);
    if (page_w > 0.5f) {
        const float snapped = (next >= maxX - 0.5f) ? maxX
                                                    : std::floor(next / page_w + 0.5f) * page_w;
        next = std::clamp(snapped, 0.0f, maxX);
    }
    if (next == before) return;   // 边界：不重绘、不留无效失效
    g_host.active->verticalScrollX = next;
    g_host.active->verticalPanX = 0.0f;
    g_host.canvas->invalidate();
}

// G10①：FreeType bounds 竖排度量提供者（宿主侧接线；布局层纯函数不依赖渲染后端）。
// 按字形实际 ink bounds 在 em 框内纵向居中；句柄无效走 0.10em 回退。
struct VerticalSdlMetrics : public reading::IVerticalMetrics {
    litehtml::uint_ptr hf = 0;
    explicit VerticalSdlMetrics(litehtml::uint_ptr hFont) : hf(hFont) {}

    reading::VerticalFormResult vertical_glyph_form(uint32_t cp, float font_size) const override {
        const auto rec = render::sdl_detail::lookup_font(hf);
        if (!rec || !rec->base) return reading::VerticalFormResult{};
        return render::sdl_detail::resolve_vertical_glyph_form(*rec, cp);
    }

    reading::VerticalPunctMetrics vertical_metrics(uint32_t cp, float font_size) const override {
        reading::VerticalPunctMetrics out;
        const auto rec = render::sdl_detail::lookup_font(hf);
        if (!rec || !rec->base) { obs::crumb("vertmetrics", "lookup_font null"); out.center_y_em = 0.10f; return out; }
        // 字面必须与**绘制**同一条链取：绘制侧走 FontLibrary::covering_face
        //（base → css_chain → fontconfig 回退），这里曾经自己拼一遍 base→css_chain→
        // fallback_face_cp，两边的选择可以不同，度量就落到了没有该码点的字面上。
        FT_Face face = render::sdl_detail::font_library().covering_face(*rec, cp);
        if (!face) face = rec->base;
        const float em = rec->size > 0.0f ? rec->size : font_size;
        // 度量与字形 ink 都在本线程字面上取，无需外部持 ft_mutex（S3）。
        float ascent = em * 0.8f, descent = em * 0.2f;
        render::sdl_detail::face_line_metrics(face, em, &ascent, &descent);
        descent = -descent;
        const FT_UInt gid = render::sdl_detail::char_index(face, cp);
        float inkH = 0.0f, bearingY = 0.0f;
        if (!render::sdl_detail::glyph_ink_metrics(face, gid, em, &inkH, &bearingY))
            { out.center_y_em = 0.10f; return out; }
        // CJK 句读：JLReq 3.1.6 要求落在**字框右上**（浏览器实测墨迹中心约
        // (0.75, 0.22)）。字体里这些墨迹原生画在字身左下，只做「垂直居中」会贴在
        // 列的下半部（实测 cx≈0.44 / cy≈0.42，判据 x≥0.55、y≤0.45 不通过）。
        // 这里按 ink 四边反解出位移：把墨迹中心放到 (0.75, 0.22) em 处。
        if (reading::is_cjk_punctuation(cp)) {
            float inkLeft = 0.0f, inkTopBox = 0.0f, inkRight = 0.0f, inkBottom = 0.0f;
            if (!render::sdl_detail::glyph_ink_box(face, gid, em, &inkLeft, &inkTopBox,
                                                  &inkRight, &inkBottom)) {
                out.center_y_em = 0.10f;
                return out;
            }
            const float targetX = em * 0.75f;
            const float targetY = em * 0.22f;
            // 基线高度必须取**绘制所用字面**（rec->base）的 ascent：墨迹可能来自回退面
            // （YaHei asc=1.06em），而字框里的基线位置由主字面决定（MingLiU asc≈0.81em）。
            // 两边混用会整体差 0.25em 左右——实测句读因此落在字框中线而不是右上。
            float drawAsc = em * 0.8f, drawDesc = em * 0.2f;
            render::sdl_detail::face_line_metrics(rec->base, em, &drawAsc, &drawDesc);
            const float inkCenterX = (inkLeft + inkRight) * 0.5f;
            const float inkCenterY = drawAsc + (inkTopBox + inkBottom) * 0.5f;
            out.side_em = (targetX - inkCenterX) / em;
            out.center_y_em = (targetY - inkCenterY) / em;
            out.advance_em = 1.0f;
            return out;
        }
        const float inkTop = -bearingY; // 基线上方为负
        const float boxH = ascent + descent;
        const float centeredTop = -ascent + (boxH - inkH) * 0.5f;
        out.center_y_em = (centeredTop - inkTop) / em;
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

    // 竖排正文只有中文：族直接取「中文字体」档位（与横排 CSS 家族串同源），
    // 未设置时才退回西文族/sans-serif。缓存键必须用这个**实际族名**——用 font_name
    // 当键会让「切换中文字体」不重建字面，设置看起来没生效。
    const std::string vertFamily = !g_cfg.cjk_font_name.empty()
                                       ? g_cfg.cjk_font_name
                                       : (g_cfg.font_name.empty() ? "sans-serif"
                                                                  : g_cfg.font_name);
    // 字体句柄按字号/族缓存，变化时重建。
    if (!g_host.active->verticalFont || g_host.active->verticalFontSize != g_cfg.font_size ||
        g_host.active->verticalFontFamily != vertFamily) {
        if (g_host.active->verticalFont) g_host.active->metrics->delete_font(g_host.active->verticalFont);
        litehtml::font_description fd;
        fd.family = vertFamily;
        fd.size = fs;
        fd.weight = 400;
        litehtml::font_metrics fm{};
        g_host.active->verticalFont = g_host.active->metrics->create_font(fd, &fm);
        g_host.active->verticalFontSize = g_cfg.font_size;
        g_host.active->verticalFontFamily = vertFamily;
    }
    if (!g_host.active->verticalFont) return false;

    // 源字节偏移与码点一起解出来：命中/选区/查找都靠 glyph.source_offset 回查正文，
    // 少了它三者只能各自估「第几列第几字」，必然与绘制漂移。
    std::u32string text;
    std::vector<std::size_t> source_offsets;
    reading::decode_utf8_offsets(g_host.active->chapterPlain, text, source_offsets);
    VerticalSdlMetrics provider(g_host.active->verticalFont);
    // 列布局的坐标原点 = 版心右边缘（origin_right_x），不是画布右边缘。
    // 绘制/命中把 doc→屏幕 的换算写成「+ offset_x_doc」，版心因此已经右移了一个边距；
    // 若这里仍按画布宽（w - margin）排，整页会再向右溢出 offset_x_doc，
    // 真机表现是每一章开头约 3 列被推到窗口外看不见（2026-12-21 实测：列 0 落在 client x=880，
    // 而窗口只有 804 宽，可见的最右列实际是第 3 列）。
    // 页宽必须整列：origin_right_x 用之，裁剪盒与翻页步长也用它。
    const float pageW = static_cast<float>(vertical_page_columns(vertical_page_width())) *
                        vertical_pitch();
    auto layout = reading::layout_vertical(text, colH, fs, g_cfg.line_height, vertical_col_gap(),
                                           pageW, true, &provider, &source_offsets);
    g_host.active->verticalContentW = layout.width;

    // 几何落库：命中 / 选区 / 查找都用这一份，不另建列网格（同一度量单一来源）。
    // 落库后再钳滚动量：上限要按落库后的 layout.width 算（两者必须同一份）。
    g_host.active->verticalMargin = margin;
    g_host.active->verticalLayout = std::move(layout);
    g_host.active->verticalLayoutValid = true;
    const reading::VerticalLayout& cached = g_host.active->verticalLayout;

    // 滚动上限与 vertical_scroll_by 共用 vertical_max_scroll（单一来源）：
    // 两处各写一份时，「滚到底」与「绘制允许的范围」必然错开一截。
    const float maxX = vertical_max_scroll(cached.width, pageW);
    if (g_host.active->verticalLandEnd) {   // 回退跨章：本章末页（列尾）
        g_host.active->verticalScrollX = maxX;
        g_host.active->verticalPanX = 0.0f;
        g_host.active->verticalLandEnd = false;
    }
    g_host.active->verticalScrollX = std::clamp(g_host.active->verticalScrollX, 0.0f, maxX);
    // 缩放/换章后内容宽变了，平移残差可能越界；按 [0, maxX] 统一钳一次，
    // 绘制、裁剪、命中此后都只认 vertical_offset_x()（单一来源）。
    g_host.active->verticalPanX =
        std::clamp(g_host.active->verticalPanX, -g_host.active->verticalScrollX,
                   maxX - g_host.active->verticalScrollX);
    const float effX = vertical_offset_x();

    const auto& tok = theme::current();
    // text_primary 为 ColorRGBA8（a,r,g,b 序，值域 0-255）；web_color 为 r,g,b,a 序。
    const litehtml::web_color ink(tok.text_primary.r, tok.text_primary.g,
                                  tok.text_primary.b, tok.text_primary.a);
    // 缩放与滚动交给后端变换，口径必须与 sel::ViewMapping(Vertical) 逐项一致：
    //   屏幕X = zoom*(docX + scrollX + offsetX)  →  sx=zoom, ox = −(scrollX + offsetX)
    //   屏幕Y = zoom*(docY + offsetY)            →  sy=zoom, oy = −offsetY
    // 后端换算见 SdlRenderTarget::set_transform_scale 调用点：设备像素 = (doc − ox) * zoom * raster，
    // 所以 ox 取负值才是「把 doc 往右加」。
    const float zoom = std::max(0.05f, g_host.active->zoom);
    g_host.active->target->set_transform_scale(
        zoom, zoom,
        -(effX + g_host.active->offset_x_doc),
        -g_host.active->offset_y_doc);
    // 版心硬裁剪（与横排 paint_flow_slices 同口径）：列的 doc 坐标铺满整章，
    // 不裁的话左侧列会画进左右留白里（真机 2026-12-21：804 宽窗口里版心 600，
    // 左侧留白 102 px 被下一列的 4 列字填满）。裁到版心 + 滚动量对齐到列格之后，
    // 切口正好落在两列之间的列间隙，不会切出半截字。
    // 裁剪矩形在**文档坐标**里表达（后端按当前变换换算），x 随滚动量平移，
    // 屏幕上固定不动：client [offset, offset+pageW] ⇔ doc [−scroll, pageW−scroll]。
    litehtml::border_radiuses noRadii;
    litehtml::position contentClip{
        -effX, -10000.0f,
        pageW, 20000.0f };   // y 不限制：列高由 layout 自己保证，纵向裁剪会在放大时啃掉悬挂标点
    g_host.active->target->push_clip(contentClip, noRadii);
    // 只画落在版心内的列：draw_text 里有一条「负 text-indent 放宽左裁剪」的规则
    // （`if (srTextLeft < clip.x0) clip.x0 = srTextLeft`），它会让左边界裁剪对逐字形失效，
    // 所以列级过滤必须在自己这一层做。列格已按列距整数倍对齐（整列数一页），
    // 边界只会落在列间隙，跳过整列不丢字——其余列由滚动露出。
    const float view_left_doc = -effX;
    const float view_right_doc = pageW - effX;
    int formVert = 0, formFe = 0, formRot = 0, formUpright = 0;
    std::string uprightSamples;
    for (const auto& col : cached.columns) {
        // 字形盒 = [col.x, col.x + fs]（draw_text 的 pos.x 是左缘、宽度 = 字号）。
        if (col.x + fs <= view_left_doc || col.x >= view_right_doc) continue;
        for (const auto& g : col.glyphs) {
            litehtml::position pos(g.x + g.dx, g.y + g.dy + margin, fs, fs);
            if (g.form != 0) {
                g_host.active->target->draw_text_vertical(g_host.active->verticalFont, g.cp,
                                                          g.gid, g.form, ink, pos);
            } else {
                const std::string ch = e1_utf8_encode(g.cp);
                g_host.active->target->draw_text(g_host.active->verticalFont, ch.c_str(), ink, pos);
            }
            if (g.form == 1) ++formVert;
            else if (g.form == 2) ++formFe;
            else if (g.form == 3) ++formRot;
            else if (reading::is_cjk_punctuation(g.cp)) {
                ++formUpright;
                if (uprightSamples.size() < 40) {
                    char hx[16];
                    std::snprintf(hx, sizeof(hx), "U+%04X,", static_cast<unsigned>(g.cp));
                    uprightSamples += hx;
                }
            }
        }
    }
    // 三回退留痕：实际走了哪一档（upright=字体三档都缺、保留直立兜底的标点数）。
    {
        static thread_local int lastV = -1, lastF = -1, lastR = -1, lastU = -1;
        if (formVert != lastV || formFe != lastF || formRot != lastR || formUpright != lastU) {
            lastV = formVert; lastF = formFe; lastR = formRot; lastU = formUpright;
            obs::crumb("vertpunct", "vert=" + std::to_string(formVert) + " fe=" +
                       std::to_string(formFe) + " rot=" + std::to_string(formRot) +
                       " upright=" + std::to_string(formUpright) + " fam=[" + vertFamily +
                       "] cp=" + uprightSamples);
        }
    }
    g_host.active->target->pop_clip();
    g_host.active->target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    return true;
}

}  // namespace ui_portable
