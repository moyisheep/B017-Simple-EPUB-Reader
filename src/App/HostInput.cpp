// SIMP-34 重构：从 HostContract.cpp 按域搬出的「输入与键位」块（纯搬移）。
//
// 内容：阅读作用域的键位派发（手势 → 绑定 → 动作）、Esc 优先级链、全屏桥、
// 长按连翻的重复节拍、滚轮加速度与滚轮唯一入口。**没有任何逻辑改动**：
// 块内文本除「块外要用到的几个函数去掉 static（改由 HostInternal.h 声明）」外一字未改。
//
// 搬移前的符号基线见 src/Tests/hostcontract_baseline.txt（206 个符号，拆分前后必须零差异）。

#include "HostInternal.h"
#include "KeyMap.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <string>

namespace ui_portable {

// ============================================================
// 长按连翻（阅读体验清单第 10 条）：翻页/滚行键的重复节拍。
// 首触发延迟 300 ms，之后 33 ms 一次（约 30 Hz；系统键盘重复率没有跨平台读取接口，
// 这里用固定值，口径写在报告里）。松开键立刻停，不产生「松手后多翻一页」的尾巴。
// 节拍用 wxTimer（UI 线程派发），不碰 plat 精确定时器 —— 避免再引入任何
// 「回调线程里停表」的生命周期问题（SIMP-34 F1/F2 的教训）。
// ============================================================
namespace {
constexpr int kRepeatTimerId = wxID_HIGHEST + 91;
constexpr int kRepeatDelayMs = 300;
constexpr int kRepeatIntervalMs = 33;

keymap::Action g_repeatAction = keymap::Action::None;   // None = 没有进行中的长按
long long g_repeatDispatches = 0;   // 重复节拍实际执行次数（测试钩子读数）
bool g_repeatFired = false;   // 首触发是否已经发生（决定下一次用延迟还是固定间隔）
wxTimer* g_repeatTimer = nullptr;
bool g_repeatTickBound = false;

// 哪些动作值得连发：翻页与滚行。定位（Home/End）、搜索、复制、全屏、目录都不连发。
} // namespace

bool repeat_owns_action(keymap::Action a)
{
    switch (a) {
    case keymap::Action::PageNext: case keymap::Action::PagePrev:
    case keymap::Action::LineUp: case keymap::Action::LineDown:
    case keymap::Action::LineLeft: case keymap::Action::LineRight:
        return true;
    default: return false;
    }
}

// ============================================================
// SIMP-34 键位派发：手势在 keymap::table() 里解析，这里只按动作执行。
// 竖排（F18）：方向键/翻页键映射到列轴。vertical-rl 里「向前」是往左（下一列在
// 左边），所以 LEFT = 前进、RIGHT = 后退；一页步长 = 版心宽（与 page_delta 同口径）。
// 返回 true = 该动作被阅读导航消费。
// ============================================================
// Esc 链在本块之后定义（它要看画布之外的窗口/浮层状态）。
bool esc_chain();
bool toggle_fullscreen_bridge();


bool dispatch_reading_action(keymap::Action a)
{
    if (!g_host.active) return false;
    const bool vertical = reading_vertical_active();
    const float pageW = vertical ? vertical_page_width() : 0.0f;
    switch (a) {
    case keymap::Action::PageNext:
        if (vertical) vertical_scroll_by(pageW); else page_delta(+1);
        return true;
    case keymap::Action::PagePrev:
        if (vertical) vertical_scroll_by(-pageW); else page_delta(-1);
        return true;
    case keymap::Action::LineUp:
        if (vertical) vertical_scroll_by(-60.0f); else scroll_by(-40);
        return true;
    case keymap::Action::LineDown:
        if (vertical) vertical_scroll_by(60.0f); else scroll_by(+40);
        return true;
    case keymap::Action::LineLeft:
        if (vertical) { vertical_scroll_by(60.0f); return true; }
        if (pg_is_paged() || fxl_page_active()) { page_delta(-1); return true; }
        return false;
    case keymap::Action::LineRight:
        if (vertical) { vertical_scroll_by(-60.0f); return true; }
        if (pg_is_paged() || fxl_page_active()) { page_delta(+1); return true; }
        return false;
    case keymap::Action::DocTop:
        g_host.active->scroll_y = 0.0f;
        if (g_host.canvas) g_host.canvas->Refresh(false);
        sync_nav();
        return true;
    case keymap::Action::DocBottom: {
        const float vh = viewport_h_doc();
        g_host.active->scroll_y = std::clamp(g_host.active->doc_h, 0.0f,
                                             std::max(0.0f, g_host.active->doc_h - vh));
        if (g_host.canvas) g_host.canvas->Refresh(false);
        sync_nav();
        return true;
    }
    case keymap::Action::FindNext:      find_next_impl(true);   return true;
    case keymap::Action::FindPrev:      find_next_impl(false);  return true;
    case keymap::Action::CopySelection: copy_selection_impl();  return true;
    case keymap::Action::Dismiss:       return esc_chain();
    case keymap::Action::ToggleFullscreen: return toggle_fullscreen_bridge();
    case keymap::Action::RunCommand:
    case keymap::Action::None:
        return false;
    }
    return false;
}

// 阅读作用域的顶层窗口（画布的顶层窗口）。wxTheApp->GetTopWindow() 恒空，不能用。
static wxFrame* reading_frame()
{
    if (!g_host.canvas) return nullptr;
    return wxDynamicCast(wxGetTopLevelParent(g_host.canvas), wxFrame);
}

// 全屏切换的**临时桥**（F11 与 Esc 退出全屏都走这里）。
// 平台实现归 SIMP-17：它的 cmds::Cmd::ToggleFullScreen（3296d278）落进集成后，
// 这里改成调该命令并删掉本函数——不要在两边各留一份切全屏的实现。
//
// 能力判断**不靠返回值瞎猜**：平台层今天对 ShowFullScreen 是空桩（恒 false），
// 所以「切不动」既可能是「不支持」也可能是「这次失败」。第一次尝试的结果记成
// 能力状态（Unknown → Supported/Unsupported），之后按能力走，不再每次试探：
//   Unsupported ⇒ 不做任何事，但 Esc 链仍算处理过（绝不往下掉进「退出应用」）；
//   Supported   ⇒ 真切换，偏好只在真切成功后写（空桩期把 win_fullscreen 写成 0
//                 会擦掉用户设置）。
enum class FsCapability { Unknown, Unsupported, Supported };
FsCapability g_fsCapability = FsCapability::Unknown;

bool toggle_fullscreen_bridge()
{
    wxFrame* frame = reading_frame();
    if (!frame) return false;
    const bool want = !frame->IsFullScreen();
    if (g_fsCapability == FsCapability::Unsupported) {
        set_status_text("fullscreen: platform unsupported (SIMP-17)");
        return false;
    }
    if (frame->ShowFullScreen(want, 0)) {
        g_fsCapability = FsCapability::Supported;
        g_cfg.win_fullscreen = frame->IsFullScreen();
        return true;
    }
    g_fsCapability = FsCapability::Unsupported;
    obs::crumb("fs", "ShowFullScreen refused; marked unsupported");
    obs::log(1, "[fs] platform refused ShowFullScreen (stub); fullscreen marked unsupported");
    set_status_text("fullscreen: platform unsupported (SIMP-17)");
    return false;
}

// ---- Esc 优先级链（唯一入口，顺序固定）----
// 弹层/菜单 → 选区 → 全屏 → 否则不做事。
// 第四步刻意「什么都不做」：Esc 在任何情况下都不许退出应用。
// 弹层各自的 Esc 仍由各自窗口吃；这里是画布拿到 Esc 时的兜底（例如浮层已失焦）。
bool esc_chain()
{
    // 浮层「是否开着」只看它**自己的面板窗口**：findText / paletteText 是常驻的
    // 1px 输入承接器，IsShown() 恒真（2026-12-22 探针抓到的真错：用它当判据会让
    // Esc 永远走这一支，选区那级永远轮不到），所以这里用 findBar / palettePanel。
    if (g_host.findBar && g_host.findBar->IsShown()) { close_find_bar_impl(); return true; }
    if (g_host.palettePanel && g_host.palettePanel->IsShown()) { close_palette_impl(); return true; }
    if (g_host.active &&
        (!g_host.active->selection.empty() || !g_host.active->textSel.empty())) {
        esc_clear_selection();
        return true;
    }
    // 第三级：全屏。判定一律用 IsFullScreen()（真状态），不看返回值。
    // 退出失败**不许静默吞掉**：留日志 + 状态栏非模态提示，然后到此为止
    // （既不继续往下掉，也不退出应用）。
    wxFrame* frame = reading_frame();
    if (frame && frame->IsFullScreen()) {
        toggle_fullscreen_bridge();
        if (frame->IsFullScreen()) {
            obs::crumb("fs", "exit failed");
            obs::log(1, "[fs] exit failed (still fullscreen after Esc)");
            set_status_text("fullscreen: exit failed");
        }
        return true;
    }
    // 第四级：什么都不做。
    return false;
}

// 中性键码 ← wx 键码（wx 边界翻译留在本 TU；accel_wx_keycode 的反向）。
int keymap_neutral_key(int wxKey)
{
    using namespace cmds;
    switch (wxKey) {
    case WXK_F1: return Key_F1;     case WXK_F2: return Key_F2;
    case WXK_F3: return Key_F3;     case WXK_F4: return Key_F4;
    case WXK_F5: return Key_F5;     case WXK_F6: return Key_F6;
    case WXK_F7: return Key_F7;     case WXK_F8: return Key_F8;
    case WXK_F9: return Key_F9;     case WXK_F10: return Key_F10;
    case WXK_F11: return Key_F11;   case WXK_F12: return Key_F12;
    case WXK_LEFT: return Key_Left; case WXK_RIGHT: return Key_Right;
    case WXK_UP: return Key_Up;     case WXK_DOWN: return Key_Down;
    case WXK_HOME: return Key_Home; case WXK_END: return Key_End;
    case WXK_PAGEUP: return Key_PageUp; case WXK_PAGEDOWN: return Key_PageDown;
    case WXK_INSERT: return Key_Insert; case WXK_DELETE: return Key_Delete;
    case WXK_RETURN: return Key_Return; case WXK_TAB: return Key_Tab;
    case WXK_ESCAPE: return Key_Escape;
    default: return wxKey;   // 单字符键直接用 ASCII，与 cmds::Key 约定一致
    }
}

// 由 wx 按键事件造中性手势（含修饰键）。
static cmds::KeyGesture reading_gesture(const wxKeyEvent& e)
{
    cmds::KeyGesture g;
    g.key = keymap_neutral_key(e.GetKeyCode());
    g.ctrl = e.ControlDown();
    g.shift = e.ShiftDown();
    g.alt = e.AltDown();
    return g;
}


namespace {

void repeat_tick(wxTimerEvent&);

void repeat_timer_create()
{
    if (g_repeatTimer || !g_host.canvas) return;
    g_repeatTimer = new wxTimer(g_host.canvas, kRepeatTimerId);
    if (!g_repeatTickBound) {
        g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent& e) { repeat_tick(e); }, kRepeatTimerId);
        g_repeatTickBound = true;
    }
}

void repeat_stop()
{
    g_repeatAction = keymap::Action::None;
    g_repeatFired = false;
    if (g_repeatTimer) g_repeatTimer->Stop();
}

void repeat_tick(wxTimerEvent&)
{
    if (g_repeatAction == keymap::Action::None || !g_host.active) {
        repeat_stop();
        return;
    }
    if (!dispatch_reading_action(g_repeatAction)) {
        repeat_stop();
        return;
    }
    ++g_repeatDispatches;
    if (!g_repeatFired) {
        g_repeatFired = true;
        g_repeatTimer->Start(kRepeatIntervalMs);   // 首触发之后切到固定速率
    }
}

void repeat_begin(keymap::Action a)
{
    if (!repeat_owns_action(a)) return;
    repeat_timer_create();
    if (!g_repeatTimer) return;
    if (g_repeatAction == a && g_repeatTimer->IsRunning()) return;   // 同动作长按只算一次
    g_repeatAction = a;
    g_repeatFired = false;
    g_repeatTimer->Start(kRepeatDelayMs);          // 首触发延迟
}

bool repeat_stop_if(keymap::Action a)
{
    if (g_repeatAction != keymap::Action::None && a == g_repeatAction) {
        repeat_stop();
        return true;
    }
    return false;
}

} // namespace

// 测试钩子读数：重复节拍实际执行次数（长按连翻的判据要数「翻了几次」，
// 不能只看最终位置——位置相同也可能是翻两页再退回一页）。
long long key_repeat_count_for_test() { return g_repeatDispatches; }
void key_repeat_reset_for_test() { g_repeatDispatches = 0; repeat_stop(); }

// ============================================================
// 滚轮步进单一出口：真机滚轮与测试钩子同一条路径。
// 旧实现把这段分支内联在 on_wheel lambda 里，钩子只能直接调 smooth_scroll_wheel，
// 于是「分页翻页 / FXL 翻页」这些语义在取证时永远测不到（钩子看到的只是滚动）。
// step_px 为物理 px，正 = 向下。Ctrl 缩放与 Shift 平移仍由调用方处理。
// ============================================================
// ============================================================
// 滚轮加速度（阅读体验清单第 10 条）：连续快滚时位移递增，单格仍是基准量。
// 口径：相邻两次滚轮间隔 ≤150 ms 视为同一串；一串里前 3 格用基准量，第 4 格起
// 每格 +0.5 倍，上限 3 倍（3:1 的比值足以让长距离快滚明显更快，又不至于失控）。
// 单次事件位移上限 = 一屏（设备像素）——连续滚动里任何一次滚轮都不许跳过整章。
// ============================================================
namespace {
double g_wheelLastMs = 0.0;
int g_wheelBurst = 0;
int g_wheelLastSign = 0;
constexpr double kWheelBurstGapMs = 150.0;
constexpr int kWheelAccelFreeEvents = 3;
constexpr float kWheelAccelMax = 3.0f;

int wheel_accel_scale(int step_px)
{
    const double now = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count();
    const int sign = step_px > 0 ? 1 : -1;
    if (g_wheelLastMs > 0.0 && now - g_wheelLastMs <= kWheelBurstGapMs &&
        sign == g_wheelLastSign) {
        ++g_wheelBurst;
    } else {
        g_wheelBurst = 1;
    }
    g_wheelLastMs = now;
    g_wheelLastSign = sign;
    float factor = 1.0f;
    if (g_wheelBurst > kWheelAccelFreeEvents) {
        factor = std::min(kWheelAccelMax,
                          1.0f + 0.5f * static_cast<float>(g_wheelBurst - kWheelAccelFreeEvents));
    }
    int step = static_cast<int>(std::lround(static_cast<double>(step_px) *
                                            static_cast<double>(factor)));
    // 上限按「文档 px 的一屏」折成物理 px：wheel_step 的入参是物理 px，下游只除 zoom
    // （不再除 dsf），所以这里也不能把 dsf 乘进去，否则会放过 1.25 屏。
    const float vhDoc = viewport_h_doc();
    const float zoom = g_host.active ? g_host.active->zoom : 1.0f;
    const int cap = std::max(40, static_cast<int>(std::lround(
        static_cast<double>(vhDoc) * static_cast<double>(zoom))));
    return std::clamp(step, -cap, cap);
}
} // namespace

// 滚轮加速度的公开出口：只给「连续平滑滚动」这一支用（见 ReadingView.cpp 的
// FlowView/PagedView::wheel）。翻页、竖排列推进、spread 翻页都不该被加速。
int wheel_scroll_delta(int step_px) { return wheel_accel_scale(step_px); }

void wheel_step(int step_px) {
    // SIMP-22：分派下沉到视图（原先这里的六支 if 链按书族拆进 ReadingView.cpp，
    // 每支的语句与顺序逐字保留）。本函数仍是滚轮的唯一入口。
    if (step_px == 0) return;
    // SIMP-22 把分派下沉到视图（active_view().wheel），所以这里不再有六支 if 链。
    // 滚轮加速度在视图层只作用于「连续平滑滚动」那一支：FlowView/PagedView 里调
    // smooth_scroll_wheel 之前过 wheel_scroll_delta()，翻页/竖排那几支不受影响。
    active_view().wheel(step_px);
}

} // namespace ui_portable
