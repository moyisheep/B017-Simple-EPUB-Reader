#pragma once
// Split from HostInternal.height — PlContext, PrepConfig, PlPurpose, PrelaidDoc, PlPool,
// SegStat/SegScope, prelayout service globals & function declarations.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <litehtml/document.h>

#include "../Render/RenderInterfaces.h"   // render::IMetrics, render::IRenderTarget
#include "../Book/Book.h"                 // Book (全局命名空间)

namespace ui_portable {

class PortableContainer;     // forward

// C1：prelayout_controller 状态/配置类型（自 HostContract.cpp 迁出）。
struct PlContext {
    std::shared_ptr<Book> book;
    std::shared_ptr<render::IMetrics> metrics;
    std::shared_ptr<render::IRenderTarget> target;
    std::shared_ptr<PortableContainer> templ;
    int font_size = 16;
    std::string font_name;
    std::string default_family;
    bool enable_css = true;
    int vw = 1;
    int vh = 1;
    int layout_w = 1;
    uint64_t key = 0;
};
struct PrepConfig {
    bool svg_raster = false;
    bool continuous_css = false;
    std::string js_hint;
};
enum class PlPurpose : int {
    Prefetch = 0,
    Jump = 1,
    Current = 2,
};
struct PrelaidDoc {
    std::shared_ptr<render::IMetrics> metrics;
    std::shared_ptr<render::IRenderTarget> target;
    std::shared_ptr<PortableContainer> container;
    litehtml::document::ptr doc;
    // 采纳后 doc 被 move 进宿主，这里留弱引用供 trim 判活；裸指针会在宿主换章后悬垂，
    // 地址一旦被新文档复用就永远裁不掉。
    std::weak_ptr<litehtml::document> doc_weak;
    float height = 0.0f;
    int spine = -1;
    uint64_t key = 0;
    Book* book = nullptr;
    std::string user_css;                 // worker 排版时的用户样式（重建匹配）
    int layout_w = 0;
    std::string plain;
    PlPurpose purpose = PlPurpose::Prefetch;
    // 当前章解包为空：不建 litehtml 文档，回投后直接走自绘空章页（NoticePage）。
    bool emptyChapter = false;
};
// ---- 方案 A 批次 A2：预排版服务 per-tab 分池 ----
// 每标签一份预排版上下文/缓存/在途请求/跳转与当前章状态；g_pl* 全局名保留为
// 当前标签池的引用代理（切换标签时 rebind_pl_globals 重指），既有 54+25 处
// 引用零改写。后台标签的预排版结果留在其池中，切回即命中。
struct PlPool {
    std::map<int, std::shared_ptr<PrelaidDoc>> docs;
    std::map<int, uint64_t> requested;
    std::vector<std::shared_ptr<PrelaidDoc>> alive;
    std::shared_ptr<PlContext> ctx;
    bool jumpPending = false;
    int jumpSpine = -1;
    double jumpLocal = 0.0;
    double jumpDesired = 0.0;
    double jumpRatio = 0.0;
    bool jumpByRatio = false;   // 百分比跳转（按比例收敛） vs 锚点跳转（按绝对 G 收敛）
    int jumpAttempts = 0;
    bool currentPending = false;
    int currentSpine = -1;
    uint64_t currentKey = 0;
    uint64_t currentSubmittedKey = 0;
    double currentRatio = 0.0;
    double currentLocal = 0.0;
    bool currentUseRatio = false;
};
extern std::map<int, std::shared_ptr<PrelaidDoc>> g_prelaidDocs;
extern std::map<int, uint64_t> g_prelaidRequested;
extern std::vector<std::shared_ptr<PrelaidDoc>> g_prelaidAlive;
extern std::shared_ptr<PlContext> g_plCtx;
extern bool g_plJumpPending;
extern int g_plJumpSpine;
extern double g_plJumpLocal;
extern double g_plJumpDesired;
extern double g_plJumpRatio;
extern bool g_plJumpByRatio;
extern int g_plJumpAttempts;
extern bool g_plCurrentPending;
extern int g_plCurrentSpine;
extern uint64_t g_plCurrentKey;
extern uint64_t g_plCurrentSubmittedKey;
extern double g_plCurrentRatio;
extern double g_plCurrentLocal;
extern bool g_plCurrentUseRatio;
// 当前标签池指针与重绑（TabsController 切换标签时调用）。
extern PlPool* g_plPool;
void rebind_pl_globals(PlPool& pool);
// 取/建某标签的池（与 tabStates 同下标；defaultTab 用 index -1 槽）。
PlPool& pl_pool_for(int tabIndex);
void pl_pool_erase(int tabIndex);
extern std::atomic<int> g_uiLayoutCount;
extern std::atomic<int> g_workerLayoutCount;
// Phase 2 跨页帧分段计时（只观测、不改行为）：排版 / 解码 / 烘焙 / 拷贝。
struct SegStat {
    std::atomic<std::uint64_t> us{0};
    std::atomic<std::uint64_t> n{0};
};
extern SegStat g_segLayout, g_segDecode, g_segBake, g_segCopy;
// 滚动帧细分：条带平移（基帧 memmove + 新露出条带绘制）。present 由时间戳给出。
extern SegStat g_segStrip;
// 烘焙内部再分：整页绘制（begin/clear/draw/end）与像素转换（image 创建 + RGBA→RGB）。
extern SegStat g_segBakeDraw, g_segBakeConv;
extern std::atomic<std::uint64_t> g_paintFrames;
void seg_reset();
struct SegScope {
    SegStat& s;
    std::chrono::steady_clock::time_point t0{std::chrono::steady_clock::now()};
    explicit SegScope(SegStat& stat) : s(stat) {}
    ~SegScope() {
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - t0).count();
        s.us.fetch_add(static_cast<std::uint64_t>(us), std::memory_order_relaxed);
        s.n.fetch_add(1, std::memory_order_relaxed);
    }
};
void prelayout_service_stop();
std::string prepare_chapter_html_cfg(Book* book, std::string html,
                                     const std::string& chapterDir,
                                     const PrepConfig& cfg);
PrepConfig prep_config_for_book(Book* book);
std::string build_user_css(bool body_margin_zero);
void prelayout_trim_caches();
void prelayout_clear_unadopted();
void prelayout_refresh_context();
// 返回 true = 真的登记了 worker 请求；false = 已有缓存/槽位/未满足预排版条件而直接返回。
// 远端跳转必须看这个返回值：调用方先置 pending 再提交，提交被跳过就再没有任何路径会排版。
bool prelayout_submit_spine(int spine, bool jump);
void request_current_chapter_worker();
bool prelayout_adopt_current(std::shared_ptr<PrelaidDoc> res);
void prelayout_prepare_container(PrelaidDoc& d);
void prelayout_install_neighbor(int spine);
bool prelayout_adopt_main(std::shared_ptr<PrelaidDoc> res, float local);
bool prelayout_try_adopt_paged(int spine);   // 阶段12：分页翻章零排版采纳
void prelayout_on_ready(std::shared_ptr<PrelaidDoc> res);
void ensure_render_objects(int w, int h);
void metrics_record_measurement(int spine, float h);
uint64_t metrics_typography_hash(int layoutW);
void jump_maybe_refine();

} // namespace ui_portable
