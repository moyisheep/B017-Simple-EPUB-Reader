// A-2：标签编排纯状态机回归（uitabs::plan_*，std-only 头直编）。
// 覆盖：身份键查找、切换快/慢/越界、新增去重/上限、关闭邻居/在途作废、
// 开书回投代际过期/登记/满员。
#include "../App/TabOrchestrator.h"
#include "../App/BookSessionState.h"

#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}

uitabs::View make_view(std::initializer_list<uitabs::TabEntry> entries,
                       int active = 0, std::uint64_t gen = 0,
                       const std::string& pending = {})
{
    uitabs::View v;
    v.tabs.assign(entries.begin(), entries.end());
    v.active = active;
    v.openGen = gen;
    v.pendingKey = pending;
    return v;
}
}

int main()
{
    // ---- 1. 身份键查找 ----
    {
        auto v = make_view({{"a", true}, {"b", false}});
        check(uitabs::find_index(v, "a") == 0, "find_index a == 0");
        check(uitabs::find_index(v, "b") == 1, "find_index b == 1");
        check(uitabs::find_index(v, "missing") == -1, "find_index missing == -1");
    }

    // ---- 2. 切换：越界 / 已就绪快路径 / 未加载走开书 ----
    {
        auto v = make_view({{"a", true}, {"b", false}}, 0);
        auto bad = uitabs::plan_switch(v, -1);
        check(bad.kind == uitabs::SwitchKind::Invalid && bad.index == -1,
              "switch -1 invalid");
        auto oob = uitabs::plan_switch(v, 2);
        check(oob.kind == uitabs::SwitchKind::Invalid && oob.index == -1,
              "switch 2 invalid");
        auto fast = uitabs::plan_switch(v, 0);
        check(fast.kind == uitabs::SwitchKind::Fast && fast.index == 0,
              "switch ready -> fast");
        auto load = uitabs::plan_switch(v, 1);
        check(load.kind == uitabs::SwitchKind::Load && load.index == 1,
              "switch not-ready -> load");
    }

    // ---- 3. 新增：复用 / 追加 / 满员 ----
    {
        auto v = make_view({{"a", true}, {"b", false}});
        auto dup = uitabs::plan_add(v, "b");
        check(dup.kind == uitabs::AddKind::Existing && dup.existing == 1,
              "add duplicate -> existing 1");
        auto add = uitabs::plan_add(v, "c");
        check(add.kind == uitabs::AddKind::Created && add.newIndex == 2,
              "add new -> created index 2");

        uitabs::View full;
        for (int i = 0; i < uitabs::kMaxTabs; ++i)
            full.tabs.push_back({std::string("k") + std::to_string(i), true});
        auto cap = uitabs::plan_add(full, "overflow");
        check(cap.kind == uitabs::AddKind::Capacity && cap.newIndex == -1,
              "add at capacity -> capacity");
        auto dupFull = uitabs::plan_add(full, "k3");
        check(dupFull.kind == uitabs::AddKind::Existing &&
                  dupFull.existing == 3,
              "add existing still works at capacity");
    }

    // ---- 4. 关闭：越界 / 非活跃 / 活跃邻居 / 单标签 / 在途作废 ----
    {
        auto v = make_view({{"a", true}, {"b", true}, {"c", true}}, 1);
        auto bad = uitabs::plan_close(v, 3);
        check(!bad.valid && bad.nextIndex == -1, "close out-of-range invalid");

        auto idle = uitabs::plan_close(v, 2);
        check(idle.valid && !idle.wasActive && idle.nextIndex == -1,
              "close inactive keeps active");

        auto mid = uitabs::plan_close(v, 1);
        check(mid.valid && mid.wasActive && mid.nextIndex == 1,
              "close active middle -> same index");

        auto last = uitabs::plan_close(v, 2);
        check(!last.wasActive && last.nextIndex == -1,
              "close inactive last keeps active");

        auto vLast = make_view({{"a", true}, {"b", true}}, 1);
        auto lastActive = uitabs::plan_close(vLast, 1);
        check(lastActive.nextIndex == 0, "close active last -> previous");

        auto single = make_view({{"a", true}}, 0);
        auto only = uitabs::plan_close(single, 0);
        check(only.valid && only.wasActive && only.nextIndex == -1,
              "close only tab -> homepage");

        auto pending = make_view({{"a", true}, {"b", false}}, 0, 7, "b");
        auto hit = uitabs::plan_close(pending, 1);
        check(hit.cancelPending, "close pending tab -> cancel");
        auto miss = uitabs::plan_close(pending, 0);
        check(!miss.cancelPending, "close other tab -> keep pending");
        auto noPending = make_view({{"a", true}}, 0);
        check(!uitabs::plan_close(noPending, 0).cancelPending,
              "no pending -> no cancel");
    }

    // ---- 5. 开书回投：代际 / 已有目标 / 新登记 / 满员 ----
    {
        auto v = make_view({{"a", true}, {"b", true}}, 1, 5);
        auto stale = uitabs::plan_apply(v, 4, "a");
        check(stale.kind == uitabs::ApplyKind::Stale && stale.targetIndex == -1,
              "apply old gen -> stale");
        auto same = uitabs::plan_apply(v, 5, "a");
        check(same.kind == uitabs::ApplyKind::Apply && same.targetIndex == 0 &&
                  !same.needRegister,
              "apply existing -> target 0");
        auto fresh = uitabs::plan_apply(v, 5, "c");
        check(fresh.kind == uitabs::ApplyKind::Apply && fresh.targetIndex == -1 &&
                  fresh.needRegister && !fresh.atCapacity,
              "apply new -> register");

        uitabs::View full;
        for (int i = 0; i < uitabs::kMaxTabs; ++i)
            full.tabs.push_back({std::string("k") + std::to_string(i), true});
        full.openGen = 9;
        auto fullNew = uitabs::plan_apply(full, 9, "overflow");
        check(fullNew.kind == uitabs::ApplyKind::Apply &&
                  fullNew.targetIndex == -1 && !fullNew.needRegister &&
                  fullNew.atCapacity,
              "apply new at capacity -> no register");
        auto fullDup = uitabs::plan_apply(full, 9, "k0");
        check(fullDup.targetIndex == 0 && !fullDup.needRegister,
              "apply existing at capacity -> target 0");
    }

    // ---- 6. B-3 会话快照与位置恢复单一规则 ----
    {
        BookSessionState s;
        check(!s.valid(), "session default invalid");
        s.identityKey = "d:/books/a.epub";
        check(s.valid(), "session valid with identity key");

        // 内存快照优先于记录库，并钳制越界章节。
        auto mem = resolve_session_restore({true, 5, 42.5f, 1, 10, 3});
        check(mem.spine == 3 && mem.scroll == 42.5f,
              "mem snapshot wins and clamps spine");
        // 无内存快照 → 用记录库值。
        auto rec = resolve_session_restore({false, 5, 42.5f, 2, 77, 9});
        check(rec.spine == 2 && rec.scroll == 77.0f,
              "recorder used when no mem snapshot");
        // 记录库越界章节钳制、负像素偏移归零。
        auto recBad = resolve_session_restore({false, 0, 0.0f, 12, -5, 9});
        check(recBad.spine == 9 && recBad.scroll == 0.0f,
              "recorder out-of-range spine clamps, negative offset zeroed");
        // 内存快照负值同样归零。
        auto memBad = resolve_session_restore({true, -2, -9.0f, 0, 0, 0});
        check(memBad.spine == 0 && memBad.scroll == 0.0f,
              "mem negative spine/scroll clamp to zero");

        // 像素级恢复：判据是文档总高（savedDocH），不是可用高度。
        // 同一文档高度下，窗口变高/变矮都必须精确落回保存的像素偏移。
        check(resolve_exact_offset(1200, 41075.1f, 0.5f, 41075.1f, 40361.1f) == 1200.0f,
              "exact offset kept when document height matches");
        // 窗口变小（avail 变小）但排版没变：仍精确，超出部分钳到新的可滚范围。
        check(resolve_exact_offset(1200, 41075.1f, 0.5f, 41075.1f, 900.0f) == 900.0f,
              "same layout, shorter viewport clamps instead of drifting");
        // 窗口高度差很大也不能拒：880 -> 714 正是实测中漂 10.6 px 的复现条件。
        check(resolve_exact_offset(10820, 41075.1f, 0.268841f, 41075.1f, 40361.1f) == 10820.0f,
              "cross-window-size restore stays pixel exact");
        // 反向用例：排版真的变了（文档总高差 > 2px）→ 交回比例/片段路径。
        check(resolve_exact_offset(1200, 41075.1f, 0.5f, 30000.0f, 40361.1f) < 0.0f,
              "layout change (>2px) falls back to ratio");
        // 旧记录没有 savedDocH（<0）：退回 offset/ratio 反推可用高度。
        check(resolve_exact_offset(1200, -1.0f, 0.5f, 41075.1f, 2400.0f) == 1200.0f,
              "legacy record: savedAvail == avail keeps offset");
        check(resolve_exact_offset(1200, -1.0f, 0.5f, 41075.1f, 2401.5f) == 1200.0f,
              "legacy record: within 2px tolerance keeps offset");
        check(resolve_exact_offset(1200, -1.0f, 0.5f, 41075.1f, 2600.0f) < 0.0f,
              "legacy record: layout change falls back");
        check(resolve_exact_offset(800, -1.0f, -1.0f, 41075.1f, 1000.0f) == 800.0f,
              "legacy record, no ratio: offset within avail is exact");
        check(resolve_exact_offset(1200, -1.0f, -1.0f, 41075.1f, 1000.0f) < 0.0f,
              "legacy record, no ratio: offset beyond avail rejected");
        // 边界：负偏移/零可用高度一律交回比例。
        check(resolve_exact_offset(-1, 41075.1f, 0.5f, 41075.1f, 2400.0f) < 0.0f,
              "negative offset rejected");
        check(resolve_exact_offset(0, 41075.1f, 0.5f, 41075.1f, 0.0f) < 0.0f,
              "zero avail rejected");
        // 章首（offset 0）仍然是精确的 0。
        check(resolve_exact_offset(0, 41075.1f, 0.0f, 41075.1f, 2400.0f) == 0.0f,
              "chapter top exact");
    }

    // ---- 7. C：保活池 LRU 驱逐选择 ----
    {
        // 未超上限：不驱逐。
        std::vector<uitabs::EvictEntry> under = {
            {true, 1}, {true, 2}, {true, 3}};
        check(uitabs::pick_eviction_index(under, 2, uitabs::kMaxLiveTabs) == -1,
              "evict under capacity -> -1");

        // 超上限：驱逐最久未激活（lastActive 最小）的后台标签。
        std::vector<uitabs::EvictEntry> over;
        for (int i = 0; i < uitabs::kMaxLiveTabs + 1; ++i)
            over.push_back({true, static_cast<std::uint64_t>(i + 1)});
        check(uitabs::pick_eviction_index(over, uitabs::kMaxLiveTabs,
                                          uitabs::kMaxLiveTabs) == 0,
              "evict over capacity -> oldest idx 0");

        // 最久未激活的是 active：必须跳过，改选次旧。
        std::vector<uitabs::EvictEntry> actOld = over;
        check(uitabs::pick_eviction_index(actOld, 0, uitabs::kMaxLiveTabs) == 1,
              "evict skips active, picks next oldest");

        // 未加载（live=false）不计入保活数量，也不作为驱逐候选。
        std::vector<uitabs::EvictEntry> shell = {
            {true, 1}, {false, 2}, {false, 3}, {true, 4}, {true, 5}, {true, 6}};
        check(uitabs::pick_eviction_index(shell, 5, uitabs::kMaxLiveTabs) == -1,
              "evict ignores non-live shells");

        // capacity < 1 钳制为 1。
        std::vector<uitabs::EvictEntry> two = {{true, 1}, {true, 2}};
        check(uitabs::pick_eviction_index(two, 1, 0) == 0,
              "evict capacity clamped to 1");
    }

    // ---- 8. S-2：开书落点（多标签开关门控）----
    {
        // 多标签模式：同身份键复用；新书追加；满员报容量。
        auto v = make_view({{"a", true}, {"b", false}}, 0);
        auto sameMulti = uitabs::plan_open_target(v, "b", true);
        check(sameMulti.target == 1 && !sameMulti.create && !sameMulti.capacity,
              "open multi existing -> reuse index");
        auto newMulti = uitabs::plan_open_target(v, "c", true);
        check(newMulti.target == 2 && newMulti.create && !newMulti.capacity,
              "open multi new -> create appended");
        uitabs::View full;
        for (int i = 0; i < uitabs::kMaxTabs; ++i)
            full.tabs.push_back({std::string("k") + std::to_string(i), true});
        full.active = 0;
        auto capMulti = uitabs::plan_open_target(full, "zz", true);
        check(capMulti.capacity && !capMulti.create && capMulti.target == -1,
              "open multi at capacity -> capacity");

        // 单标签模式（默认）：新书复用当前标签槽（开新书=替换当前书），不新增。
        auto one = make_view({{"a", true}}, 0);
        auto reuse = uitabs::plan_open_target(one, "c", false);
        check(reuse.target == 0 && !reuse.create && !reuse.capacity,
              "open single new -> reuse current slot");
        auto two = make_view({{"a", true}, {"b", false}}, 1);
        auto reuse2 = uitabs::plan_open_target(two, "c", false);
        check(reuse2.target == 1 && !reuse2.create,
              "open single new -> reuse active slot");
        // 单标签模式下同身份键仍复用该标签（不替换内容）。
        auto sameSingle = uitabs::plan_open_target(one, "a", false);
        check(sameSingle.target == 0 && !sameSingle.create,
              "open single existing -> reuse index");
        // 一个标签都没有时建首个标签。
        uitabs::View empty;
        empty.active = -1;
        auto first = uitabs::plan_open_target(empty, "a", false);
        check(first.create && first.target == 0 && !first.capacity,
              "open single with no tab -> create first");
    }

    if (g_fail) {
        std::printf("tab_orchestrator: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("tab_orchestrator: %d checks passed\n", g_pass);
    return 0;
}
