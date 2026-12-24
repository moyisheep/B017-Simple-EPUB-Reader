// SelectionAutoScroll.cpp —— 拖选越界自动滚动与选区增量局部刷新（自 HostContract.cpp 拆出）。
#include "../Platform/DebugLog.h"
#include "HostInternal.h"
#include "Cursor.h"
#include "../Platform/StatsFormat.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：截图按设备像素分配位图
#include "../Core/DurationFormat.h"   // C26：时长格式化唯一实现（首页/状态栏总时长）
#include "FlowPlan.h"
#include "../Book/ReadingRecorder.h"   // S1：坏库归档记录（进程级）
#include "JobQueue.h"   // C2：资源预取统一走后台任务队列
#include "ThemeManager.h"   // 阶段D：主题变更观察者通知中心
#include "AppTheme.h"        // 阶段B/E：主题应用与配置镜像回写
#include "SettingsWindow.h"  // 设置页独立窗口（全自绘）
#include "Draw.h"           // 自绘控件套件（查找浮层）
#include "NoticePage.h"      // 错误页/空章页自绘面板
#include "ScrollBar.h"        // 自绘滚动条（不抢 wx 焦点）
#include "ScrollMarks.h"       // 轨道上的章节分隔刻度（纯几何）
#include "MenuBar.h"          // 自绘菜单顶栏 + 主题化右键菜单弹层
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

#include "HostImageUtil.h"   // P2-1/P2-5/L8：RGBA→RGB/widgets::Image 共用助手
#include "BookCache.h"       // metrics_cache：高度表 SQLite 持久化
#include "../Engine/FootnoteNotes.h"   // epub:type 脚注识别/序列化
#include "FootnotePopup.h"             // 脚注浮层展示
#include "PgMath.h"          // 分页设计 B：翻页整页 ±1 步进（pgmath::page_step）
#include "../Render/SdlBackend.h"    // SR_PAINT_STATS：DrawProfile（后端无关，RenderInterfaces.height）
#include "../Render/SdlFont.h"       // has_usable_font：字体全不可用时的降级判定
#include "DesignMetrics.h"


namespace {

// 全局鼠标位置（屏幕坐标），替原来的 wxGetMousePosition()。
widgets::Point current_mouse_pos()
{
    float gx = 0.0f, gy = 0.0f;
    SDL_GetGlobalMouseState(&gx, &gy);
    return widgets::Point(static_cast<int>(gx), static_cast<int>(gy));
}

} // namespace


namespace {

void clipboard_set_text(const std::string& text)
{
    if (text.empty()) return;
    SDL_SetClipboardText(text.c_str());
}

} // namespace

// 宿主局部 id 基址（定时器 / 右键菜单）：避开主菜单 19000+ 段与命令表 5000+ 段。
constexpr int kLocalIdBase = 9000;


namespace ui_portable {

// ---- P1：选区基帧缓存 / 局部刷新辅助 ----
namespace {






// 局部失效：旧包围盒 ∪ 新包围盒，替代整窗 Refresh(false)。
void refresh_selection_region()
{
    if (!g_host.canvas) return;
    widgets::Rect r = g_host.active->lastSelRefreshRect;
    const sel::ViewMapping vm = current_view_mapping();
    if (text_selection_active()) {
        // 字符级：包围盒取本帧命中矩形的客户区并集（矩形列表本身跨滚动有效）。
        for (const sel::Rect& hit : selection_hit_rects()) {
            const sel::Point a = doc_point_to_client(hit.x, hit.y);
            const sel::Point b = doc_point_to_client(hit.x + hit.width, hit.y + hit.height);
            const widgets::Rect cur(static_cast<int>(a.x) - 2, static_cast<int>(a.y) - 2,
                             static_cast<int>(b.x - a.x) + 4, static_cast<int>(b.y - a.y) + 4);
            r = r.empty() ? cur : r.Union(cur);
        }
    } else if (g_host.active->selection.valid && !g_host.active->selection.empty()) {
        const sel::Point a = sel::doc_to_client(g_host.active->selection.top_left().x,
                                                g_host.active->selection.top_left().y, vm);
        const sel::Point b = sel::doc_to_client(g_host.active->selection.bottom_right().x,
                                                g_host.active->selection.bottom_right().y, vm);
        const widgets::Rect cur(static_cast<int>(a.x) - 4, static_cast<int>(a.y) - 4,
                         static_cast<int>(b.x - a.x) + 8, static_cast<int>(b.y - a.y) + 8);
        r = r.empty() ? cur : r.Union(cur);
    }
    r = r.Inflate(4);
    g_host.active->lastSelRefreshRect = r;

    // P1：把「旧 ∪ 新 + 4」这次失效声明成绘制范围（物理像素、画布客户区坐标）。
    // 语义 = SIMP-22 的 ViewPaintScope：kind=Band + scene_dirty=false —— 正文像素与基帧
    // 逐像素相同，只需要重做叠加层。band 缺失/越界/几何变化时调用方退整帧。
    {
        SelPaintScope sc;
        const double dsf = static_cast<double>(plat::ui_scale_factor());
        const int cw = g_host.canvas->client_size().width;
        const int ch = g_host.canvas->client_size().height;
        const int wPhys = std::max(1, static_cast<int>(std::lround(cw * dsf)));
        const int hPhys = std::max(1, static_cast<int>(std::lround(ch * dsf)));
        if (!r.empty() && dsf > 0.0) {
            sc.x0 = std::clamp(static_cast<int>(std::floor(r.x * dsf)), 0, wPhys);
            sc.y0 = std::clamp(static_cast<int>(std::floor(r.y * dsf)), 0, hPhys);
            sc.x1 = std::clamp(static_cast<int>(std::ceil((r.x + r.width) * dsf)), 0, wPhys);
            sc.y1 = std::clamp(static_cast<int>(std::ceil((r.y + r.height) * dsf)), 0, hPhys);
            sc.band = sc.x1 > sc.x0 && sc.y1 > sc.y0;
            sc.sceneDirty = false;
        }
        g_host.active->selPaintScope = sc;
    }
    g_host.canvas->invalidate(&r);
}

// P2：把待决拖动点解算成选区。frame 边界（on_paint）调用一次即可，中间 motion 只更新
// 待决点 —— 「丢中间帧，但最后一次点胜出」。force=true 用于抬起：无论本帧是否已解算过，
// 都用抬起点再解算一次，保证终点等于光标最终位置（不是「接近」）。

// 边缘自动滚动定时器的 id（与菜单/命令 id 不重叠）。
constexpr int kSelScrollTimerId = 1505;

// P2：边缘自动滚动。拖到视口上下 24 DIP 边带内时按侵入深度 ramp（60 px/s ~ 约 2 档），
// 每次 tick 滚一次再用同一个待决点重新解算 —— 选区跟着正文走，不会错位。
widgets::Timer* g_selScrollTimer = nullptr;

void sel_scroll_tick()
{
    TabState* a = g_host.active;
    if (!a || !a->selDragging || a->selScrollSpeed == 0.0f) {
        if (g_selScrollTimer) g_selScrollTimer->stop();
        if (a) a->selScrollSpeed = 0.0f;
        return;
    }
    scroll_by(static_cast<int>(std::lround(a->selScrollSpeed)));
    ++a->selScrollTicks;
    a->selPending = true;
    flush_selection_pending(true);
}

void update_sel_scroll_timer(float speed)
{
    TabState* a = g_host.active;
    if (a) a->selScrollSpeed = speed;
    if (speed == 0.0f) {
        if (g_selScrollTimer) g_selScrollTimer->stop();
        return;
    }
    if (!g_selScrollTimer) {
        // 必须带 owner：SdlCompat 的 wxTimer 派发是 owner->ProcessEventLocally，owner 为空时
        // 直接 continue（`SdlCompatCore.cpp:338-339`）——无 owner 的定时器永远不会 tick。
        // 故意不析构（静态析构顺序不可控）；owner 用画布，绑定也挂在画布上，按 id 过滤。
        g_selScrollTimer = new widgets::Timer(g_host.canvas, kSelScrollTimerId);
        g_selScrollTimer->on_tick = [](int id) {
            if (id == kSelScrollTimerId) sel_scroll_tick();
        };
    }
    if (!g_selScrollTimer->running()) g_selScrollTimer->start(30);
}

} // namespace

// 选区局部刷新与绘制层共用（原匿名空间内，SIMP-39 阶段四去匿名化）。
void flush_selection_pending(bool force)
{
    TabState* a = g_host.active;
    if (!a || !a->selPending) return;
    if (!force && a->selFlushedFrame == a->displayFrameSeq && a->textSel.valid) return;
    a->selPending = false;
    a->selFlushedFrame = a->displayFrameSeq;
    ++a->selFlushCount;
    selection_set_from_points(a->selection.anchor.x, a->selection.anchor.y,
                              a->selPendingDoc.x, a->selPendingDoc.y);
    refresh_selection_region();
}

void selection_refresh_region_ui() { refresh_selection_region(); }
void selection_update_scroll_timer_ui(float speed) { update_sel_scroll_timer(speed); }

} // namespace ui_portable
