// 兼容层鼠标事件「按下状态」回归：wx 语义里 LeftIsDown()/RightIsDown()/MiddleIsDown()
// 回答的是「此刻这个键是否按着」（拖动中的 MOTION 为真），而平台层只把按键位放进 flags。
// 曾经 set_flags() 不更新 m_leftDown 等成员 ⇒ 真实鼠标下 LeftIsDown() 恒假，
// 所有 `if (!e.LeftIsDown())` 的拖动分支都走「已松开」那条路（选区在第一个 MOTION 就被清掉、
// 中间键平移 / HTML 面板拖选 / 看图平移同时失效）。这里把映射钉死。
#define NOMINMAX
#include "../../src/Platform/SdlCompat/wx/sr_events.h"

#include <cstdio>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
}

int main()
{
    // 1. 拖动中的 MOTION：左键按着 = 真（这正是被修掉的那一处）。
    {
        wxMouseEvent mv(wxEVT_MOTION);
        mv.set_flags(wxMouseEvent::FL_MOTION | wxMouseEvent::FL_LEFT_DOWN);
        check(mv.Moving(), "motion carries FL_MOTION");
        check(mv.LeftIsDown(), "MOTION with FL_LEFT_DOWN reports LeftIsDown");
        check(mv.LeftDown(), "MOTION with FL_LEFT_DOWN reports LeftDown");
        check(mv.Dragging(), "Moving + left down is Dragging");
        check(!mv.RightIsDown() && !mv.MiddleIsDown(),
              "left drag does not claim right/middle down");
    }

    // 2. 抬起之后不再是按下态（否则抬手后第一次移动还会被当成拖动）。
    {
        wxMouseEvent up(wxEVT_LEFT_UP);
        up.set_flags(wxMouseEvent::FL_LEFT_UP);
        check(!up.LeftIsDown(), "LEFT_UP reports LeftIsDown false");
        check(up.LeftUp(), "LEFT_UP reports LeftUp");
        check(!up.Dragging(), "LEFT_UP is not Dragging");
    }

    // 3. 右键 / 中间键同一口径（中间键平移、右键上下文都依赖它）。
    {
        wxMouseEvent rm(wxEVT_MOTION);
        rm.set_flags(wxMouseEvent::FL_MOTION | wxMouseEvent::FL_RIGHT_DOWN);
        check(rm.RightIsDown() && !rm.LeftIsDown(), "right drag maps to RightIsDown only");

        wxMouseEvent mm(wxEVT_MOTION);
        mm.set_flags(wxMouseEvent::FL_MOTION | wxMouseEvent::FL_MIDDLE_DOWN);
        check(mm.MiddleIsDown() && !mm.LeftIsDown(), "middle drag maps to MiddleIsDown only");
    }

    // 4. 无按键的悬停 MOTION 仍是「没按下」，不然悬停会被当成拖动。
    {
        wxMouseEvent hv(wxEVT_MOTION);
        hv.set_flags(wxMouseEvent::FL_MOTION);
        check(!hv.LeftIsDown() && !hv.RightIsDown() && !hv.MiddleIsDown(),
              "plain MOTION reports no button down");
        check(hv.Moving() && !hv.Dragging(), "plain MOTION is moving but not dragging");
    }

    // 5. 修饰键不冒充按键状态。
    {
        wxMouseEvent mv(wxEVT_MOTION);
        mv.set_flags(wxMouseEvent::FL_MOTION | wxMouseEvent::FL_SHIFT);
        check(mv.ShiftDown() && !mv.LeftIsDown(),
              "FL_SHIFT does not imply a pressed mouse button");
    }

    std::printf("mouse_event_state: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
