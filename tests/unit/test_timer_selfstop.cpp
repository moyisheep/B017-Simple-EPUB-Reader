// SIMP-34 F2 反向自证：在定时器回调线程里调 stop_precise_timer 必须立刻返回。
//
// 背景（2026-12-22）：HostChrome::tick 曾在回调线程里停表，plat::stop_precise_timer
// 的 join 语义（等 in_flight 归零）等的是「正在执行回调的自己」⇒ winmm 回调线程自锁。
// 多媒体定时器回调线程是进程级共享的，它一卡，本进程之后所有 timeSetEvent 都不再触发；
// 表象是「滚轮停手约 0.7 s 后彻底不动」，且没有任何错误信息。
//
// 本用例锁三件事（改前必须红、改后必须绿）：
//   1) 回调里 stop 立刻返回（回调线程被自己 join 住 → 3 s 内不返回 → FAIL）；
//   2) 自停之后**另一个**定时器仍然照常触发（这才是用户能感觉到的那一半：
//      winmm 线程一旦陪葬，后续节拍全部静默丢失）；
//   3) 主线程上 stop 仍然是 join 语义（stop 返回后不再有回调进来）。
//
// 失败路径用 std::_Exit 退出：自锁的回调线程不能阻止进程结束，否则这条用例会把
// ctest 挂死而不是判红。
#include "Platform.h"
#include "TimerLifecycle.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace {

std::atomic<std::uintptr_t> g_selfStopId{0};
std::atomic<bool> g_cbEntered{false};
std::atomic<bool> g_stopReturned{false};
std::atomic<int> g_afterTicks{0};

void self_stop_cb(void*)
{
    if (g_cbEntered.exchange(true)) return;   // 只停一次
    const std::uintptr_t id = g_selfStopId.load();
    plat::stop_precise_timer(id);             // ← 在回调线程里停自己
    g_stopReturned.store(true, std::memory_order_release);
}

void after_cb(void*) { g_afterTicks.fetch_add(1); }

int g_failures = 0;

void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++g_failures;
}

bool wait_flag(const std::atomic<bool>& flag, int ms)
{
    const auto t0 = std::chrono::steady_clock::now();
    while (!flag.load(std::memory_order_acquire)) {
        if (std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count() > ms)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

} // namespace

int main()
{
    // 1) 回调线程里停自己：必须立刻返回。
    const std::uintptr_t id = plat::start_precise_timer(4, true, &self_stop_cb, nullptr);
    if (id == 0) {
        std::printf("FAIL start_precise_timer 返回 0（平台精确定时器不可用）\n");
        return 1;
    }
    g_selfStopId.store(id);
    const bool returned = wait_flag(g_stopReturned, 3000);
    check(g_cbEntered.load(), "回调真的被调到了（不是通道没通）");
    if (!returned) {
        std::printf("FAIL stop_precise_timer 在回调线程里自锁（3 s 未返回）\n");
        std::fflush(stdout);
        std::_Exit(1);   // 不能让挂住的回调线程把 ctest 一起挂死
    }
    check(returned, "回调线程里 stop_precise_timer 立刻返回");

    // 2) 自停之后新建的定时器必须照常触发（winmm 回调线程没有陪葬）。
    const std::uintptr_t id2 = plat::start_precise_timer(4, true, &after_cb, nullptr);
    check(id2 != 0, "自停之后还能起新定时器");
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - t0).count() < 600 &&
           g_afterTicks.load() < 3) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const int ticks = g_afterTicks.load();
    std::printf("after_ticks=%d\n", ticks);
    check(ticks >= 3, "自停之后新定时器仍在触发（节拍没有静默停摆）");

    // 3) 主线程停表仍是 join 语义：stop 返回后回调计数不再增长。
    plat::stop_precise_timer(id2);
    const int atStop = g_afterTicks.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const int afterStop = g_afterTicks.load();
    std::printf("ticks_at_stop=%d ticks_after_stop=%d\n", atStop, afterStop);
    check(afterStop - atStop <= 1, "stop 返回后不再有回调进来（join 语义仍成立）");

    std::printf("timer_selfstop: %s\n", g_failures == 0 ? "OK" : "FAILED");
    return g_failures == 0 ? 0 : 1;
}
