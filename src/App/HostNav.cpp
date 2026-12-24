// SIMP-39 阶段四：从 HostContract.cpp 整族搬出的导航/跳转块（handoff §9 的 F 块，15 个函数）。
// 纯搬移：函数体逐字未改，只改了两处链接可见性——
//   1) 原文件级 static 计数器 g_refine* 提升为 ui_portable 作用域（HostInternal.height 里 extern），
//      因为校验统计出口 pl_jump_refine_stats() 仍在 HostContract.cpp；
//   2) text_prefetch_neighbors() 仍定义在 HostContract.cpp（该文件 1346 行也在用），此处按 extern 调用。
#include "HostInternal.h"
#include "DocGraveyard.h"
#include "FlowPlan.h"   // 全局坐标换算（flow::clamp_global / global_at / ratio_of / max_global）

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ui_portable {

// 本文件内的前向声明（原 HostContract.cpp 中的同名声明随族搬来）
void sync_nav();
static double jump_desired_global();

// ---- moved from wx_portable_host.cpp line 4684 ----
void sync_vscroll()
{
    if (!g_host.vscroll || !g_host.canvas) return;
    // §5.6：连续/分页滑块/范围统一 vh_doc=h/zoom（文档 px）。
    const float vh = viewport_h_doc();
    const int thumb = std::max(1, static_cast<int>(vh));
    // 阶段 2：流式连续阅读——滑块 = 全书虚拟总高（BookMetrics），位置 =
    // prefix(cur) + scroll_y。实测/重估只改 total，不移动当前可视内容。
    if (book_metrics_active()) {
        // S5：位置与范围只从单一出口取（与状态栏百分比、进度线同源），
        // 不再在这里自己拼 prefix+scroll_y / total-vh。
        ensure_book_metrics();
        const double total = std::max(1.0, g_host.active->bookMetrics.total());
        const int pos = static_cast<int>(std::llround(nav_global_now()));
        const int range = std::max(thumb, static_cast<int>(total));
        g_host.vscroll->SetScrollbar(pos, thumb, range, thumb);
        // 章节分隔刻度：只在章数/总高/轨道高变化时重算（滚动帧不重新分配 ——
        // 1200 章的书每帧建一次 vector 会把这条 1px 刻度的成本抬到可见）。
        static int lastUnits = -1;
        static int lastTotal = -1;
        static int lastTrack = -1;
        const int units = g_host.active->bookMetrics.count();
        const int trackPx = g_host.vscroll->client_size().y;
        const int totalRounded = static_cast<int>(std::llround(total));
        if (units != lastUnits || totalRounded != lastTotal || trackPx != lastTrack) {
            lastUnits = units;
            lastTotal = totalRounded;
            lastTrack = trackPx;
            std::vector<double> prefixes;
            prefixes.reserve(static_cast<std::size_t>(std::max(0, units)));
            for (int i = 0; i < units; ++i)
                prefixes.push_back(g_host.active->bookMetrics.prefix(i));
            g_host.vscroll->SetChapterMarks(
                scrollmarks::chapter_marks(prefixes, total, trackPx, 3));
        }
        return;
    }
    // 真机滚轮零响应根因：Single+Continuous 页族书的 scroll_y 是跨页滑动窗口，
    // 而此处旧口径把它钳回章内 [0, doc_h-vh]——每次滚轮 dy 都被 sync_nav 吃掉，
    // 既到不了晋升阈值（scroll_y>=doc_h），页码/进度也恒停 1/436 · 0%。
    // 与 update_viewport_geometry / render_current_chapter 出口统一 band_max_scroll。
    const bool contStack = cont_band_active();
    const float nextH = contStack ? cont_next_height() : 0.0f;
    const float maxY = reading::cont::band_max_scroll(g_host.active->doc_h, nextH, vh, contStack);
    const int total = std::max(0, static_cast<int>(maxY));
    // D1：视口红高变化后按当前范围重钳制，避免残留越界 scroll_y。
    g_host.active->scroll_y = std::clamp(g_host.active->scroll_y, 0.0f, maxY);
    const int pos = std::clamp(static_cast<int>(g_host.active->scroll_y), 0, total);
    // D3-c：SetScrollbar 的 range 语义 = 含末屏视口的内容总高：thumb 占比 = vh/doc_h
    // 真实反映内容高度，拖到底 pos = range - thumb = doc_h - vh 恰为章底。连续页带
    // 同步扩展到"当前页+相邻下一页"总高，否则滑块轨道短于可滚跨度，拖不到下一页。
    const float stackH = contStack ? std::max(1.0f, g_host.active->doc_h) + std::max(0.0f, nextH)
                                   : g_host.active->doc_h;
    const int range = std::max(thumb, static_cast<int>(stackH));
    g_host.vscroll->SetScrollbar(pos, thumb, range, thumb);
}

void update_viewport_geometry() {
    if (!g_host.canvas) return;
    invalidate_base_frame();   // P1：缩放 / resize / 居中偏移变化 → 基帧重建
    // SIMP-22：适配交给视图。
    //   Paged：Single + Paged 重算整页 contain 适配，保证缩放/resize 不露出相邻页；
    //   FXL  ：fit 未接管时重算整页适配（需重建文档）并接管后续；用户接管倍率后
    //          缩放是纯视图变换（D2 同口径），不重建文档；
    //   Flow ：版心宽只依赖窗口宽，视口高变化不改版式。
    if (active_view().fit_viewport()) return;
    if (g_host.active->book) {
        const int layout_w = g_host.active->container ? g_host.active->container->layout_width() : 1;
        const float avail_w = viewport_w_doc();
        g_host.active->offset_x_doc = avail_w > static_cast<float>(layout_w)
                                  ? (avail_w - layout_w) * 0.5f : 0.0f;
    }
    const float vh = pg_is_paged()
        ? static_cast<float>(std::max(1, g_host.canvas->client_size().y))
        : viewport_h_doc();
    // 分页设计 B：连续页带的 scroll_y 跨页滑动，上限含相邻下一页高度；
    // 与 sync_vscroll / render_current_chapter 出口共用 band_max_scroll 口径。
    // P1b 连续流式：scroll_y 是锚点章内偏移，上限取锚点章高。
    const bool contStack = cont_band_active();
    const float maxY = stream_scroll_active()
        ? stream_anchor_max_y()
        : reading::cont::band_max_scroll(
            g_host.active->doc_h, contStack ? cont_next_height() : 0.0f, vh, contStack);
    g_host.active->scroll_y = std::clamp(g_host.active->scroll_y, 0.0f, maxY);
    g_host.canvas->invalidate();
    sync_nav();
}

// ---- moved from wx_portable_host.cpp line 4694 ----
void sync_nav()
{
    if (!g_host.active->book || g_host.active->homeActive) {
        if (g_host.vscroll) g_host.vscroll->SetScrollbar(0, 1, 0, 1);
        if (g_host.toc) g_host.toc->ClearSelection();
        update_status_context();
        return;
    }
    sync_vscroll();
    // 目录回写当前章选中 + 滚到可见位置（程序化选择不触发 OnActivate，无回环）。
    // 章内锚点优先：同 spine 多小节时按视口位置选当前 §N，而非固定取首/末项。
    if (g_host.toc && g_host.active->cur_spine >= 0) {
        int hi = toc_item_for_viewport();
        if (hi < 0)
            hi = toc_model::first_for_spine(g_host.toc->GetModel(),
                                            g_host.active->cur_spine);
        // 三态拆分（用户选择 / 跟随阅读位置 / 无选择）：跟随阅读位置这条只在
        // **目标真的变化**时写入，否则每帧滚动都会重写一次 m_sel（旧口径 60 帧 60 次）。
        if (hi >= 0 && hi != g_host.toc->SelectedNode())
            g_host.toc->SetSelectedNode(hi, true);
    }
    update_status_context();
}

// ============================================================
// 连续模式（page_mode==0）跨章衔接
// 背景：旧链路 render_current_chapter 每次只排当前章，scroll_by 把 scroll_y
// 钳在本章 [0, doc_h-vh] 内；手动滚轮/键盘/滚动条步进到底即卡死，只有自动
// 滚屏定时器会经 advance_spine_forward 翻章。这里在滚动出口做"到底/到顶
// 自动衔接相邻章 + 溢出量携带"：越界的文档 px 余量带入下一章从顶部定位
// （向上则从上一章底部回退定位），短章链式跳过，首/末章停稳。
//
// 口径（沿用 D1/D3 既有不变量，不得改动）：
//   - scroll_y / doc_h / vh 均为文档 CSS px；vh = 客户端物理高 / zoom；
//   - 可滚上限 maxY = max(0, doc_h - vh)，与 sync_vscroll / pg 助手同口径；
//   - 章节内容走 render_current_chapter 既有惰性解压 + 预处理指纹(preHit) +
//     P2 排版缓存路径，不整书驻留；图片/字体 LRU 上限既有不变。
// 门控：仅普通流式文本书启用；分页(paged)、FXL 固定版式、漫画/PDF 图像序列、
//       竖排、流式双栏各走既有专用通道，衔接逻辑不介入。
// ============================================================
bool continuous_handoff_eligible() {
    if (!g_host.active->book || g_host.active->homeActive) return false;
    if (pg_is_paged()) return false;
    if (reading_comic_spread_active() || reading_fxl_spread_active() ||
        reading_vertical_active() || reading_flow_spread_active()) return false;
    if (g_host.active->book->is_paged() || g_host.active->book->is_fxl()) return false;
    return true;
}

// 阶段 12：分页模式文本书——相邻章可 worker 预排版，翻章命中零 UI 排版。
// 页族书/FXL/竖排不适用（页图像解码与版式 fit 各有专用通道）。
bool paged_text_prefetch_active() {
    if (!g_host.active->book || g_host.active->homeActive) return false;
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    if (g_host.active->viewPrefs.continuous) return false;
    if (!pg_is_paged()) return false;
    if (g_host.active->book->is_paged() || g_host.active->book->is_fxl()) return false;
    if (reading_comic_spread_active() || reading_fxl_spread_active() ||
        reading_vertical_active()) return false;
    return true;
}

// 章节预处理（worker 安全版）：只读 PrepConfig 与显式 chapterDir，
// 不访问 g_cfg / theme / Book 当前目录，可在线程中执行。
void cont_promote(int delta, float new_scroll, int new_spine)
{
    if (!g_host.active->book) return;
    const int layoutW = g_host.active->container ? g_host.active->container->layout_width() : 0;
    if (stream_scroll_active()) {
        // P1b 连续流式：文档取自视口窗口池（锚点之外的可视章都在池里）；
        // 旧锚点章回池。指针轮转与三章带同构，但不再受 ±1 章限制。
        auto it = g_host.active->contStream.find(new_spine);
        if (it == g_host.active->contStream.end() || !it->second.doc) return;
        litehtml::document::ptr newDoc = std::move(it->second.doc);
        // 容器随新锚点文档走（复制而非搬移：池条目随后被删，锚点仍需持有容器）。
        std::shared_ptr<PortableContainer> newContainer = it->second.container;
        const float newH = it->second.height;
        g_host.active->contStream.erase(it);
        // 旧锚点章回池（连同其容器，保活文档）。
        ContStreamDoc old;
        old.doc = std::move(g_host.active->doc);
        old.container = std::move(g_host.active->contDocContainer);
        old.height = g_host.active->doc_h;
        old.layoutW = layoutW;
        old.book = g_host.active->book.get();
        const int oldSpine = g_host.active->cur_spine;
        g_host.active->contStream[oldSpine] = std::move(old);
        g_host.active->doc = std::move(newDoc);
        g_host.active->doc_h = newH;
        g_host.active->contDocContainer = std::move(newContainer);
    }
    g_host.active->cur_spine = new_spine;
    g_host.active->scroll_y = new_scroll;
    if (stream_scroll_active()) {
        stream_pool_trim();
        stream_request_window();
    }
    g_host.active->verticalScrollX = 0.0f;
    // FXL 连续：晋升后当前页换人，容器资源基址同步到新页（相对资源解析口径）。
    // SVG 外链图在排版期已内联为 data URI，此处保证其余相对资源同样正确。
    if (g_host.active->book && g_host.active->container) {
        const auto& sv = g_host.active->book->get_spine();
        if (new_spine >= 0 && new_spine < static_cast<int>(sv.size())) {
            const std::string base =
                g_host.active->book->content_base(sv[static_cast<size_t>(new_spine)].href);
            if (!base.empty()) g_host.active->container->set_resource_base(base);
        }
    }
    // 晋升即失效旧带：带像素对应晋升前的 prev/cur/next 三章组合，平移 base
    // 并改写 doc/spine 的“重锚复用”会把邻章未就绪时烘出的空白像素洗成新章
    // 内容（连续滚动整屏空白的直接来源）。整带重烘成本远低于正确性风险。
    g_host.bands[0].valid = false;
    g_host.bands[1].valid = false;
    // 晋升文档已排版：实测回投（章内偏移不变 → 可视内容不跳）。
    metrics_record_measurement(g_host.active->cur_spine, g_host.active->doc_h);
    // 晋升文档的预处理口径与 render_current_chapter 不同：使章缓存失效，
    // 后续显式重排（字号/主题/字体）走完整重建，不误复用晋升文档。
    g_host.active->cacheSpine = -1;
    g_host.active->cacheBook = nullptr;
    g_host.active->preSpine = -1;
    g_host.active->preBook = nullptr;
    clear_selection();
    invalidate_base_frame();
    invalidate_hover_cache();

    const int n = static_cast<int>(g_host.active->book->get_spine().size());
    const int cur = g_host.active->cur_spine;
    // 异步补齐缺失一侧的邻居文档（不占滚动帧）；lambda 只读取 g_host 状态，
    // 复用既有 ensure_* 缓存判重，重复调度安全。
    if (!stream_scroll_active() && (cur + 1 < n || cur > 0)) {
        widgets::App::instance().post([cur, n]() {
            float hh = 0.0f;
            if (cur + 1 < n) (void)ensure_cont_next_doc(cur + 1, hh);
            if (cur > 0) (void)ensure_cont_prev_doc(cur - 1, hh);
            if (g_host.canvas) g_host.canvas->invalidate();
        });
    }
}

// 晋升后 prefix 会被实测回投刷新（前一章高度变了），晋升前算出的 local 因此带上
// 一份固定偏移（实测 0.1 屏级）。按「期望全局 G」在新 prefix 下重算 local 直接归零，
// 不必依赖后续的比例校正迭代。
static void repin_local_after_promote(int spine)
{
    if (!book_metrics_active() || g_host.active->bookMetrics.count() <= 0) return;
    const double want = jump_desired_global();
    const double prefix = g_host.active->bookMetrics.prefix(spine);
    // height() 返回 float、prefix() 返回 double：这里统一到 double，否则 std::max(double, float) 的模板参数推导不成立（C2782）。
    const double height =
        std::max(0.0, static_cast<double>(g_host.active->bookMetrics.height(spine)));
    g_host.active->scroll_y = static_cast<float>(
        std::clamp(want - prefix, 0.0, height));
}

// 虚拟滚动条入口：全局坐标 g（文档 px，全书虚拟轴）→ 章内偏移。
// 同章只改 scroll_y；相邻章优先晋升已预排文档（cont_promote）；远章走
// render_current_chapter（唯一允许在拖拽释放/远跳时排版的位置）。
static void jump_to_global_impl(double g, bool refining) {
    if (!book_metrics_active() || !std::isfinite(g)) return;
    if (spread_units_active()) {
        TabState* a = g_host.active;
        const float vh = g_host.canvas
            ? static_cast<float>(g_host.canvas->client_size().y) : viewport_h_doc();
        const double maxG = std::max(0.0, a->bookMetrics.total() - static_cast<double>(vh));
        const double gg = std::clamp(g, 0.0, maxG);
        const scrollmetrics::ChapterPos pos = a->bookMetrics.locate(gg);
        if (pos.spine < 0) return;
        const int unit = std::clamp(pos.spine, 0, std::max(0, a->bookMetrics.count() - 1));
        a->spreadIndex = unit;
        const int first = spread_unit_first_spine(unit);
        if (first >= 0) a->cur_spine = first;
        a->scroll_y = static_cast<float>(std::max(0.0, gg - a->bookMetrics.prefix(unit)));
        a->doc_h = static_cast<float>(a->bookMetrics.height(unit));
        if (g_host.canvas) g_host.canvas->invalidate();
        sync_nav();
        return;
    }
    if (!refining) {
        g_plJumpDesired = g;
        g_plJumpAttempts = 0;
        const double total0 = std::max(1.0, g_host.active->bookMetrics.total());
        const double maxG0 = std::max(0.0, total0 - static_cast<double>(viewport_h_doc()));
        g_plJumpRatio = maxG0 > 0.0 ? std::clamp(g / maxG0, 0.0, 1.0) : 0.0;
    }
    g_plCurrentPending = false;   // 远跳取代在途首章/重排任务
    g_plCurrentSubmittedKey = 0;
    ensure_book_metrics();
    const int n = g_host.active->bookMetrics.count();
    if (n <= 0) return;
    const float vh = viewport_h_doc();
    // 单一出口：钳制 + 全局→锚点全部交 flow::，本函数只负责搬运/排版。
    g = flow::clamp_global(g_host.active->bookMetrics, g, static_cast<double>(vh));
    const flow::Anchor navAnchor = flow::from_global(g_host.active->bookMetrics, g);
    if (navAnchor.unit < 0) return;
    const int target = std::clamp(navAnchor.unit, 0, n - 1);
    if (target != g_host.active->cur_spine)
        gPrefetchDirection = target > g_host.active->cur_spine ? 1 : -1;
    const double targetH = std::max(0.0, g_host.active->bookMetrics.height(target));
    float local = static_cast<float>(
        std::clamp(navAnchor.local, 0.0, targetH));

    bool promoted = false;
    if (target == g_host.active->cur_spine) {
        g_host.active->scroll_y = static_cast<float>(std::clamp(static_cast<double>(local), 0.0, std::max(0.0, targetH)));
    } else if (target == g_host.active->cur_spine + 1) {
        float h = 0.0f;
        if (ensure_cont_next_doc(target, h) && h > 0.0f) {
            cont_promote(+1, std::clamp(local, 0.0f, h), target);
            promoted = true;
            repin_local_after_promote(target);
        }
    } else if (target == g_host.active->cur_spine - 1) {
        float h = 0.0f;
        if (ensure_cont_prev_doc(target, h) && h > 0.0f) {
            cont_promote(-1, std::clamp(local, 0.0f, h), target);
            promoted = true;
            repin_local_after_promote(target);
        }
    }
    if (!promoted && target != g_host.active->cur_spine) {
        // 远章：优先采纳 worker 已完成文档；未命中则异步等待，UI 绝不排版。
        auto it = g_prelaidDocs.find(target);
        if (it != g_prelaidDocs.end() && it->second && it->second->doc &&
            it->second->book == g_host.active->book.get() && g_plCtx &&
            it->second->key == g_plCtx->key) {
            auto res = it->second;
            {
                std::shared_ptr<PrelaidDoc> dropP = std::move(it->second);
                g_prelaidDocs.erase(it);
                DocGraveyard::instance().push(std::move(dropP));
            }
            (void)prelayout_adopt_main(std::move(res), local);
            return;
        }
        g_host.active->cur_spine = target;
        g_host.active->verticalScrollX = 0.0f;
        g_host.active->scroll_y = static_cast<float>(std::clamp(static_cast<double>(local), 0.0, targetH));
        // 中间态：目标单元的实测高度未知（新书/未测章为单位 0）时，doc_h 必须是
        // **明确的未就绪值 0**。旧实现取 max(1.0, 0) = 1，于是「高度稳定 = 就绪」这类
        // 判据会把白屏当成合法版面（实测：首帧整帧纯白时 doc_h 恰好 = 1、nonwhite=0）。
        g_host.active->doc_h = static_cast<float>(targetH > 0.0 ? targetH : 0.0);
        // SIMP-22：卸载锚点文档 + 清掉所有以它为键的缓存（换章/远跳前的统一出口）。
        // 顺序与原内联实现一致：先清扁平文本索引，再放文档，再作废排版缓存键，最后清选区。
        active_view().release_document();
        // 页族/FXL/PDF 在连续模式下既不满足 continuous_handoff_eligible 也不满足
        // paged_text_prefetch_active，prelayout_submit_spine 会直接返回，pending 永不
        // 清除 → 单元通道拿到空 doc → 整屏空白。此时不置 pending，改走同步排版。
        if ((continuous_active() && continuous_handoff_eligible()) ||
            paged_text_prefetch_active()) {
            g_plJumpPending = true;
            g_plJumpSpine = target;
            g_plJumpLocal = local;
            invalidate_base_frame();
            invalidate_hover_cache();
            // 提交可能被直接跳过（目标章已在视口窗口池/页带槽位/已有缓存）：那时既不会
            // 有 worker 回投，也没有第二个路径会排版，pending 就永久为真、整屏空白。
            // 实测样本：What Is Mathematics 跳 80% 命中此形态（doc_h 有值、pending=1、像素全白）。
            if (!prelayout_submit_spine(target, true)) {
                g_plJumpPending = false;
                g_plJumpSpine = -1;
                obs::crumb("pljump", "submit no-op spine=" + std::to_string(target) +
                                         " scroll=" + std::to_string(static_cast<int>(local)));
                render_current_chapter();
            }
            sync_nav();
            if (g_host.canvas) g_host.canvas->invalidate();
        } else {
            render_current_chapter();
        }
        return;
    } else if (target == g_host.active->cur_spine && !promoted) {
        // 同章：按当前页带口径钳制（越过章底进入下一章的预览区间合法）。
        // P1b 连续流式：scroll_y 是锚点章内偏移，上限取锚点章高（不越入下一章）。
        const float maxY = stream_scroll_active()
            ? stream_anchor_max_y()
            : reading::cont::band_max_scroll(
                g_host.active->doc_h, cont_band_active() ? cont_next_height() : 0.0f,
                vh, cont_band_active());
        g_host.active->scroll_y = std::clamp(g_host.active->scroll_y, 0.0f, maxY);
    }
    sync_nav();
    if (g_host.canvas) g_host.canvas->invalidate();
    text_prefetch_neighbors();
    if (promoted && !refining) {
        // 相邻章晋升后实测修正了 prefix：按全局目标做一次收敛校正。
        jump_maybe_refine();
    }
}

void jump_to_global(double g) {
    plat::mark_jump_frame();   // 诊断：跳转帧单独标记，不与滚动帧/空闲帧混统计
    g_plJumpByRatio = false;   // 绝对目标：收敛到 g 本身，不随 total 重估漂移
    jump_to_global_impl(g, false);
}

// ---- S5：导航单一出口。坐标换算只允许出现在 flow:: 与这三个函数里 ----
// 入口（目录/书签/搜索/百分比/滚动条）各自只负责把目标折成 (spine, local)，
// 然后一律调 nav_go_anchor；读数一律走 nav_global_now / nav_ratio_now。
// 这样「跳转落点」与「百分比读数」结构上不可能再用两套口径。
void nav_go_anchor(int spine, double local_doc)
{
    TabState* a = g_host.active;
    if (!a) return;
    a->navTargetValid = true;
    a->navTargetSpine = spine;
    a->navTargetLocal = local_doc;
    // SIMP-83：书未就绪（正在开书）时这一跳没有落点。挂起到开书完成之后，由
    // apply_open_book 在恢复上次位置之后再应用一次——否则会被那次恢复盖掉。
    const bool targetAlreadyLive =
        a->book && !g_host.openPendingPath.empty() &&
        book_identity_key(g_host.openPendingPath) == book_identity_key(a->book->get_book_path());
    if (!navjump_old() && spine >= 0 && g_host.openBookBusy && !targetAlreadyLive) {
        g_host.pendingNavJump.valid = true;
        g_host.pendingNavJump.spine = spine;
        g_host.pendingNavJump.local = local_doc;
        g_host.pendingNavJump.path = g_host.openPendingPath;
        if (open_trace_on()) {
            open_trace_line("[nav] defer spine=" + std::to_string(spine) +
                            " local=" + std::to_string(local_doc) +
                            " cur=" + std::to_string(a->cur_spine) +
                            " book=" + (a->book ? "1" : "0") + " busy=1 t=" +
                            std::to_string(nav_trace_ms()));
        }
        return;
    }
    if (!book_metrics_active()) {
        // 全书高度表未就绪（无章册/测量中）：退化为章内定位，口径与 flow 一致。
        if (a->book && spine >= 0 && spine < static_cast<int>(a->book->get_spine().size())) {
            if (spine != a->cur_spine) {
                a->cur_spine = spine;
                a->scroll_y = 0.0f;
                render_current_chapter();
                return;
            }
            a->scroll_y = std::clamp(static_cast<float>(local_doc), 0.0f,
                                     std::max(0.0f, a->doc_h - viewport_h_doc()));
            sync_nav();
            if (g_host.canvas) g_host.canvas->invalidate();
        }
        return;
    }
    ensure_book_metrics();
    jump_to_global(flow::global_at(a->bookMetrics, spine, local_doc, viewport_h_doc()));
}

double nav_global_now()
{
    TabState* a = g_host.active;
    if (!a || !a->book) return 0.0;
    if (!book_metrics_active()) {
        return static_cast<double>(std::max(0.0f, a->scroll_y));
    }
    ensure_book_metrics();
    const double g = a->bookMetrics.prefix(a->cur_spine) + static_cast<double>(a->scroll_y);
    return flow::clamp_global(a->bookMetrics, g, viewport_h_doc());
}

float nav_ratio_now()
{
    TabState* a = g_host.active;
    if (!a || !a->book) return 0.0f;
    if (!book_metrics_active()) return 0.0f;
    ensure_book_metrics();
    return static_cast<float>(flow::ratio_of(a->bookMetrics, nav_global_now(), viewport_h_doc()));
}

// 滚动条比例跳转（探针/拖动语义）：目标 = ratio × 当前最大滚动。
void jump_to_ratio(double ratio) {
    if (!book_metrics_active()) return;
    plat::mark_jump_frame();   // 诊断：比例跳转同样是跳转帧
    ensure_book_metrics();
    const double maxG = flow::max_global(g_host.active->bookMetrics,
                                         static_cast<double>(viewport_h_doc()));
    g_plJumpByRatio = true;    // 百分比目标：total 重估后仍按同一比例收敛
    g_plJumpRatio = std::clamp(ratio, 0.0, 1.0);
    g_plJumpDesired = g_plJumpRatio * maxG;
    g_plJumpAttempts = 0;
    jump_to_global_impl(g_plJumpDesired, true);
}

// 本轮跳转的「期望全局坐标」唯一来源：百分比跳转按比例随 maxG 收敛，锚点跳转按
// 绝对 G 收敛（用比例去收敛锚点会在 total 实测变化时把目标本身挪走）。
static double jump_desired_global()
{
    if (!book_metrics_active() || g_host.active->bookMetrics.count() <= 0)
        return g_plJumpDesired;
    const double vh = static_cast<double>(viewport_h_doc());
    const double maxG = flow::max_global(g_host.active->bookMetrics, vh);
    if (g_plJumpByRatio) return std::clamp(g_plJumpRatio * maxG, 0.0, maxG);
    return flow::clamp_global(g_host.active->bookMetrics, g_plJumpDesired, vh);
}

// 校正统计（验收口径）。两列判定必须分开记，否则等于自证清白：
//   calls    = 进入校正判定的次数
//   newSkip  = 残差 <= 新容差（新旧都会跳过）
//   hidden   = 旧容差会放过、新容差会校正的次数（判定差，不是「残差 < 8px」的次数）
//   ran      = 真正触发二次定位的次数（受 8 次上限约束，可能 < hidden）
//   maxResid = 观测到的最大残差（doc px）
// 恒等式：oldSkip = newSkip + hidden。
int g_refineCalls = 0;
int g_refineNewSkip = 0;
int g_refineHidden = 0;
int g_refineRan = 0;
double g_refineMaxResid = 0.0;

// 实测回投后 prefix/total 变化 → 按期望全局坐标重新定位。
// 容差从旧的 max(800, total*0.5%)（≈一屏，见 02161b8b）收紧到 max(8, vh*0.5%)(≈8px)：
// 旧容差会把 0.1 屏级的实测漂移当成噪声放过，表现为「跳转后差一点」。
void jump_maybe_refine() {
    if (!book_metrics_active() || !g_host.active->doc || g_plJumpPending) return;
    ensure_book_metrics();
    if (g_host.active->bookMetrics.count() <= 0) return;
    const double total = std::max(1.0, g_host.active->bookMetrics.total());
    const double target = jump_desired_global();
    const double curG = nav_global_now();
    const double resid = std::fabs(curG - target);
    ++g_refineCalls;
    g_refineMaxResid = std::max(g_refineMaxResid, resid);
    const double tolOld = std::max(800.0, total * 0.005);
    const double tolNew = std::max(8.0, static_cast<double>(viewport_h_doc()) * 0.005);
    if (resid <= tolNew) { ++g_refineNewSkip; return; }
    if (resid <= tolOld) ++g_refineHidden;   // 旧放过 / 新校正：两列判定之差
    if (g_plJumpAttempts >= 8) return;
    ++g_plJumpAttempts;
    ++g_refineRan;
    jump_to_global_impl(target, true);
}

} // namespace ui_portable
