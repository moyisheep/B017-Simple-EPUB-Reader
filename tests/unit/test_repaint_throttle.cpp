// SIMP-79 B6 判据：悬停重绘合并（RepaintThrottle）。
//
// 判据：横扫 20 行、总历时 t 毫秒时，放行的重绘次数 <= ceil(t / 16.7) + 2。
// 反臂：不做合并时同一序列是 20 次（本文件里用「全部放行」的对照计数证明上限会破）。
// 另判：合并不能把最终状态丢掉（末次变化必须在到期后放行一次）。

#include "../App/RepaintThrottle.h"

#include <cmath>
#include <cstdio>
#include <initializer_list>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static int sweep(int spacing_ms, int rows, bool throttle, int64_t& elapsed_ms,
                 bool& pending_at_end)
{
    ui_portable::RepaintThrottle t;
    int passes = 0;
    int64_t now = 10000;
    for (int i = 0; i < rows; ++i) {
        if (!throttle) {
            ++passes;                      // 旧行为：每次变化都 Refresh
        } else if (t.request(now)) {
            ++passes;
        }
        now += spacing_ms;
    }
    elapsed_ms = static_cast<int64_t>(rows - 1) * spacing_ms;
    pending_at_end = t.has_pending();
    // 末次变化必须最终落到一帧上
    if (throttle && t.has_pending()) {
        const bool due = t.due(now + ui_portable::RepaintThrottle::kMinIntervalMs);
        CHECK(due);
        if (due) ++passes;
        pending_at_end = t.has_pending();
    }
    return passes;
}

int main()
{
    const int rows = 20;
    for (int spacing : {1, 4, 8, 16, 33, 50}) {
        int64_t elapsed = 0;
        bool pending = false;
        const int throttled = sweep(spacing, rows, true, elapsed, pending);
        int64_t rawElapsed = 0;
        bool rawPending = false;
        const int unthrottled = sweep(spacing, rows, false, rawElapsed, rawPending);
        const int budget = static_cast<int>(std::ceil(static_cast<double>(elapsed) / 16.7)) + 2;
        std::printf("B6 spacing=%2dms elapsed=%4lldms throttled=%d budget=%d unthrottled=%d\n",
                    spacing, static_cast<long long>(elapsed), throttled, budget, unthrottled);
        CHECK(unthrottled == rows);         // 对照臂：不合并就是 20 次
        CHECK(throttled >= 1);
        CHECK(throttled <= budget);         // 判据
        CHECK(!pending);                    // 末次变化没有丢
        if (spacing < ui_portable::RepaintThrottle::kMinIntervalMs)
            CHECK(throttled < unthrottled); // 密集扫描必须真的被合并
    }

    // 稀疏输入不许被无谓延迟：间隔 >= 16 ms 时每次都要立刻放行
    {
        ui_portable::RepaintThrottle t;
        int passes = 0;
        int64_t now = 0;
        for (int i = 0; i < 10; ++i) {
            if (t.request(now)) ++passes;
            now += 20;
        }
        std::printf("B6 sparse passes=%d/10\n", passes);
        CHECK(passes == 10);
    }

    if (g_fail == 0) std::printf("PASS repaint_throttle\n");
    else std::printf("FAIL repaint_throttle (%d checks)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
