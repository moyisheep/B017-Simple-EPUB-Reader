#pragma once
// ============================================================================
// nav_selection_count.height —— P2-4 渲染树命中遍历计数的中性读取面（std-only，header-only）。
//
// 计数状态从 wx 耦合的 nav_selection.cpp 抽到本中性头（inline 变量，C++17），
// 便于中性 CTest 直编断言（单调递增 / 复位 / 并发累加无丢失）；app_wx 壳源集
// 仅经头访问符号，无需在禁改的 app_wx.cmake 里追加 TU。生产 wx 路径行为不变。
// reset_find_calls() 仅供测试隔离使用，生产代码不调用。
// ============================================================================

#include <atomic>
#include <cstdint>

namespace navcount {

inline std::atomic<std::uint64_t> g_findCalls{0};

// 记录一次 ri_find_target 全树遍历调用。
inline void inc_find_calls()
{
    g_findCalls.fetch_add(1, std::memory_order_relaxed);
}

// 当前累计遍历次数。
inline std::uint64_t find_calls_count()
{
    return g_findCalls.load(std::memory_order_relaxed);
}

// 测试专用：清零计数。
inline void reset_find_calls()
{
    g_findCalls.store(0, std::memory_order_relaxed);
}

} // namespace navcount
