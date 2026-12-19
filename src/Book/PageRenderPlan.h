#ifndef PAGE_RENDER_PLAN_H
#define PAGE_RENDER_PLAN_H

#include <cstdint>
#include <vector>

// ==================== 图像页渲染计划（纯模型） ====================
//
// 只回答一个问题：某一刻该不该发起一次渲染，渲染哪一页、哪一带、用哪个桶位。
// 不碰渲染器、不碰缓存实体、不碰 UI、不依赖 pdfium —— 纯标准库，便于单测。
//
// 设计前提（SIMP-14 结论）：
//  * 桶位 = 目标设备像素宽向上量化到 kBucketStep 的整数倍。渲染尺寸必须与显示
//    尺寸同源，1:1 时下游采样退化为逐行拷贝，pdfium 的灰度抗锯齿完整保留。
//  * 目标像素宽由显示端决定：viewport 逻辑宽 × 设备缩放 × zoom，不由页数或常量决定。
//  * 贵的终稿渲染挪到「用户停手」之后（去抖），之前先给 1/4 像素的预览桶。
//  * 展示矩形（display_box）只依赖目标像素宽与页面几何，与桶位无关 —— 这是
//    「预览换终稿时画面不跳位」的可自动判定形式（display_box 恒等 ⇒ 位移为 0）。
//
// 渲染侧的几何约束（Q1 落地时用，写在这里防止后面忘）：
//  - pdfium 页坐标 y 向上、原点在左下，FS_MATRIX 必须是 {s, 0, 0, -s, tx, ty}，
//    漏负号整页上下颠倒。
//  - FPDF_RenderPageBitmapWithMatrix 的 clipping 是设备坐标矩形（left/top/right/bottom，y 向下）。
//  - 渲染尺寸必须由本文件的 bucket_width 决定，不得由渲染器另行取整。

namespace page_render {

// 桶宽量化：目标像素宽向上取到最近的 kBucketStep 整数倍，并夹在 [kBucketMin, kBucketMax]。
constexpr int kBucketStep = 96;
constexpr int kBucketMin  = 480;
constexpr int kBucketMax  = 4096;

// 命中容差：|桶宽 − 目标宽| / 目标宽 ≤ 1/16 视为同一档，直接复用不重渲。
constexpr int kBucketMatchNum = 1;
constexpr int kBucketMatchDen = 16;

// 去抖：最后一次几何变化到发起终稿渲染的等待时长。
constexpr int kScrollSettleMs = 120;   // 翻页 / 滚动
constexpr int kZoomSettleMs   = 140;   // 缩放 / 窗口尺寸

// 单任务颗粒度上限（连续模式分带时，单条带渲染超过此值就再切细）。
constexpr int kMaxTaskMs = 40;

// 预取窗口半径：当前页 ±1（共 3 页）。
constexpr int kPrefetchRadius = 1;

// 任务优先级，数值越小越先。与 SIMP-14 §7 的队列顺序一致。
enum TaskPriority : int {
    kPriorityPreviewCurrent = 0,   // 当前页预览桶（单槽，立刻）
    kPrioritySharpCurrent   = 1,   // 当前页目标桶
    kPriorityPreviewNext    = 2,   // 下一页预览桶
    kPrioritySharpNeighbor  = 3,   // 相邻页/相邻带（±0.5 屏）
    kPrioritySharpNext      = 4,   // 下一页目标桶
    kPrioritySharpPrev      = 5,   // 上一页目标桶
};

enum class ViewMode { Paged, Continuous };
enum class BucketLevel { None, Preview, Sharp };
enum class ChangeSource { Page, Scroll, Zoom, Resize };

// 目标设备像素宽向上量化到桶位；目标宽 <= 0 时返回 kBucketMin。
int quantize_bucket(int target_width_px);

// 桶宽是否可替代目标宽直接显示（容差 kBucketMatchNum/kBucketMatchDen）。
bool bucket_matches(int bucket_width, int target_width_px);

// 页面几何：点单位尺寸 + 页内旋转（0/90/180/270，逆时针为 90/270 时交换宽高）。
struct PageGeometry {
    double width_pt = 0.0;
    double height_pt = 0.0;
    int rotation = 0;

    // 旋转后的显示宽高比（宽/高）；几何无效时返回 0。
    double display_aspect() const;
};

// 展示矩形（设备像素，相对渲染目标原点）。只依赖目标宽与几何，与桶位/层级无关。
struct DisplayBox {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool operator==(const DisplayBox& other) const {
        return x == other.x && y == other.y && width == other.width && height == other.height;
    }
    bool operator!=(const DisplayBox& other) const { return !(*this == other); }
};

DisplayBox display_box(int target_width_px, const PageGeometry& geometry);

// 渲染键：页号 + 桶宽 + 条带（-1 表示整页）。
struct RenderKey {
    int page = -1;
    int bucket_width = 0;
    int band = -1;

    bool valid() const { return page >= 0 && bucket_width > 0; }
    bool operator==(const RenderKey& other) const {
        return page == other.page && bucket_width == other.bucket_width && band == other.band;
    }
    bool operator!=(const RenderKey& other) const { return !(*this == other); }
};

struct RenderTask {
    RenderKey key;
    int priority = kPrioritySharpCurrent;
    bool preview = false;
    uint64_t generation = 0;   // 发起后若代次变化，结果作废（不缓存/不展示）
};

struct PlanConfig {
    ViewMode mode = ViewMode::Paged;
    int page_count = 0;
    int viewport_height_px = 1200;   // 连续模式分带的带高（= 视口高）
    int max_inflight_sharp = 1;
    int max_inflight_preview = 1;
};

// 每页的渲染层级快照（查询用）。
struct PageLevel {
    BucketLevel level = BucketLevel::None;
    int bucket_width = 0;
    int band = -1;
};

class RenderPlan {
public:
    explicit RenderPlan(PlanConfig config = {});

    // ---- 输入事件 ----
    // 翻页/切章：当前页改变（去抖走 kScrollSettleMs）。
    void show_page(int page, int target_width_px, const PageGeometry& geometry, int64_t now_ms);
    // 缩放/窗口尺寸变化：页不变，目标像素宽变（去抖走 kZoomSettleMs）。
    void change_geometry(int target_width_px, const PageGeometry& geometry,
                         ChangeSource source, int64_t now_ms);
    // 连续模式滚动：给出当前页与可视带顶（设备像素，>=0）。
    void scroll_to(int page, int band_top_px, int64_t now_ms);

    // ---- 时间推进：返回此刻可以发起的任务（已按优先级排序，遵守 inflight 上限）----
    std::vector<RenderTask> advance(int64_t now_ms);

    // ---- 渲染回报 ----
    void complete(const RenderKey& key, int64_t now_ms);
    void fail(const RenderKey& key, int64_t now_ms);   // 该页该桶位不再重试

    // ---- 查询 ----
    DisplayBox box() const;
    int current_page() const { return m_current_page; }
    int target_width_px() const { return m_target_width; }
    int target_bucket() const { return m_target_bucket; }
    int preview_bucket() const { return m_preview_bucket; }
    BucketLevel level_of(int page) const;
    int bucket_of(int page) const;
    bool is_sharp(int page) const;
    bool settled(int64_t now_ms) const;   // 几何变化后是否已过早抖
    uint64_t generation() const { return m_generation; }

    // 常驻集合（不可淘汰）：当前页目标桶、下一页最佳桶、当前页预览桶。
    std::vector<RenderKey> pinned() const;

    // 已发起未完成的任务数（供上层做「单线渲染」闸门断言）。
    int inflight() const;

private:
    struct Slot {
        bool busy = false;
        bool preview = false;
        RenderKey key;
        uint64_t generation = 0;
        int64_t start_ms = 0;
    };
    struct Entry {
        BucketLevel level = BucketLevel::None;
        int bucket_width = 0;
        int band = -1;
    };

    bool page_valid(int page) const { return page >= 0 && page < m_config.page_count; }
    int settle_ms() const;
    int band_of_top(int band_top_px) const;
    bool up_to_date(int page) const;      // 该页已有可接受的目标桶
    bool has_preview(int page) const;
    bool is_failed(const RenderKey& key) const;
    void mark_generation();
    bool try_emit_preview(int page, RenderTask& out) const;
    bool try_emit_sharp(int page, RenderTask& out) const;

    PlanConfig m_config;
    int m_current_page = -1;
    int m_target_width = 0;
    int m_target_bucket = 0;
    int m_preview_bucket = 0;
    int m_band = -1;
    PageGeometry m_geometry;
    int64_t m_last_change_ms = 0;
    ChangeSource m_last_source = ChangeSource::Page;
    uint64_t m_generation = 0;

    std::vector<Entry> m_entries;
    std::vector<RenderKey> m_failed;
    std::vector<Slot> m_sharp_slots;
    std::vector<Slot> m_preview_slots;
};

} // namespace page_render

#endif // PAGE_RENDER_PLAN_H
