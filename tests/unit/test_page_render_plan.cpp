// SIMP-14 Q3：图像页渲染计划纯模型单测（无 I/O、无 pdfium、无 UI）。
//
// 覆盖约定（与 SIMP-14 报告一一对应）：
//  * 桶宽量化 +96 台阶、命中容差 1/16
//  * Absent → Preview → Sharp 三段式；翻页/滚动去抖 120ms，缩放/窗口 140ms
//  * 代次作废（快速连翻不渲染陈旧页）
//  * 单线渲染闸门（当前页目标桶 + 预览桶各一槽）
//  * 预取窗口 ±1（共 3 页）
//  * 失败页不重试（防坏页死循环）
//  * 验收红线：预览换终稿时展示矩形恒等（画面位移为 0）——含旋转页几何
#include "../Book/PageRenderPlan.h"

#include <cstdio>

using namespace page_render;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

PageGeometry a4() {
    PageGeometry geo;
    geo.width_pt = 595.28;
    geo.height_pt = 841.89;
    return geo;
}

int count_page(const std::vector<RenderTask>& tasks, int page) {
    int n = 0;
    for (const auto& task : tasks) if (task.key.page == page) ++n;
    return n;
}

int count_preview(const std::vector<RenderTask>& tasks) {
    int n = 0;
    for (const auto& task : tasks) if (task.preview) ++n;
    return n;
}

int count_sharp(const std::vector<RenderTask>& tasks) {
    int n = 0;
    for (const auto& task : tasks) if (!task.preview) ++n;
    return n;
}

// 走完「当前页从无到终稿」的完整流程，返回终稿任务。
RenderTask drive_to_sharp(RenderPlan& plan, int64_t start_ms) {
    auto first = plan.advance(start_ms);
    if (!first.empty()) plan.complete(first.front().key, start_ms);
    auto second = plan.advance(start_ms + kScrollSettleMs);
    for (const auto& task : second) {
        if (!task.preview) {
            plan.complete(task.key, start_ms + kScrollSettleMs);
            return task;
        }
    }
    return {};
}

} // namespace

int main()
{
    // ---- 1) 桶宽量化：+96 台阶、上下夹取 ----
    CHECK(quantize_bucket(480) == 480);
    CHECK(quantize_bucket(481) == 576);
    CHECK(quantize_bucket(900) == 960);
    CHECK(quantize_bucket(960) == 960);
    CHECK(quantize_bucket(961) == 1056);
    CHECK(quantize_bucket(10) == kBucketMin);
    CHECK(quantize_bucket(0) == kBucketMin);
    CHECK(quantize_bucket(-5) == kBucketMin);
    CHECK(quantize_bucket(5000) == kBucketMax);   // 超过上限夹到 4096

    // ---- 2) 命中容差：|桶−目标|/目标 ≤ 1/16 直接复用 ----
    CHECK(bucket_matches(960, 960));
    CHECK(bucket_matches(1000, 960));    // 40 / 960 = 4.2%
    CHECK(!bucket_matches(1024, 960));   // 64 / 960 = 6.7% > 6.25%
    CHECK(!bucket_matches(480, 0));
    CHECK(!bucket_matches(0, 960));
    CHECK(bucket_matches(1056, 1024));   // 32 / 1024 = 3.1%

    // ---- 3) 展示矩形：只依赖目标宽与几何，旋转 90° 交换宽高 ----
    const DisplayBox portrait = display_box(900, a4());
    CHECK(portrait.width == 900);
    CHECK(portrait.height == 1273);      // round(900 / 0.70707)
    CHECK(portrait.x == 0 && portrait.y == 0);

    PageGeometry rotated = a4();
    rotated.rotation = 90;
    const DisplayBox landscape = display_box(900, rotated);
    CHECK(landscape.width == 900);
    CHECK(landscape.height == 636);      // round(900 / 1.41421)
    CHECK(landscape.height < landscape.width);   // 旋转后是横向

    PageGeometry upside_down = a4();
    upside_down.rotation = 180;
    CHECK(display_box(900, upside_down).height == 1273);   // 180° 不变宽高比

    PageGeometry invalid;   // 0×0 页
    const DisplayBox empty_box = display_box(900, invalid);
    CHECK(empty_box.width == 0 && empty_box.height == 0);
    const DisplayBox zero_target = display_box(0, a4());
    CHECK(zero_target.width == 0 && zero_target.height == 0);

    // ---- 4) 红线：预览换终稿，展示矩形必须恒等（画面位移为 0）----
    {
        PlanConfig cfg;
        cfg.page_count = 5;
        RenderPlan plan(cfg);
        plan.show_page(0, 900, a4(), 0);
        auto preview_tasks = plan.advance(0);
        CHECK(count_preview(preview_tasks) == 1);
        const DisplayBox before = plan.box();
        CHECK(before == display_box(900, a4()));

        plan.complete(preview_tasks.front().key, 0);
        CHECK(plan.level_of(0) == BucketLevel::Preview);

        auto sharp_tasks = plan.advance(kScrollSettleMs);
        CHECK(count_sharp(sharp_tasks) == 1);
        const DisplayBox during = plan.box();
        plan.complete(sharp_tasks.front().key, kScrollSettleMs);
        const DisplayBox after = plan.box();

        CHECK(before == during);      // 换图前后位移为 0
        CHECK(before == after);
        CHECK(plan.is_sharp(0));
        CHECK(plan.bucket_of(0) == 960);
    }

    // ---- 5) 去抖：预览立即可发，终稿必须等 kScrollSettleMs ----
    {
        PlanConfig cfg;
        cfg.page_count = 5;
        RenderPlan plan(cfg);
        plan.show_page(2, 900, a4(), 1000);
        auto immediate = plan.advance(1000);
        CHECK(count_preview(immediate) == 1);
        CHECK(count_sharp(immediate) == 0);
        CHECK(immediate.front().priority == kPriorityPreviewCurrent);
        CHECK(immediate.front().key.bucket_width == 480);   // 半宽预览桶

        // 预览还在飞时不发终稿（同页两次渲染合并成一次）。
        CHECK(count_sharp(plan.advance(1200)) == 0);

        plan.complete(immediate.front().key, 1000);
        CHECK(count_sharp(plan.advance(1119)) == 0);        // 早了 1ms
        auto sharp = plan.advance(1120);
        CHECK(count_sharp(sharp) == 1);                     // 正好 120ms
        CHECK(sharp.front().key.bucket_width == 960);
        CHECK(sharp.front().priority == kPrioritySharpCurrent);
    }

    // ---- 6) 桶命中：终稿已就位后不再重渲 ----
    {
        PlanConfig cfg;
        cfg.page_count = 5;
        RenderPlan plan(cfg);
        plan.show_page(1, 900, a4(), 0);
        drive_to_sharp(plan, 0);
        auto again = plan.advance(5000);
        CHECK(count_sharp(again) == 0);
        CHECK(count_page(again, 1) == 0);            // 只有预览级预取，不该有终稿
        // 目标宽微调但仍在 1/16 容差内 → 不重渲。
        plan.change_geometry(910, a4(), ChangeSource::Resize, 5100);
        auto tolerant = plan.advance(5300);
        CHECK(count_sharp(tolerant) == 0);
    }

    // ---- 7) 缩放/窗口去抖 140ms，且先给预览 ----
    {
        PlanConfig cfg;
        cfg.page_count = 5;
        RenderPlan plan(cfg);
        plan.show_page(0, 900, a4(), 0);
        drive_to_sharp(plan, 0);

        plan.change_geometry(1400, a4(), ChangeSource::Zoom, 1000);
        CHECK(plan.target_bucket() == 1440);          // ceil(1400/96)=15 档
        // 旧 960 桶 ≥ 新预览桶 768，够当过渡帧 → 不再单独发预览。
        CHECK(plan.preview_bucket() == 768);
        auto during_zoom = plan.advance(1000);
        CHECK(count_preview(during_zoom) == 0);
        CHECK(count_sharp(during_zoom) == 0);

        CHECK(count_sharp(plan.advance(1139)) == 0);  // 139ms 不满足
        auto sharp = plan.advance(1140);
        CHECK(count_sharp(sharp) == 1);
        CHECK(sharp.front().key.bucket_width == 1440);
        // 展示矩形随目标宽变，但与桶位无关。
        CHECK(plan.box().width == 1400);
    }

    // ---- 8) 代次作废：快速连翻只渲染最新页 ----
    {
        PlanConfig cfg;
        cfg.page_count = 20;
        RenderPlan plan(cfg);
        plan.show_page(0, 900, a4(), 0);
        auto stale = plan.advance(0);
        CHECK(count_page(stale, 0) == 1);

        plan.show_page(1, 900, a4(), 10);          // 立刻翻页：上一页任务作废
        auto fresh = plan.advance(10);
        CHECK(count_page(fresh, 1) == 1);
        CHECK(count_page(fresh, 0) == 0);
        CHECK(fresh.front().generation != stale.front().generation);

        // 迟到的旧结果不让当前页变成「已就绪」。
        plan.complete(stale.front().key, 20);
        CHECK(!plan.is_sharp(0));
        CHECK(plan.level_of(0) == BucketLevel::Preview);   // 旧结果仍可当预览资产
    }

    // ---- 9) 单线闸门：预览槽占满时不再发第二个预览 ----
    {
        PlanConfig cfg;
        cfg.page_count = 5;
        RenderPlan plan(cfg);
        plan.show_page(0, 900, a4(), 0);
        auto first = plan.advance(0);
        CHECK(first.size() == 1);
        auto second = plan.advance(0);
        CHECK(second.empty());
        CHECK(plan.inflight() == 1);
        plan.complete(first.front().key, 0);
        CHECK(plan.inflight() == 0);
    }

    // ---- 10) 预取窗口 ±1：只有相邻页，且当前页就绪后才预取 ----
    {
        PlanConfig cfg;
        cfg.page_count = 10;
        RenderPlan plan(cfg);
        plan.show_page(5, 900, a4(), 0);

        auto preview = plan.advance(0);
        CHECK(count_page(preview, 5) == 1);
        CHECK(count_page(preview, 6) == 0);      // 当前页未就绪不预取
        plan.complete(preview.front().key, 0);

        auto sharp = plan.advance(kScrollSettleMs);
        CHECK(count_sharp(sharp) == 1);
        plan.complete(sharp.front().key, kScrollSettleMs);

        auto prefetch1 = plan.advance(kScrollSettleMs + 1);
        CHECK(prefetch1.size() == 1);
        CHECK(prefetch1.front().preview);
        CHECK(prefetch1.front().key.page == 6);  // 先向后
        plan.complete(prefetch1.front().key, kScrollSettleMs + 1);

        auto prefetch2 = plan.advance(kScrollSettleMs + 2);
        CHECK(prefetch2.size() == 1);
        CHECK(prefetch2.front().key.page == 4);  // 再向前
        plan.complete(prefetch2.front().key, kScrollSettleMs + 2);

        auto prefetch3 = plan.advance(kScrollSettleMs + 3);
        CHECK(prefetch3.empty());                // 窗口已满，不预取 7/3
        CHECK(count_page(prefetch3, 7) == 0);
    }

    // ---- 11) 失败页不重试 ----
    {
        PlanConfig cfg;
        cfg.page_count = 5;
        RenderPlan plan(cfg);
        plan.show_page(0, 900, a4(), 0);
        auto preview = plan.advance(0);
        plan.fail(preview.front().key, 0);
        CHECK(plan.inflight() == 0);
        CHECK(count_page(plan.advance(0), 0) == 0);        // 同键不再重发

        auto sharp = plan.advance(kScrollSettleMs);        // 换个桶位仍可尝试
        CHECK(count_sharp(sharp) == 1);
        plan.fail(sharp.front().key, kScrollSettleMs);
        CHECK(plan.advance(kScrollSettleMs + 1).empty());  // 目标桶也坏了 → 不重试
    }

    // ---- 12) 连续模式：滚动换带才重渲，带内平移零成本 ----
    {
        PlanConfig cfg;
        cfg.page_count = 5;
        cfg.mode = ViewMode::Continuous;
        cfg.viewport_height_px = 1000;
        RenderPlan plan(cfg);
        plan.show_page(0, 900, a4(), 0);
        drive_to_sharp(plan, 0);
        CHECK(plan.is_sharp(0));

        plan.scroll_to(0, 400, 200);                       // 仍在第 0 带
        CHECK(count_sharp(plan.advance(400)) == 0);        // 带内平移零成本

        plan.scroll_to(0, 1500, 300);                      // 进入第 1 带
        auto band_task = plan.advance(300 + kScrollSettleMs);
        bool saw_band1 = false;
        for (const auto& task : band_task) {
            if (!task.preview && task.key.band == 1) saw_band1 = true;
        }
        CHECK(saw_band1);
    }

    // ---- 13) 常驻集合：当前页 + 下一页 + 当前预览桶，去重且有序 ----
    {
        PlanConfig cfg;
        cfg.page_count = 10;
        RenderPlan plan(cfg);
        plan.show_page(3, 900, a4(), 0);
        auto preview = plan.advance(0);
        plan.complete(preview.front().key, 0);
        auto sharp = plan.advance(kScrollSettleMs);
        plan.complete(sharp.front().key, kScrollSettleMs);

        auto keys = plan.pinned();
        CHECK(keys.size() >= 1 && keys.size() <= 3);
        CHECK(keys.front() == (RenderKey{3, 960, -1}));
    }

    // ---- 14) 空文档不崩、无任务 ----
    {
        PlanConfig cfg;
        cfg.page_count = 0;
        RenderPlan plan(cfg);
        plan.show_page(0, 900, a4(), 0);
        plan.scroll_to(0, 0, 0);
        CHECK(plan.advance(0).empty());
        CHECK(plan.current_page() == -1);
        CHECK(plan.pinned().empty());
    }

    // ---- 15) 4K 屏 125%（目标 2400 设备像素）能落到 2400 桶，不被 1600 封顶截断 ----
    {
        PlanConfig cfg;
        cfg.page_count = 3;
        RenderPlan plan(cfg);
        plan.show_page(0, 2400, a4(), 0);
        CHECK(plan.target_bucket() == 2400);        // 2400/96 = 25 整档
        auto preview = plan.advance(0);
        plan.complete(preview.front().key, 0);
        auto sharp = plan.advance(kScrollSettleMs);
        CHECK(sharp.front().key.bucket_width == 2400);
        CHECK(plan.box().height == 3394);            // round(2400 / 0.70707)
    }

    if (g_fail == 0) { std::printf("test_page_render_plan: ALL PASS\n"); return 0; }
    std::printf("test_page_render_plan: %d FAILURE(S)\n", g_fail);
    return 1;
}
