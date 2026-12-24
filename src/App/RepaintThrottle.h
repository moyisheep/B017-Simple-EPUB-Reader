// RepaintThrottle.height — 把「每次指针变化就整窗重绘」合并成 ≤1 次 / 16 ms（SIMP-79）。
//
// 背景：统计页每次 hover 变化都 Refresh(false) ⇒ 整窗重建画布（4.63 MB/次）。
// 横扫 20 行会在几毫秒里点 20 次重绘，合成的帧只有一帧有意义。
//
// 口径：request() 由输入路径调用，返回 true 表示「现在就 Refresh」；返回 false
// 表示已被合并，调用方要安排一次延迟重绘（wxTimer::StartOnce），到期用 due() 放行。
// 时间由调用方注入（毫秒），所以纯逻辑可无头单测。
#pragma once

#include <cstdint>

namespace ui_portable {

class RepaintThrottle {
public:
    static constexpr int64_t kMinIntervalMs = 16;

    bool request(int64_t now_ms)
    {
        if (last_ms_ < 0 || now_ms - last_ms_ >= kMinIntervalMs) {
            last_ms_ = now_ms;
            pending_ = false;
            return true;
        }
        pending_ = true;
        return false;
    }

    bool has_pending() const { return pending_; }

    // 延迟重绘到期判定：距上次放行 >= kMinIntervalMs 才放行一次。
    bool due(int64_t now_ms)
    {
        if (!pending_) return false;
        if (last_ms_ >= 0 && now_ms - last_ms_ < kMinIntervalMs) return false;
        pending_ = false;
        last_ms_ = now_ms;
        return true;
    }

    void reset()
    {
        last_ms_ = -1;
        pending_ = false;
    }

private:
    int64_t last_ms_ = -1;
    bool pending_ = false;
};

} // namespace ui_portable
