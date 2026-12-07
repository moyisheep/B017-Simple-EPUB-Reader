// ============================================================
// B-3：单本书会话状态聚合（纯数据快照，零 wx / 零文档资源依赖）
//
// 位置/偏好/打开次此前分散在 TabState 多个字段 + recorder + settings.toml。
// 本结构提供统一的「按书身份」内存快照单元：
//   - 标签切换/关闭前的落盘：snapshot_save_active 用 capture 结果一次性取数；
//   - 冷启动开书：位置恢复规则收敛到 resolve_session_restore（内存快照优先于
//     记录库，越界章节钳制、负偏移归零）；
//   - Round 4 标签驱逐：只保留本快照，切回时按 identityKey 走冷启动恢复。
// 不改变任何持久化格式（settings.toml / Books.db 旧版本仍可读）。
// ============================================================
#pragma once

#include <algorithm>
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
