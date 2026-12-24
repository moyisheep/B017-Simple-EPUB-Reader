// SIMP-39 阶段四 D 块：绘制 / 落屏 / 条带层（原 HostContract.cpp 1330–2935 区段）。
// 纯搬移：函数体逐字未改。搬入本文件的还有原文件匿名命名空间里的 6 个基帧/视图键助手
// （content_theme_key / flow_unit_ready / flow_view_key / stamp_base_frame_meta /
//  base_frame_key_current / selection_fast_path_ok）——它们只被绘制层使用，保持内部链接。
// 跨 TU 可见性只新增两条：flush_selection_pending()（选区与绘制共用，已去匿名化，声明在
// HostInternal.h）与 g_segStrip（SegStat，定义仍在 HostContract.cpp）。
#include "../Platform/DebugLog.h"
#include "HostInternal.h"
#include "../Platform/StatsFormat.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：截图按设备像素分配位图
#include "FlowPlan.h"
#include "../Book/ReadingRecorder.h"   // S1：坏库归档记录（进程级）
#include "JobQueue.h"   // C2：资源预取统一走后台任务队列
#include "ThemeManager.h"   // 阶段D：主题变更观察者通知中心
#include "AppTheme.h"        // 阶段B/E：主题应用与配置镜像回写
#include "SettingsWindow.h"  // 设置页独立窗口（全自绘）
#include "UiKit.h"           // 自绘控件套件（查找浮层）
#include "NoticePage.h"      // 错误页/空章页自绘面板
#include "UiScrollBar.h"        // 自绘滚动条（不抢 wx 焦点）
#include "ScrollMarks.h"       // 轨道上的章节分隔刻度（纯几何）
#include "UiMenuBar.h"          // 自绘菜单顶栏 + 主题化右键菜单弹层
#include "ImageViewer.h"        // 插图查看器（点图打开覆盖层查看）
#include "ImgChainProbe.h"     // SIMP-38：down→hit→create→first_paint 时间戳
#include "AccelDefs.h"          // 右键菜单回显快捷键：与加速器表同源
#include "KeyMap.h"              // SIMP-34：阅读作用域单一来源键位表
#include "GotoCommands.h"       // Ctrl+G 跳转（右键「跳转…」）
#include "../Core/Lang.h"    // 语言切换（set_preferred / reload）
#include "../Core/CustomTheme.h"       // 设置页：自定义三色派生
#include "../Core/SystemAppearance.h"  // 设置页：跟随系统深浅色

#include "../Book/TextUtil.h"   // os_path：UTF-8→宽字符路径边界（audit B-03 同源修复）
#include "../Book/Book.h"

#include <atomic>   // P1-B：预取在途计数（峰值并发上限）
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstdlib>
#include <wx/graphics.h>
#include <thread>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <utility>   // std::swap（基帧↔转换缓冲交换）
#include <cstdio>
#include <cstdlib>
#include <cstring>   // P1：基帧 → 工作帧 memcpy
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <wx/app.h>   // B-P1-1：wxTheApp->CallAfter 后台开书完成回投 UI 线程
#include <wx/dcbuffer.h>
#include <wx/rawbmp.h>   // 落屏位图复用：直接写 DIB 像素，免逐帧 wxImage→wxBitmap 构造
#include <wx/utils.h>  // 设置页：打开数据目录

#include "HostImageUtil.h"   // P2-1/P2-5/L8：RGBA→RGB/wxImage 共用助手
#include "BookCache.h"       // metrics_cache：高度表 SQLite 持久化
#include "../Engine/FootnoteNotes.h"   // epub:type 脚注识别/序列化
#include "FootnotePopup.h"             // 脚注浮层展示
#include "PgMath.h"          // 分页设计 B：翻页整页 ±1 步进（pgmath::page_step）
#include "../Render/SdlBackend.h"    // SR_PAINT_STATS：DrawProfile（后端无关，RenderInterfaces.h）
#include "../Render/SdlFont.h"       // has_usable_font：字体全不可用时的降级判定
#include "DesignMetrics.h"

namespace ui_portable {

namespace {

// 主题/夜间态指纹：任一影响帧像素的主题字段变化即令像素缓存失效。
// 覆盖 ThemeTokens 的全部 token（kFieldCount 的 static_assert 会挡住新增字段漏登记）。
// 缓存键必须包含它绘制所依赖的每一项颜色，否则只改某个 token 的自定义主题会命中
// 旧栅格，呈现「颜色只对了一部分」的半错状态。
std::uint64_t content_theme_key()
{
    const auto& t = theme::current();
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](std::uint8_t v) { h = (h ^ v) * 1099511628211ull; };
    const auto mix8 = [&mix](const ColorRGBA8& c) {
        mix(c.r); mix(c.g); mix(c.b); mix(c.a);
    };
    const auto mixf = [&mix](const Color4F& c) {
        const float vals[4] = { c.r, c.g, c.b, c.a };
        for (float v : vals) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &v, sizeof(bits));
            mix(static_cast<std::uint8_t>(bits & 0xFFu));
            mix(static_cast<std::uint8_t>((bits >> 8) & 0xFFu));
            mix(static_cast<std::uint8_t>((bits >> 16) & 0xFFu));
            mix(static_cast<std::uint8_t>((bits >> 24) & 0xFFu));
        }
    };
    mix8(t.window_bg); mix8(t.text_primary); mix8(t.text_secondary);
    mix8(t.accent); mix8(t.border); mix8(t.hover_bg); mix8(t.selection_bg);
    mix8(t.find_popup_bg); mix8(t.find_popup_border); mix8(t.find_popup_focus);
    mix8(t.status_bg); mix8(t.accent_soft); mix8(t.track_bg); mix8(t.hit_bg);
    mix8(t.text_muted); mix8(t.rule_strong); mix8(t.surface_sunken);
    mix8(t.danger); mix8(t.warning); mix8(t.success);
    mix8(t.ink_1); mix8(t.ink_2); mix8(t.ink_3); mix8(t.rule_hairline); mix8(t.accent_hit);
    mix8(t.bg_elevated); mix8(t.bg_row_active); mix8(t.focus_ring); mix8(t.shadow_rgb);
    mix8(t.border_control);
    mixf(t.content_bg);
    mix(t.is_dark ? 1u : 0u);
    mix(night_remap_on() ? 1u : 0u);
    return h;
}

// 连续流单元是否已就绪（可视签名用）：ChapterStream 只查窗口池；页族/FXL
// 走按需同步排版，绘制总能补齐 → 恒就绪。
static bool flow_unit_ready(int unit) {
    TabState* a = g_host.active;
    if (!a) return false;
    if (resolve_scroll_mode() != ScrollMode::ChapterStream) return true;
    if (unit == a->cur_spine) return a->doc != nullptr;
    const auto it = a->contStream.find(unit);
    return it != a->contStream.end() && it->second.doc != nullptr;
}

// 连续流基帧可视签名：可视单元集合 + 各自就绪态。邻章 worker 回投会改变它，
// 条带复用据此失效；窗口外章节进出池不改变签名，不会误触发整帧重绘。
static uint64_t flow_view_key() {
    TabState* a = g_host.active;
    if (!a || !stream_scroll_active() || !book_metrics_active()) return 0;
    const flow::Plan viewport_plan =
        flow::plan(a->bookMetrics, stream_global_y(), static_cast<double>(viewport_h_doc()));
    uint64_t h = 1469598103934665603ull;
    for (const flow::Slice& slice : viewport_plan.slices) {
        h = (h ^ static_cast<uint64_t>(slice.unit + 1)) * 1099511628211ull;
        h = (h ^ static_cast<uint64_t>(flow_unit_ready(slice.unit) ? 1u : 0u)) * 1099511628211ull;
    }
    return h;
}

// 基帧元数据统一落账（整帧/单元缓存/带缓存/条带复用共用同一口径）。
static void stamp_base_frame_meta(TabState* a, int w_phys, int h_phys, int w_log, int h_log, float scale)
{
    a->baseFrameW = w_phys;
    a->baseFrameH = h_phys;
    a->baseFrameLogW = w_log;
    a->baseFrameLogH = h_log;
    a->baseFrameScale = scale;
    a->baseFrameDoc = a->doc.get();
    a->baseFrameSpine = a->cur_spine;
    a->baseFrameZoom = a->zoom;
    a->baseFrameScrollY = a->scroll_y;
    a->baseFrameOffsetX = a->offset_x_doc;
    a->baseFrameOffsetY = a->offset_y_doc;
    a->baseFrameThemeKey = content_theme_key();
    a->baseFrameStreamEpoch = a->contStreamEpoch;
    a->baseFrameFlowKey = flow_view_key();
    a->baseFrameValid = true;
}

// 基帧身份：视图/文档/主题任一变化即须走原路径重绘并重建基帧。
bool base_frame_key_current(int w_phys, int h_phys)
{
    if (!g_host.active->baseFrameValid || !g_host.active->doc) return false;
    return g_host.active->baseFrameDoc == g_host.active->doc.get() &&
           g_host.active->baseFrameSpine == g_host.active->cur_spine &&
           g_host.active->baseFrameZoom == g_host.active->zoom &&
           g_host.active->baseFrameScrollY == g_host.active->scroll_y &&
           g_host.active->baseFrameOffsetX == g_host.active->offset_x_doc &&
           g_host.active->baseFrameOffsetY == g_host.active->offset_y_doc &&
           g_host.active->baseFrameThemeKey == content_theme_key() &&
           g_host.active->baseFrameW == w_phys && g_host.active->baseFrameH == h_phys;
}

// C5/C6：流式双栏 / FXL 双文档 spread 已具备槽位矩形反算（selection_hit_rects
// 直接产出客户区坐标），放开基帧快速路径；漫画纯图像槽与竖排仍走原路径。
bool selection_fast_path_ok()
{
    return !reading_comic_spread_active() && !reading_vertical_active();
}

} // namespace

void ensure_doc_target(litehtml::document* doc) {
    if (!doc || !g_host.active->target) return;
    if (auto* pc = dynamic_cast<PortableContainer*>(doc->container())) {
        if (pc != g_host.active->container.get()) pc->set_target(g_host.active->target.get());
    }
}

// 当前文档实际使用的容器（绘制/图片缓存均挂在文档自己的容器上）。worker 预排版
// 文档由独立 PortableContainer 绘制，此时 g_host.active->container 并未加载本章图片，
// 图片浏览/悬停缩略若查它会得到空缓存（图片对话框“无图片”根因）。
PortableContainer* active_doc_container() {
    if (g_host.active->doc) {
        if (auto* pc = dynamic_cast<PortableContainer*>(g_host.active->doc->container()))
            return pc;
    }
    return g_host.active->container.get();
}

// 预解码视野下方一段（下一页）的图片：后台线程解码进暂存，翻页绘制直接取用，
// 避免大扫描页翻页时在 UI 线程同步解码数百毫秒。节流 250ms 且仅在滚动位置变化时触发。
static void prefetch_ahead_images() {
    if (!g_host.active->doc || g_host.active->homeActive) return;
    // 注意：worker 文档由它自己的 PortableContainer 绘制（rt_ 仅被改指主 target），
    // 预解码必须挂在该容器上，否则暂存与 draw 的缓存不是同一份。
    auto* pc = dynamic_cast<PortableContainer*>(g_host.active->doc->container());
    if (!pc) pc = g_host.active->container.get();
    if (!pc) return;
    const auto now = std::chrono::steady_clock::now();
    static std::chrono::steady_clock::time_point last{};
    // 滚动期间 scroll_y 每帧都变，若把「位置未变」并入早退条件，整棵元素树扫描会
    // 每帧重跑（长章约 2.5ms/帧）。预取只需周期性触发，按时间节流即可。
    if (now - last < std::chrono::milliseconds(200)) {
        return;
    }
    last = now;

    const float vh = viewport_h_doc();
    const float y0 = g_host.active->scroll_y + vh;          // 视野下沿
    const float y1 = y0 + vh * 1.25f;               // 向前看约一页
    int budget = 3;                                 // 每次最多 3 张（并发/内存可控）
    std::function<void(const litehtml::element::ptr&)> walk =
        [&](const litehtml::element::ptr& el) {
            if (!el || budget <= 0) return;
            const char* tag = el->get_tagName();
            if (tag && std::strcmp(tag, "img") == 0) {
                const litehtml::position p = el->get_placement();
                const float top = static_cast<float>(p.y);
                const float bot = top + static_cast<float>(p.height);
                if (bot > y0 && top < y1) {
                    const char* src = el->get_attr("src");
                    if (src && *src) {
                        pc->prefetch_image(src);
                        --budget;
                    }
                }
            }
            for (const auto& c : el->children()) walk(c);
        };
    walk(g_host.active->doc->root());
}

// 镜像同步（displayFrame ← baseFrame）本帧累计耗时（ms），SR_PAINT_STATS 用。
static double g_mirrorMs = 0.0;

// SR_PAINT_STATS / SR_TRACE=perf：滚动帧分段耗时（env 存在才生效）。每帧一行，单位 μs：
//   f        帧号            total    本帧 paint 总耗时
//   scene    begin+背景+正文  bg       画布初始化 + 背景图
//   draw     litehtml 正文     read     Skia 像素读回
//   copy     单元合成 memcpy（g_segCopy 增量）
//   strip    条带平移：基帧 memmove + 新露出条带绘制 + 条带 RGB 转换（g_segStrip 增量）
//   present  落屏（转换 / 上传 / wxBitmap）
//   band     高带命中等级（0 = 未命中）
//   text/img 字形与图片绘制明细；top 上一次 paint_toplevel 总耗时
// 注意：旧的格式化串与实参个数不一致（%s 吃掉了 read_ms），后面的字段全部错位，这里按顺序重写。
// 单帧几何快照（SR_TRACE=perf / SR_PAINT_STATS 时随每帧一行落盘）：
// 版心宽 layout_w 与画布客户宽 canvas_w 的关系决定「版心是否超宽」——固定宽度模式下
// layout_w > 可用宽时 offset_x_doc = 0（从 0 点渲染，右缘靠 pan_x_doc 横向平移可达），
// 视觉上是「左起 + 右侧溢出」。overflow_px / clamped 两个字段让这条分支一眼可辨。
struct FrameGeometry {
    int canvas_w = 0;
    int canvas_h = 0;
    int layout_w = 0;
    float zoom = 1.0f;
    float offset_x = 0.0f;
    float doc_h = 0.0f;
    float scroll_y = 0.0f;
    int overflow_px = 0;
    int clamped = 0;
};

static FrameGeometry frame_geometry_snapshot() {
    FrameGeometry g;
    if (!g_host.active) return g;
    g.canvas_w = g_host.canvas ? std::max(0, g_host.canvas->GetClientSize().x) : 0;
    g.canvas_h = g_host.canvas ? std::max(0, g_host.canvas->GetClientSize().y) : 0;
    g.layout_w = g_host.active->container ? g_host.active->container->layout_width() : 0;
    g.zoom = g_host.active->zoom > 0.0f ? g_host.active->zoom : 1.0f;
    g.offset_x = g_host.active->offset_x_doc;
    g.doc_h = g_host.active->doc_h;
    g.scroll_y = g_host.active->scroll_y;
    const int content_w = static_cast<int>(static_cast<float>(g.canvas_w) / g.zoom + 0.5f);
    if (g.layout_w > content_w) {
        g.overflow_px = g.layout_w - content_w;
        g.clamped = 1;
    }
    return g;
}

// 版心超宽只报一次状态变化（不刷屏），便于现场确认命中的是哪条分支。
static void trace_layout_clamp_once(const FrameGeometry& g) {
    static int last_layout = -1;
    static int last_clamped = -1;
    // 状态键含版心宽：切档（600 → 1008 → 1600）时每档都报一次，只跳过完全相同的重复。
    if (g.layout_w == last_layout && g.clamped == last_clamped) return;
    last_layout = g.layout_w;
    last_clamped = g.clamped;
    const float scaled = static_cast<float>(g.layout_w) * g.zoom;
    const int left_margin = static_cast<int>(static_cast<float>(g.offset_x) * g.zoom + 0.5f);
    const int right_margin = g.canvas_w - left_margin -
                             static_cast<int>(scaled + 0.5f);
    std::fprintf(stderr, "[perf] layout: canvas_w=%d layout_w=%d zoom=%.2f "
                         "content_w=%d overflow_px=%d clamped=%d ox=%.1f "
                         "margin_left=%d margin_right=%d span=%d\n",
                 g.canvas_w, g.layout_w, g.zoom,
                 static_cast<int>(static_cast<float>(g.canvas_w) / g.zoom + 0.5f),
                 g.overflow_px, g.clamped, g.offset_x, left_margin, right_margin,
                 static_cast<int>(scaled + 0.5f));
    std::fflush(stderr);
}

static void paint_stats_log(double auto_ms, double dc_ms, double begin_ms, double bg_ms,
                            double doc_ms, double read_ms, double present_ms, int band) {
    static const bool enabled = [] {
        if (std::getenv("SR_PAINT_STATS")) return true;
        const char* trace = std::getenv("SR_TRACE");
        return trace && std::strstr(trace, "perf") != nullptr;
    }();
    if (!enabled) return;
    static int frames = 0;
    if (++frames > 4000) return;
    static FILE* fp = nullptr;
    static bool opened = false;
    if (!opened) {
        opened = true;
        fp = plat::fopen_utf8(settings_dir() + "paint_stats.txt", "wb");
    }
    if (!fp) return;
    static const auto t_start = std::chrono::steady_clock::now();
    const double ts = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t_start)
                          .count();
    // 分段计数器每帧取增量：本帧没走那条路径时增量为 0，正是我们要的分布。
    static std::uint64_t copyUs = 0, stripUs = 0;
    static bool haveBaseline = false;
    const std::uint64_t copyNow = g_segCopy.us.load(std::memory_order_relaxed);
    const std::uint64_t stripNow = g_segStrip.us.load(std::memory_order_relaxed);
    if (!haveBaseline) {
        // 首帧不做差：开书/跳转期间的累计不该算在这一帧头上。
        haveBaseline = true;
        copyUs = copyNow;
        stripUs = stripNow;
    }
    // seg_reset() 会把计数器清零，此时 now < baseline：增量按清零后的全部算。
    const std::uint64_t dCopy = copyNow >= copyUs ? copyNow - copyUs : copyNow;
    const std::uint64_t dStrip = stripNow >= stripUs ? stripNow - stripUs : stripNow;
    copyUs = copyNow;
    stripUs = stripNow;
    const double mirrorMs = g_mirrorMs;   // 镜像同步耗时：读后清零，避免跨帧累加
    g_mirrorMs = 0.0;
    const render::DrawProfile prof = render::take_draw_profile();
    stats::stats_printf(fp, stats::kPaintStatsFormat,
                 frames, auto_ms, dc_ms, begin_ms, begin_ms + bg_ms + doc_ms, bg_ms, doc_ms,
                 read_ms, static_cast<unsigned long long>(dCopy),
                 static_cast<unsigned long long>(dStrip), present_ms, band,
                 prof.text_ms, static_cast<long long>(prof.text_calls),
                 prof.image_ms, static_cast<long long>(prof.image_calls),
                 prof.text_pre_ms, prof.text_blit_ms,
                 mirrorMs,
                 plat::last_direct_lock_ms, plat::last_direct_conv_ms, plat::last_direct_upd_ms,
                 plat::last_toplevel_ms, ts);
    // 文字绘制诊断行：字形数/缓存命中/混合耗时/像素构成（决定要不要治文字光栅）。
    stats::stats_printf(fp, stats::kTextDrawFormat,
                 prof.glyph_blend_ms, prof.glyph_draws, prof.glyph_hits, prof.glyph_misses,
                 prof.glyph_distinct, prof.glyph_solid_px, prof.glyph_alpha_px);
    const FrameGeometry geo = frame_geometry_snapshot();
    stats::stats_printf(fp, stats::kPaintGeometryFormat,
                 geo.canvas_w, geo.canvas_h, geo.layout_w, geo.zoom, geo.offset_x,
                 geo.doc_h, geo.scroll_y, geo.overflow_px, geo.clamped);
    trace_layout_clamp_once(geo);
    // 每帧 flush：诊断路径，几微秒的开销换「进程被强杀也不丢已采样的帧」。
    std::fflush(fp);
}

// ---------------- 场景绘制 & 滚动高带缓存 ----------------
// 高带缓存：按设备像素渲染约 4 屏高的场景位图。带内滚动帧跳过 litehtml 场景
// 绘制（实测 40–60ms/帧），只做整数行拷贝 + 落屏（≈5ms）；平滑滚动同样受益。
// 章界（scroll 越界）、连续带邻页切片、背景图/单页居中偏移等场景不启用。

struct SceneTiming {
    double begin_ms = 0.0;
    double bg_ms = 0.0;
    double draw_ms = 0.0;
};

// 本帧光栅缩放（device px / 逻辑 px）：文档纵向偏移按它对齐到整设备像素。
static float g_paintDsf = 1.0f;

// 文档系纵坐标对齐到整设备像素。滚动条带复用按「整设备行」平移基帧，而整帧重绘
// 若让 litehtml 用分数偏移逐字形取整，两路结果会差 1px：打开菜单/右键菜单触发的
// 整窗重绘看起来就像「页面整体上移一点点」，再点一下画布又贴回去。统一对齐后
// 任何一次重绘都落在同一像素网格。
float snap_doc_y(float y_doc) {
    const float k = host_device_scale();
    if (!(k > 0.0f)) return y_doc;
    return static_cast<float>(std::round(static_cast<double>(y_doc) * k) / k);
}

// 文档系 → 设备行的换算比（zoom × 本次绘制的内容缩放）。条带绘制与整帧绘制
// 共用同一比例，切片裁剪带与绘制偏移才能落在同一设备行网格上。
float host_device_scale() {
    return g_host.active->zoom * g_paintDsf;
}

// 把当前场景（背景 + E1 专用分支 + 正文 + 连续带邻页 + 图片预取）绘制到离屏
// target（begin/end 内部完成）。w/h 为逻辑窗口（或高带窗口）尺寸。
static SceneTiming paint_scene_to_target(int w, int h, int w_phys, int h_phys, float dsf) {
    g_paintDsf = dsf;
    SceneTiming tm;
    auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    const auto t_begin = std::chrono::steady_clock::now();
    // clear=false：帧首随即整幅 clear_background，省掉 begin 里的全缓冲清零。
    g_host.active->target->begin(w_phys, h_phys, false);
    const auto t_begun = std::chrono::steady_clock::now();
    const auto& tok = theme::current();
    g_host.active->target->clear_background({
        static_cast<std::uint8_t>(tok.content_bg.r * 255.0f),
        static_cast<std::uint8_t>(tok.content_bg.g * 255.0f),
        static_cast<std::uint8_t>(tok.content_bg.b * 255.0f),
        255
    });
    // 先下发光栅（DPI）缩放，再下发 zoom 变换；后端矩阵为两者相乘。
    g_host.active->target->set_raster_scale(dsf, dsf);
    // 中西文间隙（默认 0 = 关）：只改绘制笔位，版式宽度不变，因此不需要重排。
    // 绘制热路径只读状态快照（不读 g_cfg、不自己算）：间隙的唯一出口在
    // reading::cjk_latin_gap_px，测量/绘制/失效三处共用同一口径。
    g_host.active->target->set_cjk_latin_spacing(
        reading::cjk_latin_gap_px(reading_state().values));

    // N3：背景图层——处在文档内容层之下。变换只乘光栅缩放（不随 zoom/滚动平移），
    // 文档内容随后在 zoom 变换下绘制。夜间模式：重映射只作用文档内容色，背景图
    // 不反相，仅额外叠加压暗系数（见下方 dim 计算）。
    g_host.active->target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    ensure_bg_image();
    if (!g_host.bgCacheRgba.empty()) {
        const int iw = g_host.bgCacheW;
        const int ih = g_host.bgCacheH;
        const std::size_t stride = static_cast<std::size_t>(iw) * 4;
        const float vw = static_cast<float>(w);
        const float vh = static_cast<float>(h);
        const int mode = std::clamp(g_cfg.bg_image_mode, 0, 2);

        if (mode == 0) {
            // 平铺：复用 B-1 repeat 通道（合成 layer：border/clip = 视口，
            // origin_box = 图块原始尺寸；repeat 双轴平铺）。
            litehtml::background_layer layer;
            layer.border_box = { 0, 0, vw, vh };
            layer.clip_box   = { 0, 0, vw, vh };
            layer.origin_box = { 0, 0, static_cast<float>(iw), static_cast<float>(ih) };
            layer.repeat = litehtml::background_repeat_repeat;
            g_host.active->target->draw_image(layer, "sr-bg-image",
                g_host.bgCacheRgba.data(), stride, iw, ih,
                render::ScaleContext::Background);
        } else if (mode == 1) {
            // 拉伸：整幅填满视口。原图直接交给后端（Background = 全程双线性），
            // 不再在 App 层预缩放到 DIP —— 那样会被后端再按 dsf 最近邻放大一次。
            g_host.active->target->draw_image_rgba(0.0f, 0.0f, vw, vh,
                g_host.bgCacheRgba.data(), stride, ih,
                render::ScaleContext::Background);
        } else {
            // 居中：原始尺寸居中；图大于视口时退化拉伸，避免越出可视域。
            const float dw = static_cast<float>(iw);
            const float dh = static_cast<float>(ih);
            if (dw > vw || dh > vh) {
                g_host.active->target->draw_image_rgba(0.0f, 0.0f, vw, vh,
                    g_host.bgCacheRgba.data(), stride, ih,
                    render::ScaleContext::Background);
            } else {
                g_host.active->target->draw_image_rgba((vw - dw) * 0.5f, (vh - dh) * 0.5f,
                    dw, dh, g_host.bgCacheRgba.data(), stride, ih,
                    render::ScaleContext::Background);
            }
        }

        // 压暗遮罩：基础 dim（用户设定）+ 夜间叠加 0.25，钳到 0..1；黑色半透明覆盖。
        float dim = std::clamp(g_cfg.bg_image_dim, 0.0f, 1.0f);
        if (night_remap_on()) dim = std::clamp(dim + 0.25f, 0.0f, 1.0f);
        const std::uint8_t dimA = static_cast<std::uint8_t>(dim * 255.0f + 0.5f);
        g_host.active->target->fill_rect(0.0f, 0.0f, vw, vh, { 0, 0, 0, dimA });
    }

    // E1：F6 漫画/PDF 双页、F18 竖排走专用绘制分支（内部自管变换）；
    // 其余走既有 litehtml 文档绘制链。
    bool e1DocDrawn = false;
    if (spread_units_active()) {
        e1DocDrawn = paint_spread_stream(w, h);
    } else if (reading_comic_spread_active()) {
        e1DocDrawn = paint_comic_spread(w, h);
    } else if (reading_fxl_spread_active()) {
        e1DocDrawn = paint_fxl_spread(w, h);
    } else if (reading_vertical_active()) {
        e1DocDrawn = paint_vertical_reading(w, h);
    } else if (reading_flow_spread_active()) {
        e1DocDrawn = paint_flow_spread(w, h);
    }

    const auto t_bg = std::chrono::steady_clock::now();
    // 连续流（ChapterStream / PagedStack / FxlStack）：flow::plan 切片表是唯一几何
    // 来源，锚点章与后续章同一份 y/clip；不能走计划时（高度表未就绪/表为空/
    // 单页纵偏移帧）回退下面的单文档绘制。
    if (!e1DocDrawn && g_host.active->doc && paint_flow_slices(w, h)) {
        prefetch_ahead_images();
    } else if (!e1DocDrawn && g_host.active->doc) {
        // worker 文档由其创建容器绘制：绘制前把该容器 rt_ 指回主 target。
        ensure_doc_target(g_host.active->doc.get());
        // 文档层：zoom 变换下发后再绘制正文。
        g_host.active->target->set_transform_scale(g_host.active->zoom, g_host.active->zoom, 0.0f, 0.0f);

        // 版心居中：clip 用屏幕可见区（宽=画布宽，除 zoom 转回文档系）。旧口径误用
        // 版心宽 layout_w/zoom——clip 处于屏幕坐标系，offX≠0 时（宽窗版心居中）会把
        // 居中内容裁剩左缘一条、CSS 根背景传播只铺到版心宽处（宽窗右侧空白根因）。
        litehtml::position clip{
            0.0f, 0.0f,
            static_cast<float>(w) / g_host.active->zoom,
            static_cast<float>(h) / g_host.active->zoom
        };
        // draw(hdc, x, y, clip)：hdc 槽未用；x=版心偏移，y=-scroll_y + 单页居中偏移。
        // offset_y_doc 仅 Single + Paged 页族书非零，其余模式恒 0（行为不变）。
        // 版心硬裁剪：超出版心（含宽表/长行/固定宽元素）不向两侧渗漏；窄窗下
        // 版心保持 document_width 被右缘裁掉而不改排版宽。
        const float colW = g_host.active->container
            ? static_cast<float>(std::max(1, g_host.active->container->layout_width()))
            : static_cast<float>(w) / g_host.active->zoom;
        litehtml::position colClip{
            g_host.active->offset_x_doc, 0.0f, colW,
            static_cast<float>(h) / g_host.active->zoom
        };
        litehtml::border_radiuses noRadii;
        g_host.active->target->push_clip(colClip, noRadii);
        g_host.active->doc->draw(0, g_host.active->offset_x_doc,
                         snap_doc_y(-g_host.active->scroll_y + g_host.active->offset_y_doc),
                         &clip);
        g_host.active->target->pop_clip();
        prefetch_ahead_images();
    }
    g_host.active->target->end();
    const auto t_end = std::chrono::steady_clock::now();
    tm.begin_ms = ms(t_begun - t_begin);
    tm.bg_ms = ms(t_bg - t_begun);
    tm.draw_ms = ms(t_end - t_bg);
    return tm;
}

bool band_cache_eligible() {
    if (!g_host.active->doc || g_host.active->homeActive) return false;
    // 合成页（错误页 / 空章：无 book）不做带缓存：它没有邻页切片，带烘焙只会把
    // 离屏目标拉高到 4 屏（实测 1260×3572 = 893×4），页面本身仍是单屏内容。
    if (!g_host.active->book) return false;
    if (!g_host.active->target) return false;
    // P1b 连续流式：带缓存的坐标基准是「带内相对 scroll_y」，而新模型 scroll_y
    // 语义已变为「视口顶在锚点章内的偏移」，基准不再一致 → 连续流式暂不走带缓存
    // （P2 重建全局坐标条带缓存后恢复）。
    // P1b 连续流式：实测把带缓存用于流式通道是净亏——烘焙要重绘整段（4 屏，
    // 含后续单元），晋升/窗口池变更即重烘，p95 达 480ms，且存在「烘焙时后续
    // 单元未就绪 → 空白帧长期命中」的口径风险。流式通道改由 P2 的按单元条带
    // 缓存解决（单元文档不可变，烘一次可跨晋升复用）。
    if (stream_scroll_active()) return false;
    if (reading_comic_spread_active() || reading_fxl_spread_active() ||
        reading_vertical_active() || reading_flow_spread_active()) return false;
    if (!g_host.bgCacheRgba.empty()) return false;          // 背景图随窗口尺寸拉伸/居中
    if (g_host.active->offset_y_doc != 0.0f) return false;  // 单页居中偏移帧
    return g_host.active->doc_h > 0.0f;
}

// 连续文本书虚拟滚动区间 [vmin, vmax]：三章窗口 prev/cur/next；其余模式按本章。
// 邻章高度走既有 ensure_cont_* 缓存判重（预取命中时只是指针/尺寸比对）。
void band_virtual_bounds(float& vmin, float& vmax) {
    TabState* a = g_host.active;
    vmin = 0.0f;
    vmax = a->doc_h;
    // P1b 连续流式：scroll_y 是锚点章内偏移，合法区间 [0, 锚点章高]。
    if (stream_scroll_active()) return;
    if (!a->book || !continuous_handoff_eligible()) return;
    if (a->cur_spine > 0) vmin = -std::max(0.0f, cont_prev_height());
    if (a->cur_spine + 1 < static_cast<int>(a->book->get_spine().size()))
        vmax = a->doc_h + std::max(0.0f, cont_next_height());
}

static int band_rows_for(int h_phys) {
    return std::min(8192, std::max(h_phys * 4, h_phys + 1));
}

bool band_slot_meta_current(const BandSlotState& b, int w_phys, int h_phys, float dsf) {
    TabState* a = g_host.active;
    if (!(b.valid && b.w == w_phys && b.viewHPhys == h_phys && b.dsf == dsf &&
          b.doc == a->doc.get() && b.spine == a->cur_spine && b.zoom == a->zoom &&
          b.offsetX == a->offset_x_doc && b.offsetY == a->offset_y_doc &&
          b.theme == content_theme_key()))
        return false;
    // 邻章快照也要一致：prev/next 切片像素在烘焙时就固定了，邻章 pending 时
    // 烘出的空白区域若继续命中，会表现为整屏空白直到 resize/主题等外部失效。
    const float nextH = cont_next_height();
    const float prevH = cont_prev_height();
    const void* nextDoc = nextH > 0.0f ? a->contNextDoc.get() : nullptr;
    const void* prevDoc = prevH > 0.0f ? a->contPrevDoc.get() : nullptr;
    return b.nextH == nextH && b.prevH == prevH &&
           b.nextDoc == nextDoc && b.prevDoc == prevDoc;
}

// 覆盖 scroll 视口的已就绪带槽（元数据/渲染上下文一致）。
int band_find_slot(float scroll, float dsf, int w_phys, int h_phys) {
    TabState* a = g_host.active;
    const float scale = a->zoom * dsf;
    if (scale <= 0.0f) return -1;
    const float vh = viewport_h_doc();
    for (int i = 0; i < 2; ++i) {
        const BandSlotState& b = g_host.bands[i];
        if (!band_slot_meta_current(b, w_phys, h_phys, dsf) || b.rows <= 0) continue;
        const float span = static_cast<float>(b.rows) / scale;
        if (scroll >= b.base - 0.01f && scroll + vh <= b.base + span + 0.01f) return i;
    }
    return -1;
}

// 渲染一个带槽：desired_base 为期望带顶（虚拟三章窗口坐标），按 [vmin, vmax-span]
// 钳制；require_view=true 时要求结果覆盖当前视口，否则放弃（调用方回退常规绘制）。
bool band_render_slot(int slot, int w, int h, int w_phys, int h_phys, float dsf,
                             float desired_base, bool require_view) {
    TabState* a = g_host.active;
    const float vh = viewport_h_doc();
    const float scale = a->zoom * dsf;
    if (scale <= 0.0f || !a->target) return false;
    const int rows = band_rows_for(h_phys);
    const float span = static_cast<float>(rows) / scale;
    float vmin = 0.0f, vmax = a->doc_h;
    band_virtual_bounds(vmin, vmax);
    const float base = std::clamp(desired_base, vmin, std::max(vmin, vmax - span));
    if (require_view &&
        (a->scroll_y < base - 0.01f || a->scroll_y + vh > base + span + 0.01f))
        return false;
    BandSlotState& b = g_host.bands[slot];
    const int band_log_h = std::max(h, static_cast<int>(std::lround(rows / dsf)));
    // 带窗口以 base 为 scroll 原点绘制：文档/邻页切片的几何全部跟随 scroll_y。
    const float saved = a->scroll_y;
    a->scroll_y = base;
    paint_scene_to_target(w, band_log_h, w_phys, rows, dsf);
    a->scroll_y = saved;
    const auto& rgba = a->target->rgba();
    if (rgba.size() < static_cast<std::size_t>(w_phys) * rows * 4) return false;
    if (!b.image.Ok() || b.image.GetWidth() != w_phys || b.image.GetHeight() != rows)
        b.image.Create(w_phys, rows);
    if (!b.image.GetData()) return false;
    host_image::rgba_to_rgb_into(rgba.data(), w_phys, rows, b.image.GetData());
    b.w = w_phys;
    b.rows = rows;
    b.base = base;
    b.viewHPhys = h_phys;
    b.dsf = dsf;
    b.doc = a->doc.get();
    b.spine = a->cur_spine;
    b.zoom = a->zoom;
    b.offsetX = a->offset_x_doc;
    b.offsetY = a->offset_y_doc;
    b.theme = content_theme_key();
    // 快照必须取绘制完成后的口径：同步创建路径（页族书）会在绘制中装入邻章，
    // 像素包含它们，快照也要包含。
    b.nextH = cont_next_height();
    b.nextDoc = b.nextH > 0.0f ? a->contNextDoc.get() : nullptr;
    b.prevH = cont_prev_height();
    b.prevDoc = b.prevH > 0.0f ? a->contPrevDoc.get() : nullptr;
    b.valid = true;
    return true;
}


// ============================================================
// P2 按单元条带缓存（页族/FXL 连续流式）
// 单元文档不可变 → 烘一次跨晋升复用；呈现只做整数行拷贝。
// 只服务图像密集的 PagedStack / FxlStack：实测这两类每帧重绘整页大图
// （image_ms ≈ 70ms），文本流式（≈23ms/帧）不走本路径。
// 失效口径：doc 指针 + spine + 书 + 单元高 + 几何（zoom/偏移/dsf/物理宽）+ 主题键。
// 已知取舍：文档内容若被 :hover 原地改写不会触发重烘（图像页极少出现）。
// ============================================================
void unit_raster_invalidate() {
    TabState* a = g_host.active;
    if (!a) return;
    for (auto& r : a->unitRasters) r.valid = false;
}

static bool unit_raster_key_current(const UnitRasterState& r, const void* doc, int spine,
                                    float unitH, int w_phys, float dsf) {
    const TabState* a = g_host.active;
    return r.valid && r.doc == doc && r.spine == spine &&
           r.book == a->book.get() &&
           std::fabs(r.unitH - unitH) < 0.01f && r.w == w_phys && r.dsf == dsf &&
           r.zoom == a->zoom && r.offsetX == a->offset_x_doc &&
           r.offsetY == a->offset_y_doc && r.theme == content_theme_key();
}

static UnitRasterState* unit_raster_get(litehtml::document* d, int spine, float unitH,
                                        int w, int w_phys, int h_phys, float dsf) {
    TabState* a = g_host.active;
    if (!d || !a->target || unitH <= 0.0f) return nullptr;
    // SR_NO_UNIT_RASTER=1：关掉「按单元烘焙的条带缓存」，退回每帧实时绘制。
    // 用于 A/B 定位「滚动时文字重复叠影 / 条带错位」是缓存复用问题还是绘制问题
    // （缓存命中时直接 copy 位图，落位错了会看到同一段文字叠多份）。
    if (std::getenv("SR_NO_UNIT_RASTER")) return nullptr;
    for (auto& r : a->unitRasters) {
        if (unit_raster_key_current(r, d, spine, unitH, w_phys, dsf)) {
            r.tick = ++a->unitRasterTick;
            return &r;
        }
    }
    const float scale = a->zoom * dsf;
    if (scale <= 0.0f) return nullptr;
    const long long rows = std::llround(static_cast<double>(unitH) * scale);
    if (rows <= 0 || rows > 3LL * h_phys) return nullptr;   // 超高单元不缓存（内存上限）
    UnitRasterState* slot = nullptr;
    for (auto& r : a->unitRasters) if (!r.valid) { slot = &r; break; }
    if (!slot) {
        slot = &a->unitRasters[0];
        for (auto& r : a->unitRasters) if (r.tick < slot->tick) slot = &r;
    }
    SegScope segBake(g_segBake);
    ensure_doc_target(d);
    {
        SegScope segDraw(g_segBakeDraw);
        a->target->begin(w_phys, static_cast<int>(rows), false);
        const auto& tok = theme::current();
        a->target->clear_background({
            static_cast<std::uint8_t>(tok.content_bg.r * 255.0f),
            static_cast<std::uint8_t>(tok.content_bg.g * 255.0f),
            static_cast<std::uint8_t>(tok.content_bg.b * 255.0f),
            255 });
        a->target->set_transform_scale(a->zoom, a->zoom, 0.0f, 0.0f);
        litehtml::position clip{ 0.0f, 0.0f, static_cast<float>(w) / a->zoom, unitH };
        d->draw(0, a->offset_x_doc, a->offset_y_doc, &clip);
        a->target->end();
    }
    const auto& rgba = a->target->rgba();
    if (rgba.size() < static_cast<std::size_t>(w_phys) * static_cast<std::size_t>(rows) * 4) {
        slot->valid = false;
        return nullptr;
    }
    if (!slot->image.Ok() || slot->image.GetWidth() != w_phys ||
        slot->image.GetHeight() != static_cast<int>(rows))
        slot->image.Create(w_phys, static_cast<int>(rows));
    if (!slot->image.GetData()) { slot->valid = false; return nullptr; }
    {
        SegScope segConv(g_segBakeConv);
        host_image::rgba_to_rgb_into(rgba.data(), w_phys, static_cast<int>(rows),
                                     slot->image.GetData());
    }
    slot->w = w_phys;
    slot->rows = static_cast<int>(rows);
    slot->doc = d;
    slot->book = a->book.get();
    slot->spine = spine;
    slot->unitH = unitH;
    slot->zoom = a->zoom;
    slot->offsetX = a->offset_x_doc;
    slot->offsetY = a->offset_y_doc;
    slot->dsf = dsf;
    slot->theme = content_theme_key();
    slot->tick = ++a->unitRasterTick;
    slot->valid = true;
    return slot;
}

// 落屏位图缓存：复用同一 wxBitmap（DIB 后端，MSW 下由 wxImage 构造）并直接写像素，
// 避免每帧 wxBitmap(wxImage) 重新分配/转换整帧（实测 2.5–5ms/帧，120fps 预算下过大）。
// 「用户所见最后一帧」的唯一维护点：displayFrame 的懒镜像只在这里补齐/维护，
// 调用方不再各自 sync_display_frame() 或各自判 displayMirrorStale。
//   srcFrame == nullptr  → 落 displayFrame（先补齐懒镜像，保证不是陈旧/空白帧）
//   srcFrame != nullptr  → 落外部帧（基帧）；无高亮时把镜像标为待同步
//   withOverlays == true → 有选区/命中时先把源帧拷进 displayFrame 并叠高亮再落屏
static void present_display_frame(wxDC& dc, TabState* a, const wxImage* srcFrame = nullptr,
                                  bool withOverlays = false, float overlayDsf = 1.0f) {
    if (!a) return;
    const wxImage* frame = srcFrame;
    if (withOverlays && srcFrame) {
        const bool hasSel = selection_fast_path_ok() &&
            (text_selection_active() || (a->selection.valid && !a->selection.empty()));
        const bool hasHit = find_hit_highlight_active();
        if (hasSel || hasHit) {
            const int sw = srcFrame->GetWidth(), sh = srcFrame->GetHeight();
            if (!a->displayFrame.Ok() || a->displayFrame.GetWidth() != sw ||
                a->displayFrame.GetHeight() != sh)
                a->displayFrame.Create(sw, sh);
            if (unsigned char* df = a->displayFrame.GetData())
                std::memcpy(df, srcFrame->GetData(), static_cast<std::size_t>(sw) * sh * 3);
            // 顺序：命中在下（浅）、选区在上（深），两者可同时存在。
            if (hasHit) blend_find_hit_highlight(a->displayFrame, overlayDsf);
            if (hasSel) blend_selection_highlight(a->displayFrame, overlayDsf);
            a->displayMirrorStale = false;
            frame = &a->displayFrame;
        } else {
            a->displayMirrorStale = true;
        }
    } else if (!frame) {
        sync_display_frame(a);
        frame = &a->displayFrame;
    } else {
        a->displayMirrorStale = true;
    }
    if (!frame || !frame->Ok() || !frame->GetData()) return;
    const wxImage& frameRef = *frame;
    struct Cache {
        wxBitmap bmp;
        int w = 0, h = 0;
        std::uint64_t seq = 0;
        const void* owner = nullptr;
        bool rawOk = false;
    };
    static Cache cache;
    const int w = frameRef.GetWidth();
    const int h = frameRef.GetHeight();
    if (w <= 0 || h <= 0) return;
    // 直写落屏快速通道：脏区恰为画布且非整窗重绘时，把最终 RGB 帧直写 SDL 表面，
    // 跳过 cache.bmp 拷贝 + DrawBitmap RGB→RGBA 展开 + 软件画布→SDL 全窗转换。
    if (SrPaintCtx* pctx = plat::current_paint_ctx()) {
        wxWindow* cw = pctx->window;
        const bool elig = cw && plat::direct_present_eligible(cw);
        if (elig &&
            plat::direct_present_rgb(cw, frameRef.GetData(), w, h)) {
            // 判据 B 的「真上屏」同步点：SR_PRESENT_SYNC=1 时才真的等（测量臂），
            // 默认 no-op，否则会把帧时间拉长。
            plat::present_sync_now(cw);
            plat::direct_present_commit(cw);
            return;
        }
    }
    const bool sameSlot = cache.bmp.IsOk() && cache.w == w && cache.h == h &&
                          cache.owner == a;
    if (!sameSlot) {
        cache.bmp = wxBitmap(wxImage(w, h, false));
        cache.w = w;
        cache.h = h;
        cache.owner = a;
        cache.seq = 0;
        cache.rawOk = false;
        wxNativePixelData probe(cache.bmp);
        cache.rawOk = static_cast<bool>(probe);
    }
    if (cache.seq != a->displayFrameSeq) {
        cache.seq = a->displayFrameSeq;
        bool written = false;
        if (cache.rawOk) {
            wxNativePixelData pd(cache.bmp);
            if (pd) {
                const unsigned char* src = frameRef.GetData();
                const int stride = pd.GetRowStride();
                auto it = pd.GetPixels();
                unsigned char* base = it.m_ptr;
                using Fmt = wxNativePixelFormat;
                const std::size_t rowSrc = static_cast<std::size_t>(w) * 3;
                if constexpr (Fmt::RED == 0 && Fmt::GREEN == 1 && Fmt::BLUE == 2 &&
                              Fmt::SizePixel == 3) {
                    for (int y = 0; y < h; ++y)
                        std::memcpy(base + static_cast<std::size_t>(y) * stride,
                                    src + static_cast<std::size_t>(y) * rowSrc, rowSrc);
                    written = true;
                } else if constexpr (Fmt::RED == 2 && Fmt::GREEN == 1 && Fmt::BLUE == 0 &&
                                     Fmt::SizePixel == 3) {
                    // 4 像素（12 字节）批量换序：按 3 个 32 位字装载重排，避免逐字节循环。
                    for (int y = 0; y < h; ++y) {
                        unsigned char* d = base + static_cast<std::size_t>(y) * stride;
                        const unsigned char* s = src + static_cast<std::size_t>(y) * rowSrc;
                        int x = 0;
                        for (; x + 4 <= w; x += 4, s += 12, d += 12) {
                            std::uint32_t u0, u1, u2;
                            std::memcpy(&u0, s, 4);
                            std::memcpy(&u1, s + 4, 4);
                            std::memcpy(&u2, s + 8, 4);
                            const std::uint32_t o0 =
                                ((u0 >> 16) & 0xFFu) | (u0 & 0xFF00u) |
                                ((u0 & 0xFFu) << 16) | ((u1 & 0xFF00u) << 16);
                            const std::uint32_t o1 =
                                (u1 & 0xFFu) | ((u0 >> 24) << 8) |
                                ((u2 & 0xFFu) << 16) | ((u1 >> 24) << 24);
                            const std::uint32_t o2 =
                                ((u1 >> 16) & 0xFFu) | (((u2 >> 24) & 0xFFu) << 8) |
                                (((u2 >> 16) & 0xFFu) << 16) |
                                (((u2 >> 8) & 0xFFu) << 24);
                            std::memcpy(d, &o0, 4);
                            std::memcpy(d + 4, &o1, 4);
                            std::memcpy(d + 8, &o2, 4);
                        }
                        for (; x < w; ++x, s += 3, d += 3) {
                            d[0] = s[2];
                            d[1] = s[1];
                            d[2] = s[0];
                        }
                    }
                    written = true;
                }
            }
        }
        if (!written) {
            cache.bmp = wxBitmap(frameRef);
            cache.rawOk = false;
        }
    }
    if (cache.bmp.IsOk()) dc.DrawBitmap(cache.bmp, 0, 0, false);
}

// 命中即整帧落屏；任一可视单元未就绪/超高 → 整帧回退常规绘制（不留半帧）。
bool unit_cache_try_present(wxDC& dc, int w, int h, int w_phys, int h_phys, float dsf) {
    TabState* a = g_host.active;
    if (!a || !a->book || !a->target) return false;
    const ScrollMode mode = resolve_scroll_mode();
    if (mode != ScrollMode::PagedStack && mode != ScrollMode::FxlStack) return false;
    if (!book_metrics_active() || !g_host.bgCacheRgba.empty()) return false;
    const float scale = a->zoom * dsf;
    if (scale <= 0.0f) return false;
    const float vh = viewport_h_doc();
    const double g = stream_global_y();
    int first = -1, last = -1;
    a->bookMetrics.visible_range(g, vh, first, last);
    if (first < 0 || last < first) return false;
    if (!a->baseFrame.Ok() || a->baseFrame.GetWidth() != w_phys ||
        a->baseFrame.GetHeight() != h_phys)
        a->baseFrame.Create(w_phys, h_phys);
    unsigned char* bf = a->baseFrame.GetData();
    if (!bf) return false;

    // 先按主题底色铺满（单元之间的缝隙/未覆盖行不留黑）。
    const auto& tok = theme::current();
    const unsigned char bg[3] = {
        static_cast<unsigned char>(tok.content_bg.r * 255.0f),
        static_cast<unsigned char>(tok.content_bg.g * 255.0f),
        static_cast<unsigned char>(tok.content_bg.b * 255.0f) };
    const std::size_t rowBytes = static_cast<std::size_t>(w_phys) * 3;
    for (int x = 0; x < w_phys; ++x) std::memcpy(bf + static_cast<std::size_t>(x) * 3, bg, 3);
    for (int y = 1; y < h_phys; ++y)
        std::memcpy(bf + static_cast<std::size_t>(y) * rowBytes, bf, rowBytes);

    for (int i = first; i <= last; ++i) {
        float hh = 0.0f;
        litehtml::document* d = stream_unit_doc(i, hh);
        if (!d || hh <= 0.0f) return false;         // 单元未就绪 → 整帧回退
        UnitRasterState* r = unit_raster_get(d, i, hh, w, w_phys, h_phys, dsf);
        if (!r) return false;
        const double top = a->bookMetrics.prefix(i) - g;
        int dstRow = static_cast<int>(std::lround(top * scale));
        int srcRow = 0;
        if (dstRow < 0) { srcRow = -dstRow; dstRow = 0; }
        const int rows = std::min(r->rows - srcRow, h_phys - dstRow);
        if (rows <= 0) continue;
        {
            SegScope segRow(g_segCopy);
            std::memcpy(bf + static_cast<std::size_t>(dstRow) * rowBytes,
                        r->image.GetData() + static_cast<std::size_t>(srcRow) * rowBytes,
                        static_cast<std::size_t>(rows) * rowBytes);
        }
    }

    SegScope segTail(g_segCopy);
    stamp_base_frame_meta(a, w_phys, h_phys, w, h, scale);
    ++a->displayFrameSeq;
    present_display_frame(dc, a, &a->baseFrame, true, dsf);
    return true;
}

static bool band_cache_try_present(wxDC& dc, int w, int h, int w_phys, int h_phys, float dsf) {
    if (!band_cache_eligible()) {
        g_host.bands[0].valid = false;
        g_host.bands[1].valid = false;
        return false;
    }
    TabState* a = g_host.active;
    // 章界不再回退常规路径：虚拟三章窗口内（prev 尾 / 本章 / next 头）照常带内落屏。
    int slot = band_find_slot(a->scroll_y, dsf, w_phys, h_phys);
    if (slot < 0) {
        const int target = !g_host.bands[0].valid ? 0
                         : (!g_host.bands[1].valid ? 1 : g_host.bandRenderSlot);
        const float vh = viewport_h_doc();
        const float scale = std::max(0.001f, a->zoom * dsf);
        const float span = static_cast<float>(band_rows_for(h_phys)) / scale;
        if (!band_render_slot(target, w, h, w_phys, h_phys, dsf,
                              a->scroll_y - (span - vh) * 0.25f, true))
            return false;
        g_host.bandRenderSlot = 1 - target;
        slot = target;
    }
    const BandSlotState& b = g_host.bands[slot];
    const float scale = a->zoom * dsf;
    int row0 = static_cast<int>(std::lround((a->scroll_y - b.base) * scale));
    row0 = std::clamp(row0, 0, std::max(0, b.rows - h_phys));
    const unsigned char* src = b.image.GetData() +
        static_cast<std::size_t>(row0) * static_cast<std::size_t>(w_phys) * 3;
    if (!a->baseFrame.Ok() || a->baseFrame.GetWidth() != w_phys ||
        a->baseFrame.GetHeight() != h_phys)
        a->baseFrame.Create(w_phys, h_phys);
    unsigned char* bf = a->baseFrame.GetData();
    if (!bf) return false;
    const std::size_t bytes = static_cast<std::size_t>(w_phys) * h_phys * 3;
    std::memcpy(bf, src, bytes);
    // 基帧元数据与常规路径同口径：拖拽快速路径 / 高亮混合依赖这些字段。
    stamp_base_frame_meta(a, w_phys, h_phys, w, h, scale);
    ++a->displayFrameSeq;
    present_display_frame(dc, a, &a->baseFrame, true, dsf);
    return true;
}

// 条带滚动帧用懒镜像：只有在需要「用户所见最后一帧」的消费者（测试截图等）
// 读 displayFrame 之前，才把基帧整幅拷过去。
void sync_display_frame(TabState* a)
{
    if (!a || !a->displayMirrorStale) return;
    struct MirrorTimer {
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~MirrorTimer() {
            g_mirrorMs += std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0).count();
        }
    } mirrorTimer;
    if (!a->baseFrame.Ok() || !a->baseFrame.GetData()) return;
    const int w = a->baseFrame.GetWidth();
    const int h = a->baseFrame.GetHeight();
    if (!a->displayFrame.Ok() || a->displayFrame.GetWidth() != w ||
        a->displayFrame.GetHeight() != h)
        a->displayFrame.Create(w, h);
    if (unsigned char* df = a->displayFrame.GetData())
        std::memcpy(df, a->baseFrame.GetData(), static_cast<std::size_t>(w) * h * 3);
    a->displayMirrorStale = false;
}

// 连续文本流滚动条带复用：每帧只重绘滚动后新露出的那条像素带，其余行从上一帧
// 基帧按整数设备行 memmove 平移（实测整帧重绘 ≈23ms，其中文本 blit ≈19ms；
// 条带仅几行文本，帧耗时降到 16.7ms 预算内）。失效/回退口径：
//   非流式模式 / 背景图 / 单页居中偏移 / 选区拖拽 / 基帧元数据（文档、章、
//   缩放、物理缩放、逻辑尺寸、版心偏移、主题、邻章窗口 epoch）任一变化 /
//   行位移 0 或超过条带容量 → 回退整帧绘制。
// 已知取舍：position:fixed 元素按绘制目标顶定位，条带内会贴条带顶（与带缓存同）；
// 文档内图片异步解码完成的刷新帧 scroll 未变（行位移 0）走整帧，会自愈。
static bool stream_strip_try_present(wxDC& dc, int w, int h, int w_phys, int h_phys, float dsf) {
    TabState* a = g_host.active;
    const bool stripTrace = std::getenv("SR_PAINT_TRACE") != nullptr;
    if (!a || !a->doc || !a->target || !stream_scroll_active()) {
        if (stripTrace) std::fprintf(stderr, "[strip] no stream=%d\n", a ? (int)stream_scroll_active() : -1);
        return false;
    }
    if (!g_host.bgCacheRgba.empty()) return false;
    if (a->offset_y_doc != 0.0f) return false;
    if (a->selDragging) return false;
    if (spread_units_active() || reading_comic_spread_active() ||
        reading_fxl_spread_active() || reading_vertical_active() ||
        reading_flow_spread_active())
        return false;
    const float scale = a->zoom * dsf;
    if (!(scale > 0.0f)) return false;
    if (!a->baseFrameValid || !a->baseFrame.Ok()) return false;
    if (a->baseFrameW != w_phys || a->baseFrameH != h_phys ||
        a->baseFrameLogW != w || a->baseFrameLogH != h ||
        a->baseFrameScale != scale)
        return false;
    if (a->baseFrameDoc != a->doc.get() || a->baseFrameSpine != a->cur_spine ||
        a->baseFrameZoom != a->zoom ||
        a->baseFrameOffsetX != a->offset_x_doc ||
        a->baseFrameOffsetY != a->offset_y_doc ||
        a->baseFrameThemeKey != content_theme_key()) {
        return false;
    }
    // 可视单元集合/就绪态变化（邻章 worker 回投）也必须重绘：否则条带会把
    // 「当时还未就绪的空白带」当有效像素继续平移命中。
    if (a->baseFrameFlowKey != flow_view_key()) return false;

    // 条带绘制目标容量按 64 设备行分桶（桶数很少 → 表面极少重建），只画实际露出量级。
    const int kStripMax = std::min(h_phys, 384);
    // 基帧顶（baseFrameScrollY）→ 新顶（scroll_y）：向下滚动 scroll_y 增大 → d<0 内容上移。
    const double dExact =
        static_cast<double>(a->baseFrameScrollY - a->scroll_y) * scale + a->stripShiftCarry;
    const int d = static_cast<int>(std::llround(dExact));
    const int ad = std::abs(d);
    if (d == 0 || ad >= h_phys || ad > kStripMax) {
        if (stripTrace) std::fprintf(stderr, "[strip] d=%d ad=%d h=%d max=%d scroll=%.2f baseScroll=%.2f baseValid=%d\n",
            d, ad, h_phys, kStripMax, a->scroll_y, a->baseFrameScrollY, a->baseFrameValid?1:0);
        return false;
    }
    unsigned char* bf = a->baseFrame.GetData();
    if (!bf) return false;
    const std::size_t rowBytes = static_cast<std::size_t>(w_phys) * 3;
    // 条带按 32 设备行分桶：桶越小单帧越便宜（帧率越高），表面重建次数仍很少。
    const int stripRows = std::min(kStripMax, ((ad + 31) / 32) * 32);

    // 1) 基帧整数行平移：保留未露出的行。
    if (d > 0) {
        // 内容下移（向上滚动）：d 行新露出在顶部。
        std::memmove(bf + static_cast<std::size_t>(d) * rowBytes, bf,
                     static_cast<std::size_t>(h_phys - d) * rowBytes);
    } else {
        // 内容上移（向下滚动）：ad 行新露出在底部。
        std::memmove(bf, bf + static_cast<std::size_t>(ad) * rowBytes,
                     static_cast<std::size_t>(h_phys - ad) * rowBytes);
    }

    // 2) 只渲染条带：目标逻辑高 = stripRows/dsf，临时把 scroll_y 调到条带顶。
    const auto tStart = std::chrono::steady_clock::now();
    const float savedScroll = a->scroll_y;
    const int stripLog = std::max(1, static_cast<int>(std::ceil(static_cast<float>(stripRows) / dsf)));
    if (d < 0) {
        // 底部条带顶比视口顶低 (h_phys - stripRows) 设备行（严格整数行对齐）。
        a->scroll_y = savedScroll +
            static_cast<float>(h_phys - stripRows) / scale;
    }
    const SceneTiming scene = paint_scene_to_target(w, stripLog, w_phys, stripRows, dsf);
    a->scroll_y = savedScroll;
    const auto tRender = std::chrono::steady_clock::now();
    const auto& rgba = a->target->rgba();
    if (rgba.size() < static_cast<std::size_t>(w_phys) * stripRows * 4) return false;

    // 3) 条带直转 RGB 写进基帧新露出的行（连续行区，无需临时缓冲）。
    if (d > 0) {
        // 顶部条带：目标行 r ↔ 屏幕行 r → 取条带顶部 d 行。
        host_image::rgba_to_rgb_into(rgba.data(), w_phys, d, bf);
    } else {
        host_image::rgba_to_rgb_into(
            rgba.data() + static_cast<std::size_t>(stripRows - ad) * w_phys * 4,
            w_phys, ad,
            bf + static_cast<std::size_t>(h_phys - ad) * rowBytes);
    }
    // 行位移残差留到下一帧累计（有界 ±0.5 设备行，防止多帧漂移）。
    a->stripShiftCarry = static_cast<float>(dExact - d);
    stamp_base_frame_meta(a, w_phys, h_phys, w, h, scale);
    // 条带渲染改写了后端表面且尺寸不同：整帧通道下次必须重新读回/转换。
    g_host.paintHaveSrc = false;
    const auto tCopy = std::chrono::steady_clock::now();
    // 分段计时：本条路径的开销 = 基帧 memmove + 新露出条带绘制 + 条带 RGB 转换。
    // 仅供 SR_PAINT_STATS 的分段分布使用，不影响行为。
    g_segStrip.us.fetch_add(
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                       tCopy - tStart).count()),
        std::memory_order_relaxed);
    g_segStrip.n.fetch_add(1, std::memory_order_relaxed);

    // 落屏统一走 present_display_frame：有选区/命中时由它补齐镜像并叠高亮，
    // 否则直接落基帧并把 displayFrame 标为待同步。
    ++a->displayFrameSeq;
    // 像素所有者只有一个：基帧。窗口表面不再单独平移——表面是跨帧常驻的，
    // 「表面平移 + 基帧平移」两条副本一旦任意一帧不同步（快滚时 scroll 前进
    // 超过已绘制条带、直写失败但表面已移动、失效回退混用），旧行走文字就会
    // 留在表面上并被下一帧继续平移，表现为同一段文字叠好几层（鬼影）。
    // 代价是每帧一次整帧交掉落屏（走 direct_present_rgb 快速通道），
    // 比表面平移多约 1–2ms，但换来「结构上不可能有鬼影」。
    present_display_frame(dc, a, &a->baseFrame, true, dsf);
    const auto tEnd = std::chrono::steady_clock::now();
    auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    // 行栅格取证（SR_ROWGRID_DBG=1，只读）：记「真实 model 位置（分数）」与「本帧实际
    // 显示的位置（整设备行量化后）」，用来判「行抖动」到底是量化卡顿还是来回跳。
    {
        static const bool rowDbg = std::getenv("SR_ROWGRID_DBG") != nullptr;
        if (rowDbg) {
            static FILE* rf = plat::fopen_utf8(settings_dir() + "row_grid.txt", "wb");
            if (rf) {
                const double trueY = static_cast<double>(a->scroll_y);
                const double dispY = static_cast<double>(a->baseFrameScrollY) -
                                     static_cast<double>(d) / static_cast<double>(scale);
                std::fprintf(rf, "t=%.1f true=%.3f disp=%.3f err=%.3f d=%d rows=%d",
                             smooth_now_ms(), trueY, dispY, dispY - trueY, d, stripRows);
                std::fputc(10, rf);
                std::fflush(rf);
            }
        }
    }
    // B 类「白屏」逐帧计数（SR_STRIP_WHITE_DBG=1，只读）：本帧新露出的 |d| 行里，
    // 有多少行是「整行等于正文底色」。行数超过阈值即记一次并（可选）抓该帧窗口图。
    // 说明：窗口底色填充 fill_uncovered_blocks 是另一回事，不作为本条判据。
    {
        static const bool whiteDbg = std::getenv("SR_STRIP_WHITE_DBG") != nullptr;
        if (whiteDbg) {
            const auto& tk = theme::current();
            const int br = static_cast<int>(tk.content_bg.r * 255.0f + 0.5f);
            const int bgc = static_cast<int>(tk.content_bg.g * 255.0f + 0.5f);
            const int bb = static_cast<int>(tk.content_bg.b * 255.0f + 0.5f);
            int y0 = 0, y1 = 0;
            if (d > 0) { y0 = 0; y1 = ad; }
            else { y0 = h_phys - ad; y1 = h_phys; }
            int bgRows = 0;
            for (int y = y0; y < y1; ++y) {
                const unsigned char* row = bf + static_cast<std::size_t>(y) * rowBytes;
                bool all = true;
                for (int x = 0; x < w_phys; ++x) {
                    if (row[x * 3 + 0] != br || row[x * 3 + 1] != bgc || row[x * 3 + 2] != bb) {
                        all = false;
                        break;
                    }
                }
                if (all) ++bgRows;
            }
            static FILE* wf = plat::fopen_utf8(settings_dir() + "strip_white.txt", "wb");
            if (wf) {
                std::fprintf(wf, "t=%.1f d=%d ad=%d stripRows=%d bgRows=%d hit=%d scroll=%.2f",
                             smooth_now_ms() - 0.0, d, ad, stripRows, bgRows,
                             (bgRows >= 8 ? 1 : 0),
                             static_cast<double>(a->scroll_y));
                std::fputc(10, wf);
                std::fflush(wf);
            }
        }
    }
    // 条带帧取证：几何（d / stripRows）连同帧序记进取证环，供把差异行对齐条带边界。
    scroll_trace_record(2, static_cast<float>(a->scroll_y), d, stripRows);
    // 抓「运动中」的条带帧（SR_STRIP_SNAP=<目录前缀>）：只抓前 3 帧，纯旁路不改绘制。
    // 用途：① 削字只能在运动中复现，而抓图钩子在滚动中会被饿死，只能在这里就地读表面。
    {
        static const char* snapDir = std::getenv("SR_STRIP_SNAP");
        if (snapDir) {
            static const int snapMax = [] {
                const char* n = std::getenv("SR_STRIP_SNAP_COUNT");
                return n ? std::clamp(std::atoi(n), 1, 120) : 3;
            }();
            static int snapIdx = 0;
            if (snapIdx < snapMax && g_host.canvas) {
                const std::string path = std::string(snapDir) + "strip_frame_" +
                                         std::to_string(snapIdx) + ".png";
                if (plat::dump_window_png(g_host.canvas, path)) {
                    scroll_trace_record(4, static_cast<float>(a->scroll_y), snapIdx, d);
                    ++snapIdx;
                }
            }
        }
    }
    paint_stats_log(ms(tRender - tStart), 0.0, scene.begin_ms, scene.bg_ms, scene.draw_ms,
                    ms(tCopy - tRender), ms(tEnd - tCopy), 3);
    return true;
}

void scroll_prefetch_schedule() {
    if (!g_host.scrollPrefetchTimer || !g_host.canvas) return;
    if (!g_host.active || !g_host.active->doc) return;
    g_host.prefetchScrollY = g_host.active->scroll_y;
    g_host.prefetchSpine = g_host.active->cur_spine;
    g_host.prefetchDoc = g_host.active->doc.get();
    g_host.scrollPrefetchTimer->StartOnce(180);
}

// ---- moved from wx_portable_host.cpp line 2982 ----
// 单帧绘制耗时记录（on_paint 全路径 RAII）：毫秒，实时/均值/最大/最小。
struct PaintTimer {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~PaintTimer() {
        // 首帧段在此闭合：整帧已画完（含落屏），才叫用户看到第一帧。
        open_trace_paint_done();
        open_first_frame_painted();   // 首帧画完即闭合门控：让路只作用于开书期
        if (imgprobe::on()) {
            imgprobe::log("paint_frame", imgprobe::fmt("n=%lld ms=%.3f viewer=%d",
                                                       plat::paint_count,
                                                       std::chrono::duration<double, std::milli>(
                                                           std::chrono::steady_clock::now() - t0)
                                                           .count(),
                                                       imgview::visible() ? 1 : 0));
        }
        if (!g_host.frameRateEnabled) return;
        const double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count();
        g_host.renderMsLast = static_cast<float>(ms);
        g_host.renderMsSum += ms;
        ++g_host.renderMsFrames;
        g_host.renderMsAvg = static_cast<float>(
            g_host.renderMsSum / static_cast<double>(g_host.renderMsFrames));
        if (g_host.renderMsMax < 0.0f || ms > g_host.renderMsMax)
            g_host.renderMsMax = static_cast<float>(ms);
        if (g_host.renderMsMin < 0.0f || ms < g_host.renderMsMin)
            g_host.renderMsMin = static_cast<float>(ms);
    }
};

// 画布底部提示带（2026-12-22 拍板 C）：瞬时消息贴画布底 8 DIP、水平居中，
// surface 底（不透明）+ 1px border 边 + 圆角 6 DIP，文字 primary，**不做阴影/不做过渡**。
// 它画在画布的 wxPaintDC 上、不创建任何窗口，所以提示带覆盖区域的点击/滚轮/拖选
// 全部照常落到正文（判据 D）。
void on_paint_impl(wxPaintEvent&);   // 定义在下方（提示带叠在它之上）

// 上一帧提示带的矩形（DIP），取证用：判「覆盖面积 <= 画布 3%」。
static int g_toastBandRect[4] = { 0, 0, 0, 0 };
int toast_band_x() { return g_toastBandRect[0]; }
int toast_band_y() { return g_toastBandRect[1]; }
int toast_band_w() { return g_toastBandRect[2]; }
int toast_band_h() { return g_toastBandRect[3]; }
void toast_band_clear()
{
    g_toastBandRect[0] = g_toastBandRect[1] = 0;
    g_toastBandRect[2] = g_toastBandRect[3] = 0;
}

static void paint_toast_band(wxDC& dc, int w, int h, float dsf)
{
    if (!toast_active()) return;
    const theme::ThemeTokens& tk = theme::current();
    wxFont f = g_host.canvas ? g_host.canvas->GetFont() : wxFont();
    f.SetPixelSize(wxSize(0, 12));                 // spec §19.7：12/16
    dc.SetFont(f);
    // spec §19.7（SIMP-75 按 Captain 裁点）：底距状态栏上缘 16、内边距 纵 8 / 横 16、
    // 圆角 8、最大宽 360。画布底边 == 状态栏上缘，所以「距上缘 16」= 距画布底 16。
    const int padX = 16, padY = 8, gapBottom = 16, radius = 8;
    std::string text = toast_text();
    // 超宽按字符边界截断并加省略号（U+2026）。
    const int maxBand = std::max(80, std::min(360, w - 2 * 16));
    const wxString ellipsis = wxString::FromUTF8("\xe2\x80\xa6");
    auto measure = [&dc](const wxString& t) { return dc.GetTextExtent(t).x; };
    wxString shown = wxString::FromUTF8(text.c_str());
    if (!shown.empty() && measure(shown) + 2 * padX > maxBand) {
        size_t keep = shown.length();
        while (keep > 0 && measure(shown.Left(keep) + ellipsis) + 2 * padX > maxBand) --keep;
        shown = shown.Left(keep) + ellipsis;
    }
    const int bandW = std::min(maxBand, measure(shown) + 2 * padX);
    // 行高固定 16（spec §19.7 的 12/16）：带高 = 16 + 上下内边距，不跟字体实际行高漂。
    const int bandH = 16 + 2 * padY;
    const int bandX = std::max(0, (w - bandW) / 2);
    const int bandY = std::max(0, h - gapBottom - bandH);
    // wxDC 的圆角矩形就够：surface 底（不透明）+ 1px border 边，不做阴影。
    dc.SetPen(wxPen(rgba8(tk.rule_strong), 1));
    dc.SetBrush(wxBrush(rgba8(tk.bg_elevated)));     // 抬升面（spec §19.7）
    dc.DrawRoundedRectangle(bandX, bandY, bandW, bandH, radius);
    dc.SetTextForeground(rgba8(tk.text_primary));
    dc.DrawText(shown, bandX + padX, bandY + padY + (16 - dc.GetCharHeight()) / 2);
    g_toastBandRect[0] = bandX;
    g_toastBandRect[1] = bandY;
    g_toastBandRect[2] = bandW;
    g_toastBandRect[3] = bandH;
    (void)dsf;
}

void on_paint(wxPaintEvent& e)
{
    on_paint_impl(e);
    // 提示带叠在已落屏的正文之上（不改正文布局，所以「正文可视高度」不受影响）。
    if (g_host.canvas && toast_active()) {
        wxPaintDC dc(g_host.canvas);
        const wxSize sz = g_host.canvas->GetClientSize();
        paint_toast_band(dc, sz.GetWidth(), sz.GetHeight(),
                         static_cast<float>(g_host.canvas->GetContentScaleFactor()));
    }
    // 目录长标题揭示叠加层：与提示带同一套（画在画布 DC 上、不建窗口、不吃事件）。
    // 坐标换算：目录面板客户区原点 → 画布客户区原点，两个都是同一个顶层窗的子窗。
    if (g_host.canvas && g_host.toc && g_host.toc->TipOverlayActive()) {
        wxPaintDC dc(g_host.canvas);
        const wxSize sz = g_host.canvas->GetClientSize();
        dc.SetClippingRegion(0, 0, sz.x, sz.y);
        // 面板坐标 → 画布坐标的偏移（都是同一个顶层窗的子窗）。
        const wxPoint off = g_host.toc->ClientToScreen(wxPoint(0, 0)) -
                            g_host.canvas->ClientToScreen(wxPoint(0, 0));
        g_host.toc->PaintTipOverlay(dc, off);
        dc.DestroyClippingRegion();
    }
}

static wxTimer* g_openRingTimer = nullptr;   // SIMP-97：加载环重绘节拍（仅等待期运行）

void on_paint_impl(wxPaintEvent&) {
    const auto t0 = std::chrono::steady_clock::now();
    if (!g_host.canvas) return;
    PaintTimer paintTimer;
    g_paintFrames.fetch_add(1, std::memory_order_relaxed);
    if (g_host.active) scroll_trace_record(1, static_cast<float>(g_host.active->scroll_y));
    autoscroll_sync();   // F8：开关/速度变化后下一帧即启停定时器（壳层 scroll_timer 为空回调）
    const auto t_auto = std::chrono::steady_clock::now();
    wxPaintDC dc(g_host.canvas);
    const auto t_dc = std::chrono::steady_clock::now();
    const wxSize sz = g_host.canvas->GetClientSize();
    const int w = std::max(1, sz.GetWidth());    // 逻辑 DIP
    const int h = std::max(1, sz.GetHeight());

    // DPI 物理分辨率：缓冲尺寸 = 逻辑 ClientSize × 内容缩放比取整；文字在物理分辨率
    // 下矢量栅格化，避免低分辨率栅格再被显示缩放拉伸糊化。
    const float dsf = static_cast<float>(g_host.canvas->GetContentScaleFactor());
    const int w_phys = std::max(1, static_cast<int>(std::round(static_cast<float>(w) * dsf)));
    const int h_phys = std::max(1, static_cast<int>(std::round(static_cast<float>(h) * dsf)));
    // 排障（SR_ERR_TRACE=1）：错误页几何链路第一跳——进 on_paint 时的真实尺寸，
    // 以及此刻离屏目标是否已被上一帧的条带/高带绘制改成了别的尺寸。
    if (std::getenv("SR_ERR_TRACE") && !g_host.active->book) {
        char tbuf[256];
        std::snprintf(tbuf, sizeof(tbuf), "[errgeo] paint client=%dx%d phys=%dx%d dsf=%.2f doc_h=%.1f scroll=%.1f target=%dx%d\n", w, h, w_phys, h_phys, static_cast<double>(dsf), static_cast<double>(g_host.active->doc_h), static_cast<double>(g_host.active->scroll_y), g_host.active->target ? g_host.active->target->width() : -1, g_host.active->target ? g_host.active->target->height() : -1);
        plat::debug_log(tbuf);
    }

    if (std::getenv("SR_PAINT_TRACE") || std::getenv("SR_DEBUG")) {
        const wxPoint abs = g_host.canvas->ClientToScreen(wxPoint(0, 0));
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "[frame] scroll=%.3f offy=%.2f canvas=%dx%d phys=%dx%d dsf=%.3f abs=%d,%d\n",
                      g_host.active->scroll_y, g_host.active->offset_y_doc, w, h, w_phys, h_phys,
                      dsf, abs.x, abs.y);
        plat::debug_log(buf);
        if (std::getenv("SR_PAINT_TRACE")) std::fputs(buf, stderr);
    }

    // 开书等待期（Doherty：超 400 ms 必须给反馈）：首页不丢，在首页上加一行状态，
    // 首帧内容能画的那一刻才切走（就是原来的 homeActive = false 时机，本笔不改状态机）。
    // 为什么在画布侧而不是状态侧：等待期主线程本来就空着（实测 5 帧、每帧
    // text=0/draw=0），所以这里多画一页正好填上那段白屏，且不会拖慢建档路径。
    const bool openingWait = (!g_host.active->homeActive && open_first_frame_pending() &&
                             !g_host.active->doc && g_host.active->book != nullptr &&
                             g_host.active->lastError.empty()) ||
                            // 取证旋钮：在书已加载后强制进入等待期画面（只测 150/1500 门控）。
                            (std::getenv("SR_FORCE_OPENING_WAIT") != nullptr &&
                             g_host.active->book != nullptr && g_host.active->lastError.empty());

    // 自绘提示页（错误页/空章页）：与主页同口径，不走 litehtml / 目标缓冲。
    if (g_host.active->noticePage != 0) {
        notice::panel().Paint(dc, wxRect(0, 0, w, h), g_host.active->scroll_y,
                              static_cast<double>(dsf));
        return;
    }

    // SIMP-72：启动即有目标（argv/拖放/恢复会话）时定时器未触发前还没有 book，同样
    // 属于「打开中」——走下面的骨架，不画首页面板（首页数据也还没读）。
    const bool startupWait = g_host.startupOpening && !g_host.active->book &&
                             g_host.active->lastError.empty();

    // 自绘主页：不走 Skia 目标缓冲（无 litehtml 文档），直接用画布 DC 绘制整页。
    // SR_STARTUP_HOME_OLD=1（反臂）：等待期也仍画首页+一行（旧行为，用于证明判据能变红）。
    const bool oldHomeArm = std::getenv("SR_STARTUP_HOME_OLD") != nullptr;
    if (g_host.active->homeActive || (openingWait && oldHomeArm)) {
        const auto t_home0 = std::chrono::steady_clock::now();
        home::panel().Paint(dc, wxRect(0, 0, w, h), g_host.active->scroll_y,
                            static_cast<double>(dsf));
        const double homeMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t_home0).count();
        if (std::getenv("SR_HOME_TRACE")) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "[home] paint=%.2fms scale=%.2f doc_h=%.0f w=%d h=%d\n",
                          homeMs, dsf, g_host.active->doc_h, w, h);
            plat::debug_log(buf);
            std::fputs(buf, stderr);
        }
        if (!openingWait && g_openRingTimer && g_openRingTimer->IsRunning()) g_openRingTimer->Stop();
        if (openingWait) {
            // SIMP-97（reading-view-plan §二.4）：等待期反馈按 150 ms / 1500 ms 门控——
            // <150 不出任何东西；≥150 出 14 DIP 细环（§18.2，描边 1.5，800 ms/圈）；
            // ≥1500 再出「正在打开《…》…」一行（环在文案左 8 DIP）。reduce-motion 下停转。
            double waitMs = open_wait_elapsed_ms();
            if (const char* fake = std::getenv("SR_OPEN_WAIT_FAKE_MS"))
                waitMs = std::atof(fake);
            const bool reduce = plat::ui_reduce_motion();
            const bool wantRing = waitMs >= 150.0;
            if (g_host.canvas && !reduce && (openingWait)) {
                if (!g_openRingTimer) {
                    g_openRingTimer = new wxTimer(g_host.canvas, wxID_HIGHEST + 118);
                    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) {
                        if (g_host.canvas) g_host.canvas->Refresh(false);
                    }, wxID_HIGHEST + 118);
                }
                if (!wantRing && !g_openRingTimer->IsRunning()) {
                    // 150 ms 之前也要有一次唤醒：到点把环画出来。
                    g_openRingTimer->Start(std::max(1, static_cast<int>(150.0 - waitMs) + 1), true);
                } else if (wantRing && !g_openRingTimer->IsRunning()) {
                    g_openRingTimer->Start(60);
                }
            } else if (!wantRing && g_openRingTimer && g_openRingTimer->IsRunning()) {
                g_openRingTimer->Stop();
            }
            if (wantRing) {
                wxString name = wxString::FromUTF8(g_host.active->title.c_str());
                const int dot = name.Find(wxT('.'), true);
                if (dot > 0) name = name.Left(static_cast<std::size_t>(dot));
                const wxString line = wxString::FromUTF8("正在打开《") + name + wxString::FromUTF8("》…");
                const bool showText = waitMs >= 1500.0;
                const int ringD = 14;
                int tx = 0, ty = 24;
                int textW = 0, textH = 0;
                if (showText) {
                    dc.SetFont(uikit::FontPx(17));
                    const wxSize ts = dc.GetTextExtent(line);
                    textW = ts.x;
                    textH = ts.y;
                    const int total = ringD + 8 + textW;
                    tx = std::max(0, (w - total) / 2) + ringD + 8;
                }
                const int ringX = showText ? std::max(0, (w - (ringD + 8 + textW)) / 2)
                                           : std::max(0, (w - ringD) / 2);
                const int ringY = 24 + std::max(0, (textH - ringD) / 2);
                const double cx = ringX + ringD / 2.0;
                const double cy = ringY + ringD / 2.0;
                const double r = (ringD - 1.5) / 2.0;
                const double phase = reduce ? 0.0
                    : std::fmod(waitMs / 800.0, 1.0) * 2.0 * 3.14159265358979323846;
                // SdlCompat 的 wxGraphicsPath 没有 AddArc：用 24 段折线画 270° 弧。
                if (wxGraphicsContext* gc = wxGraphicsContext::Create(dc)) {
                    gc->SetPen(wxPen(uikit::Col(theme::current().text_secondary), 2));
                    const int seg = 24;
                    double px = cx + r * std::cos(phase);
                    double py = cy + r * std::sin(phase);
                    for (int i = 1; i <= seg; ++i) {
                        const double a = phase + 1.5 * 3.14159265358979323846 *
                                                     static_cast<double>(i) / seg;
                        const double nx = cx + r * std::cos(a);
                        const double ny = cy + r * std::sin(a);
                        gc->DrawLine(px, py, nx, ny);
                        px = nx;
                        py = ny;
                    }
                    delete gc;
                }
                if (showText) {
                    dc.SetTextForeground(uikit::Col(theme::current().text_secondary));
                    dc.SetBackgroundMode(wxBRUSHSTYLE_TRANSPARENT);
                    dc.DrawText(line, tx, ty);
                }
            }
        }
        g_paintHome.fetch_add(1, std::memory_order_relaxed);
        paint_stats_log(0.0, 0.0, 0.0, 0.0, 0.0, homeMs, 0.0, 3);
        return;
    }

    // 打开中骨架（SIMP-72 启动直开 / 开书等待期）：window_bg 铺底 + 一行状态，
    // 不调用 home::panel().Paint，不弹窗、不遮罩、不加框（ui-design-rules §1/§2）。
    if (openingWait || startupWait) {
        const auto t_skel0 = std::chrono::steady_clock::now();
        dc.SetBackground(wxBrush(uikit::Col(theme::current().window_bg)));
        dc.Clear();
        const std::string& title = g_host.active->book ? g_host.active->title
                                                       : g_host.startupOpeningTitle;
        wxString name = wxString::FromUTF8(title.c_str());
        const int dot = name.Find(wxT('.'), true);
        if (dot > 0) name = name.Left(static_cast<std::size_t>(dot));
        const wxString line = name.empty()
            ? wxString::FromUTF8("正在打开…")
            : wxString::FromUTF8("正在打开《") + name + wxString::FromUTF8("》…");
        dc.SetTextForeground(uikit::Col(theme::current().text_secondary));
        dc.SetFont(uikit::FontPx(17));
        dc.SetBackgroundMode(wxBRUSHSTYLE_TRANSPARENT);
        const wxSize ts = dc.GetTextExtent(line);
        dc.DrawText(line, std::max(0, (w - ts.x) / 2), 24);
        const double skelMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t_skel0).count();
        if (std::getenv("SR_HOME_TRACE")) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "[open] skeleton=%.2fms scale=%.2f w=%d h=%d\n",
                          skelMs, dsf, w, h);
            plat::debug_log(buf);
            std::fputs(buf, stderr);
        }
        paint_stats_log(0.0, 0.0, 0.0, 0.0, 0.0, skelMs, 0.0, 5);
        return;
    }

    // P1 拖拽快速路径：基帧有效 + 拖动态 + 模式安全 → 跳过 doc->draw / 背景图 /
    // RGBA 读回 / 下一页绘制，只做一次基帧 memcpy + 高亮矩形 alpha 混合后落屏。
    if (g_host.active->selDragging && g_host.active->baseFrameValid &&
        base_frame_key_current(w_phys, h_phys) && selection_fast_path_ok() &&
        g_host.active->baseFrame.Ok()) {
        if (!g_host.active->displayFrame.Ok() || g_host.active->displayFrame.GetWidth() != w_phys ||
            g_host.active->displayFrame.GetHeight() != h_phys)
            g_host.active->displayFrame.Create(w_phys, h_phys);
        if (unsigned char* dst = g_host.active->displayFrame.GetData()) {
            // P1：选区增量重绘。band 有效且正文像素未变时只拷这一带、只在这一带落屏；
            // 任何一项不满足（band 缺失/越界/正文失效/取证开关）都退回整帧 —— 慢一帧但不会错。
            // P2：帧边界解算待决拖动点（在拷贝基帧之前，保证本帧画的是最新选区）。
            flush_selection_pending(false);
            const SelPaintScope scope = g_host.active->selPaintScope;
            const bool forceFull = std::getenv("SR_SEL_FULL_REPAINT") != nullptr;
            const bool useBand = !forceFull && g_host.active->selBandArmable && scope.band &&
                                 !scope.sceneDirty && scope.x0 >= 0 && scope.y0 >= 0 &&
                                 scope.x1 > scope.x0 && scope.y1 > scope.y0 &&
                                 scope.x1 <= w_phys && scope.y1 <= h_phys;
            const unsigned char* src =
                static_cast<const unsigned char*>(g_host.active->baseFrame.GetData());
            if (useBand) {
                const std::size_t rowBytes = static_cast<std::size_t>(w_phys) * 3;
                for (int y = scope.y0; y < scope.y1; ++y) {
                    std::memcpy(dst + static_cast<std::size_t>(y) * rowBytes +
                                    static_cast<std::size_t>(scope.x0) * 3,
                                src + static_cast<std::size_t>(y) * rowBytes +
                                    static_cast<std::size_t>(scope.x0) * 3,
                                static_cast<std::size_t>(scope.x1 - scope.x0) * 3);
                }
                ++g_host.active->selBandFrames;
            } else {
                std::memcpy(dst, src, static_cast<std::size_t>(w_phys) * h_phys * 3);
                ++g_host.active->selFullFrames;
                // 这一帧把 displayFrame 整幅填满 ⇒ 下一次选区变化可以走 band 增量。
                g_host.active->selBandArmable = true;
            }
            // 拖拽快路径自己填好 displayFrame（含高亮）→ 镜像已是最新。
            g_host.active->displayMirrorStale = false;
            if (find_hit_highlight_active())      // v7：拖拽帧上也保留命中高亮
                blend_find_hit_highlight(g_host.active->displayFrame, dsf);
            const wxRect bandRect(scope.x0, scope.y0, scope.x1 - scope.x0,
                                  scope.y1 - scope.y0);
            blend_selection_highlight_clip(g_host.active->displayFrame, dsf,
                                           useBand ? &bandRect : nullptr);
            ++g_host.active->displayFrameSeq;
            if (useBand) {
                dc.SetClippingRegion(bandRect);
                present_display_frame(dc, g_host.active);
                dc.DestroyClippingRegion();
            } else {
                present_display_frame(dc, g_host.active);
            }
        }
        g_paintDrag.fetch_add(1, std::memory_order_relaxed);
        maybe_start_paged_prefetch();
        return;
    }

    if (!g_host.active->target) return;

    // ---- P2 按单元条带缓存（页族/FXL 连续）：命中只做整数行拷贝 ----
    if (unit_cache_try_present(dc, w, h, w_phys, h_phys, dsf)) {
        const auto t_end = std::chrono::steady_clock::now();
        auto bms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
        g_paintUnit.fetch_add(1, std::memory_order_relaxed);
        paint_stats_log(bms(t_auto - t0), bms(t_dc - t_auto), 0.0, 0.0, 0.0,
                        bms(t_end - t_dc), 0.0, 2);
        maybe_start_paged_prefetch();
        return;
    }

    // ---- 滚动高带缓存：命中时仅做整数行拷贝 + 落屏，跳过整场景绘制 ----
    if (band_cache_try_present(dc, w, h, w_phys, h_phys, dsf)) {
        const auto t_end = std::chrono::steady_clock::now();
        auto bms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
        g_paintBand.fetch_add(1, std::memory_order_relaxed);
        paint_stats_log(bms(t_auto - t0), bms(t_dc - t_auto), 0.0, 0.0, 0.0,
                        bms(t_end - t_dc), 0.0, 1);
        maybe_start_paged_prefetch();
        return;
    }

    // ---- 连续文本流滚动条带复用：只重绘新露出的像素带 ----
    // SR_NO_STRIP=1：**只读取证**开关，强制走整帧重画（跳过条带复用），用于 A/B 判「陈旧带
    // 是否只由条带路径产生」。默认关闭，关闭时行为与原来完全一致。
    static const bool noStrip = std::getenv("SR_NO_STRIP") != nullptr;
    if (!noStrip && stream_strip_try_present(dc, w, h, w_phys, h_phys, dsf)) {
        g_paintStrip.fetch_add(1, std::memory_order_relaxed);
        maybe_start_paged_prefetch();
        return;
    }

    // SIMP-34 滚动 v2：滚动进行中若条带/带缓存都失效（章界换文档、邻章就绪态变化），
    // **宁可重复上一帧，也不在滚动帧里做整场景重画** —— 实测整场景重画 20–113 ms，
    // 而重复一帧只是「慢半拍」（用户口径：留白是 bug，重复是延迟）。
    // 停下后 scroll_anim_stop(true) 里补一次 Refresh 做完整重画（那时已不在滚动窗口内）。
    // SR_NO_LOOKAHEAD=1 关掉这条（反证用：关掉后 band=0 与峰值帧应当重新出现）。
    static const bool noRepeat = std::getenv("SR_NO_LOOKAHEAD") != nullptr;
    if (!noRepeat && g_host.smoothScroll.active && g_host.active->baseFrameValid &&
        g_host.active->baseFrameThemeKey == content_theme_key()) {
        const auto t_rep = std::chrono::steady_clock::now();
        // displayFrame 可能只是懒镜像未同步（或首次创建时的白缓冲）；由出口按尺寸
        // 创建/补齐再落屏（present_display_frame → sync_display_frame）。
        present_display_frame(dc, g_host.active);
        auto bms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
        g_paintRepeat.fetch_add(1, std::memory_order_relaxed);
        paint_stats_log(bms(t_rep - t0), 0.0, 0.0, 0.0, 0.0, bms(std::chrono::steady_clock::now() - t_rep), 0.0, 4);
        maybe_start_paged_prefetch();
        return;
    }

    g_paintFull.fetch_add(1, std::memory_order_relaxed);
    const SceneTiming scene = paint_scene_to_target(w, h, w_phys, h_phys, dsf);
    const auto t_draw = std::chrono::steady_clock::now();

    const auto& rgba = g_host.active->target->rgba();
    const auto t_read = std::chrono::steady_clock::now();
    if (rgba.size() < static_cast<std::size_t>(w_phys) * h_phys * 4) return;

    // P2：离屏位图缓冲跨帧复用——仅在物理尺寸变化时重建，避免每帧分配堆内存。
    if (!g_host.paintImage.Ok() || g_host.paintW != w_phys || g_host.paintH != h_phys) {
        g_host.paintImage.Create(w_phys, h_phys);
        g_host.paintW = w_phys;
        g_host.paintH = h_phys;
        g_host.paintHaveSrc = false;   // 尺寸变化后强制重新转换
    }
    SegScope segCopy(g_segCopy);
    // P2-1：后端 pixel_sync_count 仅在实际全缓冲同步（premul→straight 读回）时递增；
    // 若本帧后端缓冲未变（重复 on_paint / 帧内重入），跳过 host 侧 RGBA→RGB 全缓冲
    // 遍历，直接复用上次已转换的 paintImage 位图落屏。
    // 注意：pixel_sync_count 是「每个后端目标对象各自」的只增计数，host 的 last
    // 状态必须绑定目标对象。否则开书新建 TabState（换目标）后，新目标的计数可能
    // 与旧目标遗留的 paintLastSync 撞数，本帧被误判为“未变化”，paintImage 仍是
    // 上一目标的旧画面（如主页），落屏后表现为翻页/开书后正文停留在旧帧。
    const std::uint64_t syncCount = g_host.active->target->pixel_sync_count();
    const void* targetId = g_host.active->target.get();
    bool converted = false;
    const bool presTrace = std::getenv("SR_PAINT_TRACE") != nullptr;
    const auto presT0 = std::chrono::steady_clock::now();
    if (host_image::paint_source_changed(g_host.paintHaveSrc, g_host.paintLastSync,
                                         g_host.paintLastSize, syncCount, rgba.size(),
                                         g_host.paintLastTarget, targetId)) {
        unsigned char* dst = g_host.paintImage.GetData();
        host_image::rgba_to_rgb_into(rgba.data(), w_phys, h_phys, dst);
        g_host.paintLastSync = syncCount;
        g_host.paintLastSize = rgba.size();
        g_host.paintLastTarget = targetId;
        g_host.paintHaveSrc = true;
        ++g_host.paintConvertCount;
        converted = true;
    }
    const auto presT1 = std::chrono::steady_clock::now();

    // P1：仅在本帧确实重画时重建"无高亮"基帧（含文档 + 背景 + 相邻页/槽位）。
    // C5/C6：spread 帧同样缓存，供拖拽快速路径复用（槽位反算已支持）。
    if (converted) {
        // 屏幕拷贝归属交换：刚转换好的 paintImage 直接接管为基帧，旧基帧缓冲留给下一帧
        // 转换复用（wxImage 内部是 vector，swap O(1)）；原先 Copy() 每帧多一次全屏拷贝
        // （1080p ≈6MB）。paintW/paintH 必须跟着更新，否则下一帧会按旧尺寸跳过重建。
        std::swap(g_host.paintImage, g_host.active->baseFrame);
        g_host.paintW = g_host.paintImage.GetWidth();
        g_host.paintH = g_host.paintImage.GetHeight();
        g_host.paintHaveSrc = false;   // paintImage 现在是上一帧基帧内容
        g_host.active->stripShiftCarry = 0.0f;
        stamp_base_frame_meta(g_host.active, w_phys, h_phys, w, h,
                              g_host.active->zoom * dsf);
    }
    const auto presT2 = std::chrono::steady_clock::now();

    // 落屏：干净基帧直交 present_display_frame；有选区/命中由它拷贝镜像并叠高亮。
    const wxImage& clean = g_host.active->baseFrameValid ? g_host.active->baseFrame
                                                        : g_host.paintImage;
    const bool hasSel = selection_fast_path_ok() && (text_selection_active() ||
        (g_host.active->selection.valid && !g_host.active->selection.empty()));
    ++g_host.active->displayFrameSeq;
    present_display_frame(dc, g_host.active, &clean, true, dsf);
    {
        const auto t_end = std::chrono::steady_clock::now();
        auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
        paint_stats_log(ms(t_auto - t0), ms(t_dc - t_auto), scene.begin_ms, scene.bg_ms,
                        scene.draw_ms, ms(t_read - t_draw), ms(t_end - t_read), 0);
        if (presTrace) {
            std::fprintf(stderr, "[pres] conv=%.1f basecopy=%.1f present=%.1f %dx%d sel=%d\n",
                         ms(presT1 - presT0), ms(presT2 - presT1), ms(t_end - presT2),
                         w_phys, h_phys, hasSel ? 1 : 0);
            std::fflush(stderr);
        }
        maybe_start_paged_prefetch();
    }
    // 整帧绘制取证（SR_FULL_SNAP=<目录前缀>）：抓前若干张整帧，用来和条带帧对拍——
    // 滚动中若整帧与条带帧的正文相位不同，用户看到的就是「每几帧闪一下」。
    {
        static const char* fullDir = std::getenv("SR_FULL_SNAP");
        if (fullDir && g_host.canvas && g_host.active) {
            static const int fullMax = [] {
                const char* n = std::getenv("SR_FULL_SNAP_COUNT");
                return n ? std::clamp(std::atoi(n), 1, 40) : 12;
            }();
            static int fullIdx = 0;
            if (fullIdx < fullMax) {
                const std::string path = std::string(fullDir) + "full_frame_" +
                                         std::to_string(fullIdx) + ".png";
                if (plat::dump_window_png(g_host.canvas, path)) {
                    scroll_trace_record(5, static_cast<float>(g_host.active->scroll_y), fullIdx, 0);
                    ++fullIdx;
                }
            }
        }
    }
}

} // namespace ui_portable
