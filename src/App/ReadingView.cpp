// ============================================================================
// ReadingView.cpp —— 三种阅读视图的转发实现（SIMP-22）
//
// 实现口径：本文件**只做视图边界的分派**，不复制任何几何/度量口径。
//   * 滚动/翻页分派：把原先散在 wheel_step / page_delta 里的 if 链按书族拆开，
//     每支的语句与原实现逐字一致（顺序、钳制、早退都不改）。
//   * 坐标换算 / 页码报告 / 缩放 / 适配：一律转发既有单一出口
//     （nav_global_now / jump_to_global / status_page_span / zoom_delta /
//     apply_single_page_fit / render_current_chapter），因此不可能与绘制分叉。
//
// 三种视图都是无状态转发器：状态仍在 TabState（g_host.active），实例是进程内
// 静态对象，多标签共享安全。
// ============================================================================

#include "ReadingView.h"

#include "HostInternal.h"
#include "PgMath.h"          // pgmath::page_step（页内索引钳制的单一口径）
#include "../Core/SelectionModel.h"

namespace ui_portable {

const char* view_kind_name(ViewKind kind)
{
    switch (kind) {
    case ViewKind::Flow:  return "flow";
    case ViewKind::Paged: return "paged";
    case ViewKind::Fxl:   return "fxl";
    default:              return "none";
    }
}

namespace {

// ---------------------------------------------------------------- 公共基类
// 三者共用的部分放这里，派生类只写「确实不同」的那几支。
class ViewBase : public ReadingView {
public:
    bool document_ready() const override
    {
        return g_host.active && g_host.active->doc != nullptr;
    }
    void load_document() override { render_current_chapter(); }
    void release_document() override { release_active_document(); }

    double global_now() const override { return nav_global_now(); }
    void seek_global(double g) override { jump_to_global(g); }

    void zoom_by(float factor) override { zoom_delta(factor); }
    void zoom_restore() override { zoom_reset(); }

    ViewHit hit_test(float client_x, float client_y) const override
    {
        ViewHit hit;
        if (!g_host.active || !g_host.active->doc) return hit;
        const sel::Point doc = sel::client_to_doc(client_x, client_y, current_view_mapping());
        hit.doc = g_host.active->doc.get();
        hit.spine = g_host.active->cur_spine;
        hit.doc_x = doc.x;
        hit.doc_y = doc.y;
        hit.valid = true;
        return hit;
    }

protected:
    // 页内切页（流式书分页 / 页族书章内多页）：page_delta 的原分支逐字搬入。
    // 返回 false 表示本分支未处理（调用方继续走「整屏滚动」兜底）。
    bool paged_turn(int delta)
    {
        if (!pg_is_paged()) return false;
        const int pages = pg_page_count();
        // 章尾/章首按滚动位置判定（doc_h 非 vh 整除时最后一页的 page_top 会被
        // 钳到 maxScroll，pg_current_page() 达不到 pages-1，页索引判定会卡死）。
        const float maxY = std::max(0.0f, g_host.active->doc_h - pg_viewport_h_doc());
        const bool atEnd = g_host.active->scroll_y >= maxY - 1.0f;
        const int target = pg_current_page() + delta;
        // D2：章尾/章首按滚动位置衔接相邻章。流式文本书（EPUB/MOBI/TXT 等）与
        // 单页页族书（漫画 CBZ/CBR、DjVu、PDF——每图/每页一个 spine 项，章内
        // 通常 1 页，target≥pages 即章尾）同口径推进；FXL/双页 spread 已被前级
        // 分支处理，竖排已由调用方的前置判定接管（vertical_page_turn）。
        const bool crossable = g_host.active->book && !g_host.active->book->is_fxl();
        const int n = crossable ? static_cast<int>(g_host.active->book->get_spine().size()) : 0;
        if (crossable && delta > 0 && (target >= pages || atEnd) && g_host.active->cur_spine + 1 < n) {
            g_host.active->cur_spine++;
            g_host.active->verticalScrollX = 0.0f;
            // 阶段 12：命中预排版文档零 UI 排版采纳，未命中同步排版兜底。
            if (!prelayout_try_adopt_paged(g_host.active->cur_spine)) render_current_chapter();
            pg_goto_page(0);                     // 下一章第 1 页（含 recorder/sync_nav）
            return true;
        }
        if (crossable && delta < 0 && target < 0 && g_host.active->cur_spine > 0) {
            g_host.active->cur_spine--;
            g_host.active->verticalScrollX = 0.0f;
            if (!prelayout_try_adopt_paged(g_host.active->cur_spine)) render_current_chapter();
            pg_goto_page(pg_page_count() - 1);   // 上一章末页（page_top 钳到章底）
            return true;
        }
        // 整页 ±1（不因一次按键跳多页），章内页索引钳制由 page_step 统一口径。
        pg_goto_page(pgmath::page_step(target, 0, pages));
        return true;
    }

    // 无分页语义时的翻页兜底：整屏步进，留 1 行重叠（reading-view-plan §二.3：
    // overlap = max(1, round(line_h)) 行；上一屏最后一行仍完整可见）。
    void screen_scroll_turn(int delta)
    {
        const float vh = viewport_h_doc();
        const float overlap = std::max(1.0f, std::round(reading_line_h_doc()));
        const float stepDoc = std::max(1.0f, vh - overlap);
        const float zoom = std::max(0.25f, g_host.active ? g_host.active->zoom : 1.0f);
        scroll_by(delta * std::max(1, static_cast<int>(std::lround(stepDoc * zoom))));
    }

    // 状态栏/滚动条共用的位置报告：页码跨度与进度都取既有单一出口。
    ViewPosition base_report() const
    {
        ViewPosition pos;
        if (!g_host.active || !g_host.active->book || g_host.active->homeActive) return pos;
        if (!status_page_span(pos.page_first, pos.page_last, pos.page_total)) return pos;
        pos.spine = g_host.active->cur_spine;
        pos.global = nav_global_now();
        pos.ratio = nav_ratio_now();
        pos.valid = true;
        return pos;
    }
};

// ---------------------------------------------------------------- 无书/主页
// 无书时视图路径本就不该被进入（各调用点已有自己的「无书」分支）。这里保持
// 安全空转：滚动/翻页不动、页码无效、命中失败——与旧代码在无书时的实际行为一致。
class NoneView final : public ViewBase {
public:
    ViewKind kind() const override { return ViewKind::None; }
    void wheel(int) override {}
    void turn_page(int) override {}
    ViewPosition report() const override { return ViewPosition{}; }
    bool fit_viewport() override { return false; }
};

// ---------------------------------------------------------------- 流式文本书
// 形态：EPUB/TXT/MOBI/CHM/HTML/MD。章内连续滚动 + 跨章衔接；可带竖排、双栏、
// 分页三种修饰。滚轮语义：竖排走横向、分页模式换页、否则平滑滚动。
class FlowView final : public ViewBase {
public:
    ViewKind kind() const override { return ViewKind::Flow; }

    void wheel(int step_px) override
    {
        if (step_px == 0) return;
        // 竖排：滚轮 → 横向列推进（原 wheel_step 第 4 支）。
        if (reading_vertical_active()) { vertical_scroll_by(step_px > 0 ? 80.0f : -80.0f); return; }
        // 分页模式：滚轮 → 翻一页（原 wheel_step 第 6 支）。
        if (pg_is_paged()) { page_delta(step_px > 0 ? 1 : -1); return; }
        // B：滚轮增量按物理 px 交给平滑滚动入口。
        smooth_scroll_wheel(wheel_scroll_delta(step_px));
    }

    void turn_page(int delta) override
    {
        if (!g_host.canvas) return;
        // F18 竖排：一「页」= 一个版心宽的列组，翻页只沿列轴走，不与横排 pagination
        // 混用。漏掉这条分支时竖排的 PgDn/空格全落在横排 scroll_y 上，画面一动不动。
        // reading_vertical_active() 内部已排除 is_paged/is_fxl，故只有本视图需要它。
        if (reading_vertical_active()) { vertical_page_turn(delta); return; }
        // F6 流式双栏：一次翻一个栏高（右栏接续下一纵切片）。
        if (reading_flow_spread_active()) {
            const int fh = std::max(1, g_host.canvas->client_size().y);
            scroll_by(delta * std::max(100, fh - 20));
            return;
        }
        if (paged_turn(delta)) return;
        screen_scroll_turn(delta);
    }

    ViewPosition report() const override { return base_report(); }

    // 流式书版心宽只依赖窗口宽（换宽会重排版），视口高变化不改版式 → 无适配动作。
    bool fit_viewport() override { return false; }
};

// ---------------------------------------------------------------- 页族书
// 形态：PDF/CBZ/CBR/DjVu。一 spine 一页；单页布局时整页 contain 居中，双页
// spread 时两页并排；连续模式下按章带纵向堆叠（PagedStack / SpreadStack）。
class PagedView final : public ViewBase {
public:
    ViewKind kind() const override { return ViewKind::Paged; }

    void wheel(int step_px) override
    {
        if (step_px == 0) return;
        // P3 跨页连续（单元 = 行）：滚动推进（原 wheel_step 第 1 支）。
        if (spread_units_active()) { scroll_by(step_px); return; }
        // 双页 spread：滚轮整 spread 翻（原 wheel_step 第 2 支）。
        if (reading_comic_spread_active()) { spread_nav(step_px > 0 ? 1 : -1); return; }
        if (pg_is_paged()) { page_delta(step_px > 0 ? 1 : -1); return; }
        smooth_scroll_wheel(wheel_scroll_delta(step_px));
    }

    void turn_page(int delta) override
    {
        if (!g_host.canvas) return;
        if (reading_comic_spread_active()) { spread_nav(delta); return; }
        if (paged_turn(delta)) return;
        screen_scroll_turn(delta);
    }

    ViewPosition report() const override { return base_report(); }

    // 单页几何：窗口/缩放变化后重算整页 contain 适配（原 update_viewport_geometry 首步）。
    bool fit_viewport() override
    {
        apply_single_page_fit();
        return false;
    }
};

// ---------------------------------------------------------------- FXL 固定版式
// 形态：EPUB FXL。版式由书自己固定，页内无滚动空间（未放大时 maxY≈0）；
// 未接管缩放时窗口变化要**重建文档**重算整页适配，接管后缩放是纯视图变换。
class FxlView final : public ViewBase {
public:
    ViewKind kind() const override { return ViewKind::Fxl; }

    void wheel(int step_px) override
    {
        if (step_px == 0) return;
        if (spread_units_active()) { scroll_by(step_px); return; }
        if (reading_fxl_spread_active()) { fxl_spread_nav(step_px > 0 ? 1 : -1); return; }
        if (fxl_page_active()) {
            // FXL 单页：放大后页高于视口时先滚一屏，滚到边界再翻页（PDF 阅读器语义）；
            // 未放大时页内没有滚动空间（maxY≈0），滚轮即直接翻页。
            const float maxY = reading::cont::band_max_scroll(
                g_host.active->doc_h, 0.0f, viewport_h_doc(), false);
            const bool atTop = g_host.active->scroll_y <= 0.5f;
            const bool atBottom = g_host.active->scroll_y >= maxY - 0.5f;
            if (step_px > 0 && atBottom) { page_delta(+1); return; }
            if (step_px < 0 && atTop) { page_delta(-1); return; }
            smooth_scroll_wheel(wheel_scroll_delta(step_px));   // P4-c：与 Flow/Paged 同口径，滚轮加速生效
            return;
        }
        if (pg_is_paged()) { page_delta(step_px > 0 ? 1 : -1); return; }
        smooth_scroll_wheel(wheel_scroll_delta(step_px));
    }

    void turn_page(int delta) override
    {
        if (!g_host.canvas) return;
        if (reading_fxl_spread_active()) { fxl_spread_nav(delta); return; }
        // FXL 单页：一 spine 项 = 一整页，翻页即换章（±1），与目录跳章同一路径。
        // 首/末页原地不动——不进入流式「推测下一章/晋升页带」逻辑。
        if (fxl_page_active()) {
            const auto& spine = g_host.active->book->get_spine();
            const int count = static_cast<int>(spine.size());
            if (count > 0) {
                const int target = std::clamp(g_host.active->cur_spine + delta, 0, count - 1);
                if (target != g_host.active->cur_spine) {
                    g_host.active->cur_spine = target;
                    g_host.active->scroll_y = 0.0f;
                    g_host.active->pan_x_doc = 0.0f;
                    render_current_chapter();
                }
            }
            return;
        }
        if (paged_turn(delta)) return;
        screen_scroll_turn(delta);
    }

    ViewPosition report() const override { return base_report(); }

    // FXL：fit 未接管时按新视口重算整页适配（需重建文档）；用户接管倍率后
    // 缩放是纯视图变换，不重建文档。返回 true = 已重建，调用方不必再算偏移/范围。
    bool fit_viewport() override
    {
        if (g_host.active->zoom_user) return false;
        render_current_chapter();
        return true;
    }
};

// 进程内单份实例（无状态转发器，多标签共享安全）。
FlowView& flow_view() { static FlowView v; return v; }
PagedView& paged_view() { static PagedView v; return v; }
FxlView& fxl_view() { static FxlView v; return v; }
NoneView& none_view() { static NoneView v; return v; }

} // namespace

ViewKind classify_view_kind()
{
    TabState* a = g_host.active;
    if (!a || !a->book || a->homeActive) return ViewKind::None;
    // 分类顺序与旧门控同源：FXL 优先于 is_paged（EPUB FXL 只报 is_fxl）。
    if (a->book->is_fxl()) return ViewKind::Fxl;
    if (a->book->is_paged()) return ViewKind::Paged;
    return ViewKind::Flow;
}

ViewKind active_view_kind() { return classify_view_kind(); }

ReadingView& active_view()
{
    switch (classify_view_kind()) {
    case ViewKind::Fxl:   return fxl_view();
    case ViewKind::Paged: return paged_view();
    case ViewKind::Flow:  return flow_view();
    default:              return none_view();
    }
}

} // namespace ui_portable
