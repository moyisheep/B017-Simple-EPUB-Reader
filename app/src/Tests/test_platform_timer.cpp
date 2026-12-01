// ============================================================
// test_platform_timer.cpp —— P2-11 平台精确定时器生命周期 / 并发专项回归
//
// 覆盖两平台一致契约（Win32 winmm 回调线程 / Linux std::thread）：
//   1. periodic 基本触发 + stop 后不再回调；
//   2. stop 同步等待在途回调结束（join 语义，消除 timeKillEvent 后 UAF 窗口）；
//   3. oneshot 触发后自回收，之后 stop 为安全 no-op（幂等，无双重释放）；
//   4. oneshot 触发前 stop 可取消，回调不执行；
//   5. 并发 start/stop/回调压力（多线程反复周期/一次性定时器），无崩溃/无 UAF。
//
// 说明：本测试不依赖 ASan（Windows 构建树默认未开），通过“在途计数 + stop 等待 +
// 幂等摘除 + 压力循环”复现并守住竞态窗口；设计见 docs/render-platform-fixes-2026-11-30.md。
// ============================================================
#include "../Platform/Platform.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

static int g_fail = 0;
static int g_pass = 0;

static void check(bool ok, const char* what)
{
    if (ok) { std::cout << "[PASS] " << what << "\n"; ++g_pass; }
    else    { std::cout << "[FAIL] " << what << "\n"; ++g_fail; }
}

using steady_clk = std::chrono::steady_clock;

// 简单计数回调（TimerCallback 为裸函数指针，不能捕获 lambda）。
static void count_cb(void* ctx)
{
    auto* n = static_cast<std::atomic<int>*>(ctx);
    if (n) n->fetch_add(1, std::memory_order_relaxed);
}

// 阻塞型回调：进入后睡眠，用于验证 stop 等待在途回调。
struct BlockCtx {
    std::atomic<int> entered{0};
    std::atomic<int> done{0};
    int sleep_ms = 120;
};
static void block_cb(void* ctx)
{
    auto* b = static_cast<BlockCtx*>(ctx);
    if (!b) return;
    b->entered.fetch_add(1, std::memory_order_acq_rel);
    std::this_thread::sleep_for(std::chrono::milliseconds(b->sleep_ms));
    b->done.fetch_add(1, std::memory_order_release);
}

static bool wait_until(const std::atomic<int>& v, int target, int timeout_ms)
{
    const auto deadline = steady_clk::now() + std::chrono::milliseconds(timeout_ms);
    while (steady_clk::now() < deadline) {
        if (v.load(std::memory_order_acquire) >= target) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return v.load(std::memory_order_acquire) >= target;
}

int main()
{
    // 1) periodic 基本触发 + stop 后静默
    {
        std::atomic<int> n{0};
        const uintptr_t id = plat::start_precise_timer(10, true, count_cb, &n);
        check(id != 0, "P2-11 periodic start 返回非 0 id");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        check(n.load() > 0, "P2-11 periodic 回调被触发");
        plat::stop_precise_timer(id);
        const int after_stop = n.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        check(n.load() == after_stop, "P2-11 stop 后不再有回调");
        plat::stop_precise_timer(id);  // 重复 stop 幂等
    }

    // 2) stop 同步等待在途回调（join 语义）
    {
        BlockCtx b;
        const uintptr_t id = plat::start_precise_timer(50, true, block_cb, &b);
        check(id != 0, "P2-11 阻塞 periodic start");
        check(wait_until(b.entered, 1, 1000), "P2-11 等待回调进入");
        const auto t0 = steady_clk::now();
        plat::stop_precise_timer(id);  // 应阻塞到睡眠中的回调结束
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            steady_clk::now() - t0).count();
        check(b.done.load() >= 1, "P2-11 stop 返回时在途回调已完成");
        check(elapsed >= 80, "P2-11 stop 确实等待在途回调（join 语义，耗时 >=80ms）");
    }

    // 3) oneshot 触发后自回收；之后 stop 安全 no-op（旧实现双重释放/UAF）
    {
        std::atomic<int> fired{0};
        const uintptr_t id = plat::start_precise_timer(20, false, count_cb, &fired);
        check(id != 0, "P2-11 oneshot start");
        check(wait_until(fired, 1, 1000), "P2-11 oneshot 回调触发一次");
        std::this_thread::sleep_for(std::chrono::milliseconds(150));  // 等待自回收完成
        plat::stop_precise_timer(id);  // 触发后 stop：必须安全（注册表已摘除 → no-op）
        plat::stop_precise_timer(id);  // 再次 stop 仍安全
        check(fired.load() == 1, "P2-11 oneshot 仅触发一次");
    }

    // 4) oneshot 触发前 stop 可取消
    {
        std::atomic<int> fired{0};
        const uintptr_t id = plat::start_precise_timer(5000, false, count_cb, &fired);
        check(id != 0, "P2-11 长周期 oneshot start");
        plat::stop_precise_timer(id);  // 立即取消
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        check(fired.load() == 0, "P2-11 触发前 stop 取消 oneshot，回调不执行");
        plat::stop_precise_timer(id);  // 幂等
    }

    // 5) 并发 start/stop/回调压力（多线程反复周期/一次性定时器）
    {
        std::atomic<int> total{0};
        std::atomic<int> errors{0};
        const int kThreads = 8;
        const int kIters = 20;
        std::vector<std::thread> ths;
        for (int t = 0; t < kThreads; ++t) {
            ths.emplace_back([&] {
                for (int i = 0; i < kIters; ++i) {
                    // 周期定时器：启动后短等再 stop（回调可能在途）
                    const uintptr_t pid = plat::start_precise_timer(10, true, count_cb, &total);
                    if (pid == 0) { errors.fetch_add(1); continue; }
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    plat::stop_precise_timer(pid);

                    // 一次性定时器：偶数立即取消，奇数等待自然触发自回收
                    const uintptr_t oid = plat::start_precise_timer(10, false, count_cb, &total);
                    if (oid == 0) { errors.fetch_add(1); continue; }
                    if ((i & 1) == 0) {
                        plat::stop_precise_timer(oid);
                    } else {
                        std::this_thread::sleep_for(std::chrono::milliseconds(40));
                        plat::stop_precise_timer(oid);  // 触发后 stop 必须安全
                    }
                }
            });
        }
        for (auto& th : ths) th.join();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));  // 等残留 oneshot 回收
        check(errors.load() == 0, "P2-11 并发压力下所有 start 成功（无失败）");
        check(total.load() > 0, "P2-11 并发压力下回调确实执行");
        std::cout << "[INFO] P2-11 压力回调总数=" << total.load() << "\n";
    }

    if (g_fail) {
        std::cout << "test_platform_timer: " << g_fail << " FAILED\n";
        return 1;
    }
    std::cout << "test_platform_timer: " << g_pass << " checks passed\n";
    return 0;
}
