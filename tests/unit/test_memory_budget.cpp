// test_memory_budget.cpp —— 统一内存预算与有界 LRU 的语义单测（SIMP-26）
//
// 口径：额度由 SR_MEM_BUDGET_MB 指定（ctest 传 1，即 1MB），所有"字节"都用真实
// 小对象验证——断言的是记账与淘汰语义，不是分配器行为。
// 预算额度 1MB 时各类上限（share × 1MB）：
//   t-a/t-b/t-xa/t-xb  0.50 → 512KB           t-c/t-xc 0.50/floor0.50 → 512KB/512KB
//   t-d  0.20/0.05 → 200KB/51200(=52428.8)    t-e  0.25/0.25 → 256KB/256KB
//
// 两个入口（ctest 各注册一条）：
//   --on   SR_MEM_BUDGET_MB=1：预算启用，验证 cap/floor 推导、跨缓存 LRU、
//          最低保障额、单条超限保留、trim 边界、统计计数。
//   --off  SR_MEM_BUDGET_MB=0：预算关闭，验证回到 legacy 静态上限且不做跨缓存淘汰。
//
// 边界/反向用例（CREW「纯模型函数要有边界与反向用例」）：
//   * trim(0) 必须释放 0；
//   * trim(超大 want) 只能淘汰到 floor 或只剩一条，返回实际释放量（< want）；
//   * 缓存已在保障额以内时 trim 不得释放任何东西（宁可超预算，也不破坏保障额）。
#include "BoundedLruCache.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace {

int g_failures = 0;
int g_checks = 0;

// 断言：actual == expected（同时把两个数打出来，避免"got 0 want 0"这种没信息量的输出）
void check_eq(const char* what, long long actual, long long expected) {
    ++g_checks;
    if (actual == expected) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL %s: got %lld, want %lld\n", what, actual, expected);
}

void check_true(const char* what, bool cond) {
    ++g_checks;
    if (cond) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL %s: condition false\n", what);
}

#define EXPECT_EQ(what, actual, expected) check_eq((what), (long long)(actual), (long long)(expected))
#define EXPECT_TRUE(what, cond) check_true((what), (cond))

constexpr std::size_t kKB = 1024;
constexpr std::size_t kMB = 1024 * 1024;

std::string blob(std::size_t bytes) { return std::string(bytes, 'x'); }

using Cache = mem::BoundedLruCache<std::string, std::string>;

// ---- 预算启用口径 ----
int run_enabled() {
    mem::MemoryBudget& budget = mem::MemoryBudget::instance();
    // 先证明"被测对象真的被测量"：额度来自环境变量、且物理内存查询有值
    EXPECT_EQ("budget.enabled", budget.enabled(), true);
    EXPECT_EQ("budget.limit == SR_MEM_BUDGET_MB=1", budget.limit(), kMB);

    {
        Cache a("t-a", { 0, 0.50, 0.0 }, 64);
        Cache c("t-c", { 0, 0.50, 0.50 }, 64);
        EXPECT_EQ("a.cap = limit*0.50", a.cache_cap(), kMB / 2);
        EXPECT_EQ("c.cap = limit*0.50", c.cache_cap(), kMB / 2);
        EXPECT_EQ("c.floor = limit*0.50", c.cache_floor(), kMB / 2);
        EXPECT_EQ("a.floor = 0", a.cache_floor(), 0);

        // 单类 LRU + 字节记账：cap 512KB，放 4 条 200KB → 只留 2 条（400KB）
        for (int i = 0; i < 4; ++i)
            a.put("k" + std::to_string(i), blob(200 * kKB), 200 * kKB);
        EXPECT_EQ("a.size after 4x200KB", a.size(), 2);
        EXPECT_EQ("a.bytes after evict", a.bytes(), 400 * kKB);
        std::string out;
        EXPECT_EQ("k0 evicted (oldest)", a.get("k0", out), false);
        EXPECT_EQ("k3 kept (newest)", a.get("k3", out), true);

        // 命中/未命中/淘汰计数都要真的在动
        const mem::CacheSnapshot sa = a.cache_stats();
        EXPECT_TRUE("a.misses counted", sa.misses >= 1);
        EXPECT_TRUE("a.hits counted", sa.hits >= 1);
        EXPECT_TRUE("a.evicts counted", sa.evicts >= 2);
        EXPECT_EQ("snapshot keeps cache name", std::strcmp(sa.name, "t-a"), 0);
        EXPECT_EQ("snapshot bytes == cache bytes", sa.bytes, a.bytes());

        // 单条超上限：仍保留最近一条（否则调用方会拿到空白页）
        a.clear();
        a.put("big", blob(700 * kKB), 700 * kKB);
        EXPECT_EQ("oversized single entry kept", a.size(), 1);
        EXPECT_TRUE("oversized entry may exceed cap", a.bytes() > a.cache_cap());
        a.put("big2", blob(700 * kKB), 700 * kKB);
        EXPECT_EQ("oversized replaces previous", a.size(), 1);

        // trim(0) 必须什么都不放
        a.clear();
        a.put("x1", blob(200 * kKB), 200 * kKB);
        a.put("x2", blob(200 * kKB), 200 * kKB);
        EXPECT_EQ("trim(0) frees nothing", a.cache_trim(0), 0);
        EXPECT_EQ("trim(0) keeps bytes", a.bytes(), 400 * kKB);

        // trim(超大)：只淘汰到 floor(=0) 或只剩一条，返回实际释放量
        const std::size_t freed = a.cache_trim(1ull << 40);
        EXPECT_EQ("trim(huge) frees one entry", freed, 200 * kKB);
        EXPECT_EQ("trim(huge) keeps newest entry", a.size(), 1);
        EXPECT_EQ("trim(huge) bytes left", a.bytes(), 200 * kKB);

        // 保障额口径：d 的 cap 200KB、floor 51200；trim 不得低于保障额
        Cache d("t-d", { 0, 0.20, 0.05 }, 64);
        const std::size_t d_floor = static_cast<std::size_t>(double(kMB) * 0.05);
        EXPECT_EQ("d.floor = limit*0.05", d.cache_floor(), d_floor);
        for (int i = 0; i < 3; ++i)
            d.put("d" + std::to_string(i), blob(100 * kKB), 100 * kKB);
        EXPECT_EQ("d local cap evicts to 2 entries", d.size(), 2);
        const std::size_t d_freed = d.cache_trim(1ull << 40);
        EXPECT_EQ("d trim frees one entry", d_freed, 100 * kKB);
        EXPECT_EQ("d trim stops at one entry", d.size(), 1);

        // 已在保障额以内 → trim 不得再动（反过来：保障额优先于预算）
        Cache e("t-e", { 0, 0.25, 0.25 }, 64);
        e.put("e1", blob(100 * kKB), 100 * kKB);
        EXPECT_EQ("e at floor → trim frees nothing", e.cache_trim(1ull << 40), 0);
        EXPECT_EQ("e at floor → bytes unchanged", e.bytes(), 100 * kKB);
    }

    // 跨缓存 LRU + 最低保障额：三类各 50%（合计 1.5 倍额度，故意超订）
    {
        Cache xa("t-xa", { 0, 0.50, 0.0 }, 64);
        Cache xb("t-xb", { 0, 0.50, 0.0 }, 64);
        Cache xc("t-xc", { 0, 0.50, 0.50 }, 64);
        for (int i = 0; i < 5; ++i) xa.put("a" + std::to_string(i), blob(100 * kKB), 100 * kKB);
        for (int i = 0; i < 5; ++i) xb.put("b" + std::to_string(i), blob(100 * kKB), 100 * kKB);
        EXPECT_EQ("xa filled", xa.bytes(), 500 * kKB);
        EXPECT_EQ("xb filled", xb.bytes(), 500 * kKB);
        const std::size_t before = budget.total_bytes();
        EXPECT_TRUE("total before overflow <= limit + 1 entry",
                    before <= budget.limit() + 100 * kKB);
        for (int i = 0; i < 5; ++i) xc.put("c" + std::to_string(i), blob(100 * kKB), 100 * kKB);
        EXPECT_EQ("xc untouched (floor == cap)", xc.bytes(), 500 * kKB);
        EXPECT_TRUE("oldest cache (xa) trimmed first", xa.bytes() < 500 * kKB);
        EXPECT_TRUE("cross-cache trim brought total back",
                    budget.total_bytes() <= budget.limit() + 200 * kKB);
    }

    // 作用域结束：缓存析构即从预算注销，之后总量归零
    EXPECT_EQ("all caches unregistered → total 0", budget.total_bytes(), 0);
    return g_failures;
}

// ---- 预算关闭口径（反向用例）----
int run_disabled() {
    mem::MemoryBudget& budget = mem::MemoryBudget::instance();
    EXPECT_EQ("budget disabled by SR_MEM_BUDGET_MB=0", budget.enabled(), false);
    EXPECT_EQ("disabled limit is 0", budget.limit(), 0);

    // 关闭时回到 legacy 静态上限（改前行为）
    Cache legacy("t-legacy", { 256 * kKB, 0.25, 0.10 }, 64);
    EXPECT_EQ("disabled → legacy cap", legacy.cache_cap(), 256 * kKB);
    EXPECT_EQ("disabled → no floor", legacy.cache_floor(), 0);
    for (int i = 0; i < 4; ++i)
        legacy.put("k" + std::to_string(i), blob(100 * kKB), 100 * kKB);
    EXPECT_EQ("legacy cap still evicts (2x100KB)", legacy.size(), 2);

    // legacy_bytes=0 → 无静态上限、无条目上限，且预算不做跨缓存淘汰
    Cache a("t-na", { 0, 0.25, 0.0 }, 8);
    Cache b("t-nb", { 0, 0.25, 0.0 }, 8);
    for (int i = 0; i < 8; ++i) a.put("a" + std::to_string(i), blob(100 * kKB), 100 * kKB);
    for (int i = 0; i < 8; ++i) b.put("b" + std::to_string(i), blob(100 * kKB), 100 * kKB);
    EXPECT_EQ("budget off → no entry cap (a)", a.size(), 8);
    EXPECT_EQ("budget off → no cross-cache trim (b)", b.size(), 8);
    return g_failures;
}

}  // namespace

int main(int argc, char** argv) {
    const bool disabled = argc > 1 && std::strcmp(argv[1], "--disabled") == 0;
    const int failures = disabled ? run_disabled() : run_enabled();
    std::fprintf(stderr, "[memory_budget] mode=%s checks=%d failures=%d\n",
                 disabled ? "off" : "on", g_checks, failures);
    return failures == 0 ? 0 : 1;
}
