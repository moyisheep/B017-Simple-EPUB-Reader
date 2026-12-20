// ============================================================
// B-3：单本书会话状态聚合（纯数据快照，零 wx / 零文档资源依赖）
//
// 位置/偏好/打开次此前分散在 TabState 多个字段 + recorder + setting.toml。
// 本结构提供统一的「按书身份」内存快照单元：
//   - 标签切换/关闭前的落盘：snapshot_save_active 用 capture 结果一次性取数；
//   - 冷启动开书：位置恢复规则收敛到 resolve_session_restore（内存快照优先于
//     记录库，越界章节钳制、负偏移归零）；
//   - Round 4 标签驱逐：只保留本快照，切回时按 identityKey 走冷启动恢复。
// 不改变任何持久化格式（setting.toml / Books.db 旧版本仍可读）。
// ============================================================
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "../Render/ReadingLayout.h"   // ReadingViewPrefs（零 wx 依赖）

struct BookSessionState {
    std::string identityKey;      // 稳定书身份键（BookSessionState 的键）
    int   spine = 0;              // 当前章
    float scroll = 0.0f;          // 章内滚动偏移（文档 px）
    bool  posKnown = false;       // 本会话已有位置快照（优先于记录库异步落库）
    reading::ReadingViewPrefs viewPrefs;
    bool  viewPrefsLoaded = false;
    int64_t lastOpenUs = 0;       // 最近打开时间（微秒；0=未知）

    bool valid() const { return !identityKey.empty(); }
    void reset() { *this = BookSessionState{}; }
};

// 冷启动/重载时的位置恢复输入：内存快照 + 记录库 + 本书最大章号。
struct SessionRestoreInput {
    bool  posKnown = false;   // 内存快照是否有效
    int   memSpine = 0;
    float memScroll = 0.0f;
    int   recSpine = 0;       // Books.db last_spine_id
    int   recOffset = 0;      // Books.db last_offset（旧像素偏移）
    int   maxSpine = 0;       // spine_count-1（下限 0）
};

struct SessionRestore {
    int   spine = 0;
    float scroll = 0.0f;
};

// 像素级恢复的容差：保存时的可用高度与现在相差 ≤2px 视为「同一排版」。
inline constexpr float kRestoreTolerancePx = 2.0f;

// 像素级恢复判定（用户要求「重开后位置差 ≤2px」）：
// 保存时 last_offset 与 anchor_ratio 同源写库，故 savedAvail = lastOffset / ratio。
// 与现在的 avail 相差 ≤ kRestoreTolerancePx 时认为排版没变，直接落像素偏移——
// 比例路径只能做到「章内大致位置」，比例量化 + 重算会带来几十 px 的漂移。
// 排版变了（字号/窗口/缩放）才返回 -1，交给片段/比例重定位：那时比例才是正确语义。
inline float resolve_exact_offset(int savedOffset, float savedDocH, float savedRatio,
                                  float docH, float avail) {
    if (savedOffset < 0 || avail <= 0.0f) return -1.0f;
    // 判据用文档总高而不是可用高度：可用高度随窗口尺寸变，拿它比会把「窗口拉大了」
    // 误判成「排版变了」，退到比例路径再产生几十 px 漂移（实测 880→714 高度时
    // avail 差 112 px、恢复位置漂 10.6 px）。窗口变小时只需要钳到新的可滚范围。
    const float clamped = std::min(static_cast<float>(savedOffset), avail);
    if (savedDocH > 1.0f && docH > 1.0f) {
        if (std::fabs(savedDocH - docH) > kRestoreTolerancePx) return -1.0f;
        return clamped;
    }
    // 旧记录没有 savedDocH：退回 offset/ratio 反推可用高度，容忍 kRestoreTolerancePx。
    if (static_cast<float>(savedOffset) > avail) return -1.0f;
    if (savedRatio > 0.0f) {
        const float savedAvail = static_cast<float>(savedOffset) / savedRatio;
        if (std::fabs(savedAvail - avail) > kRestoreTolerancePx) return -1.0f;
    }
    return clamped;
}

// 位置恢复单一规则：本会话内存快照优先（比 recorder 异步落库新），否则用

// 记录库；两条路径都做章节钳制与负偏移归零。纯函数，供无头回归直接断言。
inline SessionRestore resolve_session_restore(const SessionRestoreInput& in) {
    const int maxSpine = in.maxSpine < 0 ? 0 : in.maxSpine;
    SessionRestore r;
    if (in.posKnown) {
        r.spine = std::clamp(in.memSpine, 0, maxSpine);
        r.scroll = in.memScroll > 0.0f ? in.memScroll : 0.0f;
    } else {
        r.spine = std::clamp(in.recSpine, 0, maxSpine);
        r.scroll = in.recOffset > 0 ? static_cast<float>(in.recOffset) : 0.0f;
    }
    return r;
}
