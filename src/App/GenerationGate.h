#pragma once
// ============================================================================
// generation_gate.height —— 异步开书代际令牌门（std-only 中性模块，双平台同源）。
//
// 语义对应 B-P1-1 last-wins / 关窗作废：
//   - 每次派发开书请求 next() 原子递增并取回新代际令牌；
//   - 后台解析完成回投 UI 线程时，is_stale(job_gen) 判定该结果是否已被更新的
//     开书请求取代（或宿主已销毁）；过期结果丢弃，不触碰任何控件；
//   - invalidate() 在销毁宿主时推进代际，使全部在途令牌过期。
//
// 本头仅依赖标准库原子类型，不含 wx / 平台调用，可在中性 CTest 目标直编。
// 接入宿主：g_host 持有一个 GenerationGate 实例（见 docs/tests-count-fuzz-
// 2026-12-01.md §1.3 接入触点）。
// ============================================================================

#include <atomic>
#include <cstdint>

namespace uigate {

class GenerationGate {
public:
    GenerationGate() = default;

    // 派发一次开书请求：代际 +1，返回新令牌（首令牌为 1，与旧 ++openGeneration
    // 口径一致）。线程安全：并发派发取回互不相同的令牌。
    std::uint64_t next()
    {
        return gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }

    // 当前代际令牌。
    std::uint64_t current() const
    {
        return gen_.load(std::memory_order_acquire);
    }

    // 回投结果是否过期：job_gen 与当前代际不符即被取代 / 作废。
    bool is_stale(std::uint64_t job_gen) const
    {
        return job_gen != current();
    }

    // 作废全部在途令牌（宿主销毁路径）：推进一代，旧令牌随后均判 stale。
    void invalidate()
    {
        gen_.fetch_add(1, std::memory_order_acq_rel);
    }

private:
    std::atomic<std::uint64_t> gen_{0};
};

} // namespace uigate
