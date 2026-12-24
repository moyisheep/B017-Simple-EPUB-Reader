#pragma once
// ============================================================================
// TabOrchestrator.height —— 标签编排纯状态机（std-only 中性模块，双平台同源）。
//
// A-2：把 TabsController / OpenController 中散落的标签决策收敛为纯函数：
//   View（TabState 的只读快照）+ 事件 → 意图（Plan）。
//
// 设计约束：
//   - 本模块不持有任何可变状态，TabState 仍是标签唯一真源；每次调用由宿主
//     用当前快照构造 View，因此不存在第二份标签数据，也无并行路径。
//   - 仅依赖标准库，可被无头 CTest 直接编译；不含 wx / 平台调用。
//   - 宿主只负责执行意图（增删页、重指 active、开书/回首页），判定逻辑不再
//     在多个调用点各写一遍。
// ============================================================================

#include <cstdint>
#include <string>
#include <vector>

namespace uitabs {

// 标签上限（与宿主既有 8 页约束一致）。
inline constexpr int kMaxTabs = 8;

// 一个标签的编排可见信息：身份键 + 是否可零重建激活。
// ready 对应旧判定 loaded && doc && book —— 满足即可直接重指 active。
struct TabEntry {
    std::string key;    // book_identity_key 规范化后的身份键
    bool ready = false; // 已加载且文档/书均在内存
};

// 标签编排快照（只读，不拥有数据）。
struct View {
    std::vector<TabEntry> tabs;
    int active = -1;              // 当前标签下标（-1 = 首页/无标签）
    std::uint64_t openGen = 0;    // 当前在途开书代际
    std::string pendingKey;       // 在途开书的身份键（空 = 无在途）
};

// 身份键查找；未命中返回 -1。
inline int find_index(const View& v, const std::string& key)
{
    for (std::size_t i = 0; i < v.tabs.size(); ++i)
        if (v.tabs[i].key == key) return static_cast<int>(i);
    return -1;
}

// ---- 切换 ----
enum class SwitchKind {
    Invalid, // 下标越界
    Fast,    // 目标已就绪：重指 active，零重建
    Load     // 目标未加载：走 open_book
};

struct SwitchPlan {
    SwitchKind kind = SwitchKind::Invalid;
    int index = -1;
};

inline SwitchPlan plan_switch(const View& v, int idx)
{
    if (idx < 0 || idx >= static_cast<int>(v.tabs.size()))
        return {SwitchKind::Invalid, -1};
    return {v.tabs[static_cast<std::size_t>(idx)].ready ? SwitchKind::Fast
                                                       : SwitchKind::Load,
            idx};
}

// ---- 新增实例 ----
enum class AddKind {
    Existing, // 同身份键已存在，复用
    Created,  // 可新增，newIndex 为追加下标
    Capacity  // 标签已满
};

struct AddPlan {
    AddKind kind = AddKind::Capacity;
    int existing = -1;
    int newIndex = -1;
};

inline AddPlan plan_add(const View& v, const std::string& key)
{
    const int found = find_index(v, key);
    if (found >= 0) return {AddKind::Existing, found, -1};
    if (static_cast<int>(v.tabs.size()) >= kMaxTabs)
        return {AddKind::Capacity, -1, -1};
    return {AddKind::Created, -1, static_cast<int>(v.tabs.size())};
}

// ---- 关闭 ----
struct ClosePlan {
    bool valid = false;         // 下标是否有效
    bool wasActive = false;     // 关闭的是当前标签
    bool cancelPending = false; // 在途开书正是该标签：必须作废代际
    int nextIndex = -1;         // 关闭后应切到的下标；-1 = 无标签回首页
};

inline ClosePlan plan_close(const View& v, int idx)
{
    if (idx < 0 || idx >= static_cast<int>(v.tabs.size())) return {};
    ClosePlan p;
    p.valid = true;
    p.wasActive = (v.active == idx);
    p.cancelPending = !v.pendingKey.empty() &&
                      v.pendingKey == v.tabs[static_cast<std::size_t>(idx)].key;
    if (p.wasActive) {
        // 删除后剩余 remain 个；与旧实现 min(idx, size-1) 等价。
        const int remain = static_cast<int>(v.tabs.size()) - 1;
        if (remain > 0) p.nextIndex = (idx < remain) ? idx : remain - 1;
    }
    return p;
}

// ---- 开书回投 ----
enum class ApplyKind {
    Stale, // 代际过期：丢弃结果
    Apply  // 代际有效：登记/激活该书标签
};

struct ApplyPlan {
    ApplyKind kind = ApplyKind::Stale;
    int targetIndex = -1;    // 已有同身份标签的下标；-1 = 需新增
    bool needRegister = false; // targetIndex < 0 且未达上限
    bool atCapacity = false;   // 已满，无法新增（仍需激活已有标签）
};

inline ApplyPlan plan_apply(const View& v, std::uint64_t gen,
                            const std::string& key)
{
    if (gen != v.openGen) return {ApplyKind::Stale, -1, false, false};
    const int found = find_index(v, key);
    const bool atCap = static_cast<int>(v.tabs.size()) >= kMaxTabs;
    return {ApplyKind::Apply, found, found < 0 && !atCap, atCap};
}

// ---- S-2：开书落点（多标签开关门控）----
// multi=true（多标签模式）：同身份键复用已有标签；否则追加新标签，达 kMaxTabs 报满。
// multi=false（单标签模式，默认）：同身份键复用已有标签；否则复用当前标签槽
// （开新书=替换当前书），一个标签都没有时建首个标签。
struct OpenTargetPlan {
    int  target = -1;       // 目标标签下标（复用槽位时为该槽下标）
    bool create = false;    // 需要新建标签
    bool capacity = false;  // 多标签模式已达上限（仍可激活已有标签）
};

inline OpenTargetPlan plan_open_target(const View& v, const std::string& key,
                                       bool multi)
{
    OpenTargetPlan p;
    const int found = find_index(v, key);
    if (found >= 0) { p.target = found; return p; }
    if (!multi) {
        // 单标签模式：复用当前标签槽；无标签则建首个。
        if (!v.tabs.empty()) {
            p.target = (v.active >= 0 && v.active < static_cast<int>(v.tabs.size()))
                        ? v.active : 0;
            return p;
        }
        p.create = true;
        p.target = 0;
        return p;
    }
    if (static_cast<int>(v.tabs.size()) >= kMaxTabs) { p.capacity = true; return p; }
    p.create = true;
    p.target = static_cast<int>(v.tabs.size());
    return p;
}

// ---- C：标签保活池 LRU 驱逐 ----
// 全量保活（持有书/文档/渲染对象等）的标签数上限。超过后驱逐最久未激活的
// 后台标签，仅保留 path + spine + scroll + viewPrefs 快照，切回走冷启动重载。
inline constexpr int kMaxLiveTabs = 5;

// 一个标签的保活信息（只读）。
struct EvictEntry {
    bool live = false;             // 已加载且持有全量资源
    std::uint64_t lastActive = 0;  // 最近激活序号（单调递增，越大越新）
};

// 选择应释放全量资源（转冷启动）的标签下标；-1 表示无需驱逐。
// 规则：live 数量 <= capacity 不驱逐；跳过 active（当前阅读不可驱逐）；
// 返回 lastActive 最小者（最久未激活）。capacity 至少为 1。
inline int pick_eviction_index(const std::vector<EvictEntry>& tabs, int active,
                               int capacity)
{
    if (capacity < 1) capacity = 1;
    int live = 0;
    for (const auto& t : tabs)
        if (t.live) ++live;
    if (live <= capacity) return -1;
    int victim = -1;
    std::uint64_t oldest = 0;
    for (int i = 0; i < static_cast<int>(tabs.size()); ++i) {
        if (i == active || !tabs[i].live) continue;
        if (victim < 0 || tabs[i].lastActive < oldest) {
            victim = i;
            oldest = tabs[i].lastActive;
        }
    }
    return victim;
}

} // namespace uitabs
