#pragma once

// P2-11 平台精确定时器生命周期共享核心（Win32 winmm 回调线程 / Linux std::thread）。
//
// 统一契约（两平台一致，见 docs/render-platform-fixes-2026-11-30.md）：
//  * start_precise_timer 返回非 0 id；periodic 定时器由调用方恰好 stop 一次，
//    stop 同步等待“在途回调”结束（join 语义）后才释放上下文，stop 返回后不会再有
//    回调访问该上下文；
//  * oneshot 定时器回调结束后自回收（从全局注册表摘除并释放共享引用），调用方之后
//    再对同一 id 调 stop 是安全 no-op（幂等），不会双重释放；
//  * stop 与回调并发时：注册表先原子摘除 id（并发 stop 直接 no-op），随后平台取消，
//    再由 enter/leave 计数 + 条件变量等待在途回调归零；回调入口的“检查 stopping +
//    增加在途计数”与 stop 的等待在同一把锁上串行化，关闭“回调已入队但尚未进入”
//    的 UAF 窗口；回调期间由 shared_ptr 保活，杜绝 use-after-free。
//
// 本头为 header-only（inline），不新增编译单元，故无需改动 core.cmake 源文件段。

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace plat::timer_detail {

struct TimerCore {
    // 与 platform.h 的 TimerCallback 同型（void(*)(void*)），此处直接声明以自包含。
    void (*cb)(void* user_ctx) = nullptr;
    void* user_ctx = nullptr;
    int interval_ms = 0;
    bool periodic = false;

    std::atomic<bool> stopping{false};
    std::atomic<int> in_flight{0};  // 正在执行的回调数（含已进入但未退出）
    // 正在执行回调的线程（回调入口写、回调出口清）。stop 用它判断「是不是自己在停自己」
    // —— 那种情况下 join 语义的等待就是死等（见 on_callback_thread）。
    std::thread::id callback_thread{};

    std::mutex mtx;
    std::condition_variable cv;

    // Win32：timeSetEvent 返回的 mm timer id；Linux 未使用。
    std::uintptr_t native_id = 0;
    // Linux：工作线程（统一 detach，stop 通过 worker_exited 等待其完全退出）。
    std::thread worker;
    std::atomic<bool> worker_exited{false};
};

// ---- 全局 id → 上下文 注册表（仅用于 stop 幂等与 oneshot 自回收）----
inline std::mutex& registry_mutex() {
    static auto* m = new std::mutex();  // 进程生命周期，避免静态析构顺序问题
    return *m;
}
inline std::unordered_map<std::uintptr_t, std::shared_ptr<TimerCore>>& registry() {
    static auto* r = new std::unordered_map<std::uintptr_t, std::shared_ptr<TimerCore>>();
    return *r;
}

inline void registry_put(std::uintptr_t id, std::shared_ptr<TimerCore> core) {
    std::lock_guard<std::mutex> lk(registry_mutex());
    registry().emplace(id, std::move(core));
}

// 原子摘除并返回注册表持有的共享引用；id 不存在（oneshot 已自回收 / 重复 stop）→ null。
inline std::shared_ptr<TimerCore> registry_take(std::uintptr_t id) {
    std::lock_guard<std::mutex> lk(registry_mutex());
    auto& r = registry();
    auto it = r.find(id);
    if (it == r.end()) return nullptr;
    auto core = it->second;
    r.erase(it);
    return core;
}

// 仅查询（回调入口保活用）；不摘除。
inline std::shared_ptr<TimerCore> registry_get(std::uintptr_t id) {
    std::lock_guard<std::mutex> lk(registry_mutex());
    auto it = registry().find(id);
    return it == registry().end() ? nullptr : it->second;
}

// 回调线程标记：回调入口置、出口清。stop 侧据此识别「在回调线程里停自己」。
inline void mark_callback_thread(TimerCore* core)
{
    if (core) core->callback_thread = std::this_thread::get_id();
}
inline void clear_callback_thread(TimerCore* core)
{
    if (core) core->callback_thread = std::thread::id();
}
inline bool on_callback_thread(const TimerCore* core)
{
    return core && core->callback_thread != std::thread::id() &&
           core->callback_thread == std::this_thread::get_id();
}

// 回调入口：与 stop 串行化“检查 stopping + 在途计数 +1”。
// 返回 true 表示本次回调允许执行；false 表示 stop 已请求取消，调用方应直接返回。
inline bool enter_callback(TimerCore* core) {
    if (!core) return false;
    std::lock_guard<std::mutex> lk(core->mtx);
    if (core->stopping.load(std::memory_order_acquire)) return false;
    core->in_flight.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

// 回调出口：在途计数 -1，归零通知 stop 等待者。
inline void leave_callback(TimerCore* core) {
    if (!core) return;
    if (core->in_flight.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<std::mutex> lk(core->mtx);
        core->cv.notify_all();
    }
}

// 等待所有在途回调结束（stop 在平台取消后调用）。
inline void wait_callbacks_done(TimerCore* core) {
    if (!core) return;
    std::unique_lock<std::mutex> lk(core->mtx);
    core->cv.wait(lk, [&] {
        return core->in_flight.load(std::memory_order_acquire) == 0;
    });
}

// Linux：等待 detach 的工作线程完全退出（join 语义的等价同步）。
inline void wait_worker_exited(TimerCore* core) {
    if (!core) return;
    std::unique_lock<std::mutex> lk(core->mtx);
    core->cv.wait(lk, [&] {
        return core->worker_exited.load(std::memory_order_acquire);
    });
}

}  // namespace plat::timer_detail
