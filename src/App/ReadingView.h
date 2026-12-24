#pragma once
// ============================================================================
// ReadingView.height —— 阅读视图接口（SIMP-22 视图接缝）
//
// 背景：App 层把「连续滚动 / 分页 / FXL」三种阅读形态的逻辑交织在同一批自由
// 函数里（scroll_by / page_delta / wheel_step / jump_to_global …），每加一种
// 视图都要在主干里补 if 分支。本接口把「会随视图变化的六件事」收成虚函数：
//
//   ① 文档装载 / 销毁        document_ready / load_document / release_document
//   ② 滚动或翻页入口         wheel / turn_page
//   ③ 坐标换算               global_now / seek_global        （滚动静止点 ↔ 全局位置）
//   ④ 当前页 / 章报告        report
//   ⑤ 缩放接管               zoom_by / zoom_restore / fit_viewport
//   ⑥ 命中测试入口           hit_test                          （客户区 DIP → 文档坐标）
//
// 约束（本接缝的设计口径）：
//   * 只暴露**真正随视图变化**的部分。跨视图同源的量（全书高度表 flow::、
//     单页 contain 适配、状态栏页码跨度）仍由既有单一出口提供，实现类只转发，
//     不在视图里各存一份——「同一度量只能有一个来源」。
//   * 接口不持有状态：三种实现都是无状态转发器，状态仍在 TabState 里，因此
//     多标签共享同一份实例是安全的。
//   * 本头不出现 wx / litehtml 的实现头（只前置声明 litehtml::document），
//     便于上层与测试直接包含。
//
// 新增第四种视图（双页 / 直排 …）的代价：在 ReadingView.cpp 里加一个实现类 +
// 在 classify_view_kind() 里加一条分类分支，主干（wheel_step / page_delta /
// update_status_context 等）不再改动。
// ============================================================================

namespace litehtml {
class document;
}

namespace ui_portable {

// 视图形态：按**书族**分类，与读者可见的三种阅读形态一一对应。
//   Flow  —— 流式文本书（EPUB/TXT/MOBI/CHM/HTML/MD）：章内滚动 + 跨章连续
//   Paged —— 页族书（PDF/CBZ/CBR/DjVu）：一 spine 一页，整页适配
//   Fxl   —— 固定版式（EPUB FXL）：版式由书自己固定，缩放接管语义不同
//   None  —— 无书 / 主页 / 加载中：所有方法空转（调用方本就不该走视图路径）
enum class ViewKind { None, Flow, Paged, Fxl };

const char* view_kind_name(ViewKind kind);

// 当前页/章报告：页码均为 1 基，与状态栏同一口径（跨章衔接处 page_last > page_first）。
struct ViewPosition {
    int spine = -1;          // 当前锚点章（0 基）
    int page_first = 1;      // 当前可见页跨度
    int page_last = 1;
    int page_total = 1;      // 总页数（流式书是当前章切页数）
    double global = 0.0;     // 视口顶的全局坐标（文档 px，连续模式才有意义）
    float ratio = 0.0f;      // 全书进度 [0,1]
    bool valid = false;      // false = 无书/高度表未就绪，其余字段无意义
};

// 命中测试结果：客户区坐标已反算为**文档坐标**（含 zoom / offset_x_doc / offset_y_doc）。
struct ViewHit {
    litehtml::document* doc = nullptr;   // 命中所属文档（由 TabState 持有）
    int spine = -1;
    float doc_x = 0.0f;
    float doc_y = 0.0f;
    bool valid = false;
};

class ReadingView {
public:
    virtual ~ReadingView() = default;

    virtual ViewKind kind() const = 0;

    // ---- ① 文档装载 / 销毁 ----
    // 当前锚点文档是否已就绪（排版完成、可绘制/可命中）。
    virtual bool document_ready() const = 0;
    // 装载/重建当前锚点章文档（走既有排版管线：缓存判重、FXL fit、页族适配）。
    virtual void load_document() = 0;
    // 卸载当前锚点文档并清掉所有以它为键的缓存（换章/远跳前的统一出口）。
    virtual void release_document() = 0;

    // ---- ② 滚动 / 翻页入口 ----
    // step_px 为物理 px，正 = 向下；三种视图各自决定「滚动 / 翻页 / 换章 / 换 spread」。
    virtual void wheel(int step_px) = 0;
    // delta 为 ±1 页语义；流式书是视口切页，页族书是换章，双页视图是换 spread。
    virtual void turn_page(int delta) = 0;

    // ---- ③ 坐标换算（滚动静止点 ↔ 全局位置）----
    virtual double global_now() const = 0;
    virtual void seek_global(double g) = 0;

    // ---- ④ 当前页 / 章报告 ----
    virtual ViewPosition report() const = 0;

    // ---- ⑤ 缩放接管 ----
    virtual void zoom_by(float factor) = 0;
    virtual void zoom_restore() = 0;
    // 视口/DPI 变化后的适配：页族书重算 contain、FXL 在未接管时重建文档。
    // 返回 true = 本视图已自行重建文档（调用方不必再算居中偏移与滚动范围）。
    virtual bool fit_viewport() = 0;

    // ---- ⑥ 命中测试入口 ----
    virtual ViewHit hit_test(float client_x, float client_y) const = 0;
};

// 当前标签的视图。按书族分类，无缓存（分类只读几个布尔，调用点在滚动/翻页/
// 状态栏刷新这一级，不在逐字形路径上）。
ReadingView& active_view();
ViewKind active_view_kind();

} // namespace ui_portable
