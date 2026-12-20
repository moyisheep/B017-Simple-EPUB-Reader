// MemoryBudget.cpp —— 统一内存预算实现（口径与选型理由见 MemoryBudget.h）。
#include "MemoryBudget.h"

#include "Platform.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mem {

namespace {

constexpr std::size_t kMiB = 1024ull * 1024ull;
constexpr std::size_t kMinLimit = 48ull * kMiB;        // 比例推导下限（再小连一页图都放不下）
constexpr std::size_t kMaxLimit = 256ull * kMiB;       // 比例推导上限（默认值，可被环境变量覆盖）
constexpr double kDefaultShare = 0.10;                 // 本机物理内存仅 3981MB，不能按 16GB 机器取数

double to_mb(std::size_t bytes) { return double(bytes) / double(kMiB); }

bool env_set(const char* name) {
    const char* v = std::getenv(name);
    return v && *v;
}

std::size_t env_mb(const char* name, std::size_t fallback_bytes) {
    const char* v = std::getenv(name);
    if (!v || !*v) return fallback_bytes;
    char* end = nullptr;
    const unsigned long long mb = std::strtoull(v, &end, 10);
    if (end == v) return fallback_bytes;
    return static_cast<std::size_t>(mb) * kMiB;
}

double env_share(const char* name, double fallback) {
    const char* v = std::getenv(name);
    if (!v || !*v) return fallback;
    char* end = nullptr;
    const double d = std::strtod(v, &end);
    if (end == v || d <= 0.0 || d > 1.0) return fallback;
    return d;
}

bool env_flag(const char* name) {
    const char* v = std::getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}

// 有意泄漏的单例指针：退出期静态缓存按逆序析构并调用 remove_client，
// 预算对象必须比所有缓存活得久。
MemoryBudget* g_budget = nullptr;

void trace_at_exit() {
    if (g_budget) g_budget->dump("exit");
}

}  // namespace

MemoryBudget& MemoryBudget::instance() {
    static MemoryBudget* budget = [] {
        g_budget = new MemoryBudget();
        return g_budget;
    }();
    return *budget;
}

MemoryBudget::MemoryBudget() {
    physical_ = plat::physical_memory_bytes();

    const double share = env_share("SR_MEM_BUDGET_SHARE", kDefaultShare);
    const std::size_t max_limit = env_mb("SR_MEM_BUDGET_MAX_MB", kMaxLimit);
    std::size_t from_share = static_cast<std::size_t>(double(physical_) * share);
    if (from_share < kMinLimit) from_share = kMinLimit;
    std::size_t limit = (from_share > max_limit) ? max_limit : from_share;
    if (limit < kMinLimit) limit = kMinLimit;   // 预算关闭（=0）时下面会覆盖成 0
    // SR_MEM_BUDGET_MB 显式覆盖（=0 表示关闭预算，回到改前行为）
    if (env_set("SR_MEM_BUDGET_MB")) limit = env_mb("SR_MEM_BUDGET_MB", limit);
    limit_ = limit;

    traced_ = env_flag("SR_MEM_TRACE");
    if (traced_) {
        // 预算额与物理内存的关系必须一眼可见：三个数放在同一行。
        std::fprintf(stderr,
                     "[mem] budget physical=%.1fMB share=%.2f cap=%.1fMB -> limit=%.1fMB%s\n",
                     to_mb(physical_), share, to_mb(max_limit), to_mb(limit_),
                     limit_ ? "" : " — disabled (SR_MEM_BUDGET_MB=0)");
        std::fflush(stderr);
        std::atexit(&trace_at_exit);
    }
}

std::uint64_t MemoryBudget::tick() {
    return tick_.fetch_add(1, std::memory_order_relaxed) + 1;
}

void MemoryBudget::add_client(BudgetClient* client) {
    if (!client) return;
    std::lock_guard<std::mutex> lk(mu_);
    if (std::find(clients_.begin(), clients_.end(), client) == clients_.end())
        clients_.push_back(client);
}

void MemoryBudget::remove_client(BudgetClient* client) {
    std::lock_guard<std::mutex> lk(mu_);
    clients_.erase(std::remove(clients_.begin(), clients_.end(), client), clients_.end());
}

std::size_t MemoryBudget::total_bytes() {
    std::vector<BudgetClient*> clients;
    {
        std::lock_guard<std::mutex> lk(mu_);
        clients = clients_;
    }
    std::size_t total = 0;
    for (BudgetClient* c : clients) total += c->cache_bytes();
    return total;
}

void MemoryBudget::snapshot(std::vector<CacheSnapshot>& out) {
    std::vector<BudgetClient*> clients;
    {
        std::lock_guard<std::mutex> lk(mu_);
        clients = clients_;
    }
    out.clear();
    out.reserve(clients.size());
    for (BudgetClient* c : clients) out.push_back(c->cache_stats());
}

// 选淘汰对象：在"高于最低保障额"的缓存里挑最久未使用的那个（跨缓存 LRU）。
// 保障额总和若超过额度的 80%（降级到极小预算、或多本书同时缓存时会出现），
// 按比例整体缩小，保证始终有可淘汰的空间，不会死锁在"人人受保护"。
BudgetClient* MemoryBudget::pick_victim(const std::vector<BudgetClient*>& clients,
                                        const std::vector<BudgetClient*>& blocked) const {
    std::size_t sum_floor = 0;
    for (BudgetClient* c : clients) sum_floor += c->cache_floor();
    const std::size_t floor_cap = limit_ - limit_ / 5;
    const double scale = (sum_floor > floor_cap && sum_floor > 0)
                             ? double(floor_cap) / double(sum_floor)
                             : 1.0;

    BudgetClient* best = nullptr;
    std::uint64_t best_tick = 0;
    for (BudgetClient* c : clients) {
        if (std::find(blocked.begin(), blocked.end(), c) != blocked.end()) continue;
        const std::size_t floor = scale < 1.0
            ? static_cast<std::size_t>(double(c->cache_floor()) * scale)
            : c->cache_floor();
        if (c->cache_bytes() <= floor) continue;   // 保障额以内不参与淘汰
        const std::uint64_t t = c->cache_last_use();
        if (!best || t < best_tick) {
            best = c;
            best_tick = t;
        }
    }
    return best;
}

void MemoryBudget::note_insert() {
    if (!enabled()) return;
    std::size_t total = total_bytes();
    if (total <= limit_) return;

    std::vector<BudgetClient*> clients;
    {
        std::lock_guard<std::mutex> lk(mu_);
        clients = clients_;
    }
    if (clients.empty()) return;

    // 回收到额度的 95%：留 5% 余量，避免"插一条、淘一条"的逐条抖动。
    const std::size_t target = limit_ - limit_ / 20;
    std::vector<BudgetClient*> blocked;
    bool trimmed = false;
    for (int round = 0; round < 64 && total > target; ++round) {
        BudgetClient* victim = pick_victim(clients, blocked);
        if (!victim) break;
        const std::size_t freed = victim->cache_trim(total - target);
        if (freed == 0) {
            blocked.push_back(victim);   // 已到保障额或只剩一条，本轮不再考虑它
            continue;
        }
        total -= freed;
        trims_.fetch_add(1, std::memory_order_relaxed);
        trimmed = true;
    }

    if (trimmed) {
        // 淘汰日志限频：同一秒内只打一次，避免滚动时刷爆 stderr。
        static std::atomic<std::int64_t> last_dump_ms{0};
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now().time_since_epoch()).count();
        std::int64_t prev = last_dump_ms.load(std::memory_order_relaxed);
        if (now - prev >= 1000 &&
            last_dump_ms.compare_exchange_strong(prev, now, std::memory_order_relaxed)) {
            dump("over-budget");
        }
    }
}

void MemoryBudget::dump(const char* reason) {
    if (!traced_) return;
    std::vector<CacheSnapshot> rows;
    snapshot(rows);
    std::size_t total = 0;
    for (const CacheSnapshot& r : rows) total += r.bytes;

    std::fprintf(stderr,
                 "[mem] %s physical=%.1fMB limit=%.1fMB caches_total=%.1fMB trims=%llu\n",
                 reason ? reason : "dump", to_mb(physical_), to_mb(limit_), to_mb(total),
                 static_cast<unsigned long long>(trims_.load()));
    for (const CacheSnapshot& r : rows) {
        const std::uint64_t acc = r.hits + r.misses;
        const double hit_rate = acc ? 100.0 * double(r.hits) / double(acc) : 0.0;
        if (r.cap == 0) {
            // 无上限缓存（字形）：只申报不淘汰，必须单独标出来——挖了洞要记账。
            std::fprintf(stderr,
                         "[mem]   %-14.14s bytes=%8.1fMB 不受控：无上限（不可淘汰） "
                         "hit=%6.1f%% hits=%llu miss=%llu\n",
                         r.name ? r.name : "?", to_mb(r.bytes), hit_rate,
                         static_cast<unsigned long long>(r.hits),
                         static_cast<unsigned long long>(r.misses));
            continue;
        }
        std::fprintf(stderr,
                     "[mem]   %-14.14s bytes=%8.1fMB cap=%7.1fMB floor=%7.1fMB "
                     "hit=%6.1f%% hits=%llu miss=%llu evict=%llu\n",
                     r.name ? r.name : "?", to_mb(r.bytes), to_mb(r.cap), to_mb(r.floor),
                     hit_rate, static_cast<unsigned long long>(r.hits),
                     static_cast<unsigned long long>(r.misses),
                     static_cast<unsigned long long>(r.evicts));
    }
    std::fflush(stderr);
}

}  // namespace mem
