// ============================================================
// BoundedLruCache.h —— 有界 LRU 缓存（按字节预算 + 条目数双上限）
//
// 全进程唯一一份 LRU 实现（SIMP-15 建议的"单一 LRU"）：Book 各解析器、App 章节
// 纯文本、两处解码图缓存都走它，因此上限、淘汰、统计只有一套口径。
//
// 三档上限，优先级从高到低：
//   * 预算关闭（SR_MEM_BUDGET_MB=0）→ 用 legacy_bytes（保持改前行为，供 A/B）；
//   * 预算开启 → cap = limit × cap_share，floor = limit × min(floor_share, cap_share)；
//   * 单条大于 cap 时的行为由 CacheBudget::keep_last 决定：文本类保留最近一条
//     （避免调用方拿到空/重解析），图片类（调用方持 shared_ptr）可以淘汰到空。
//
// 线程安全：内部一把互斥锁；对外统计量是原子量，预算线程可不加锁读取。
// 预算回调约定：put() 释放自身锁之后才调用 note_insert()，cache_trim() 内不得
// 回调预算——两条共同保证"缓存锁与预算锁永不嵌套"，不会 ABBA 死锁。
// ============================================================
#pragma once

#include "MemoryBudget.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <list>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace mem {

// 单类缓存的上限描述。三个数都写在一起，便于在调用点一眼看出"改前是多少"。
struct CacheBudget {
    std::size_t legacy_bytes = 0;   // 预算关闭时的静态上限；0 = 无静态上限（旧行为）
    double cap_share = 0.0;         // 启用预算时：cap = limit × cap_share
    double floor_share = 0.0;       // 最低保障：floor = limit × floor_share
    // 单条大于 cap 时是否至少保留最近一条（不变量 I4）。
    //   true  —— 文本类：调用方拿到的是值，淘汰后只能重解析（createFromString 很贵），
    //            宁可短暂超预算也要留一条，避免"翻页偶发空白/卡顿"。
    //   false —— 图片类：调用方持 shared_ptr，淘汰只让缓存丢引用、手上那份仍有效，
    //            下次重取重解一次（见 tests/unit/test_image_redecode.cpp 的逐字节比对）。
    //            false 时 "总量 <= 额度" 才是**真**不变量——否则每条都大于 cap 时
    //            每个缓存被钉住一条，降级额度下实测可到 2.19 倍额度。
    bool keep_last = true;
    // 是否纳入全进程总预算。
    //   true  —— 绝大多数缓存：占用计入总额度，额度不够时**可被跨缓存淘汰**；
    //   false —— "挂自身上界"的缓存（字形位图缓存）：只用 legacy_bytes 当上限，不向
    //            预算申报占用、也不参与跨缓存淘汰。理由：字形位图容量只跟"屏幕上会
    //            同时出现多少字"有关（随字号平方增长），按总额度分份额会随别人调额度
    //            而漂移；而它被淘汰的代价只是重栅格化一个字形。
    bool budgeted = true;
};

template <class K, class V>
class BoundedLruCache final : public BudgetClient {
public:
    BoundedLruCache(const char* name, CacheBudget budget, std::size_t max_entries = 4096)
        : name_(name), budget_(budget), max_entries_(max_entries) {
        if (budget_.budgeted) MemoryBudget::instance().add_client(this);
    }

    ~BoundedLruCache() override {
        if (budget_.budgeted) MemoryBudget::instance().remove_client(this);
    }

    BoundedLruCache(const BoundedLruCache&) = delete;
    BoundedLruCache& operator=(const BoundedLruCache&) = delete;

    bool get(const K& key, V& out) {
        const std::uint64_t now = MemoryBudget::instance().tick();
        std::lock_guard<std::mutex> lk(mu_);
        last_use_.store(now, std::memory_order_relaxed);
        auto it = map_.find(key);
        if (it == map_.end()) {
            misses_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        lru_.splice(lru_.begin(), lru_, it->second.lru);   // 命中移到队首
        out = it->second.value;
        hits_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void put(const K& key, V value, std::size_t bytes) {
        const std::uint64_t now = MemoryBudget::instance().tick();
        const std::size_t cap = cap_bytes();
        {
            std::lock_guard<std::mutex> lk(mu_);
            last_use_.store(now, std::memory_order_relaxed);
            auto old = map_.find(key);
            if (old != map_.end()) {
                bytes_ -= old->second.bytes;
                lru_.erase(old->second.lru);
                map_.erase(old);
            }
            auto lit = lru_.insert(lru_.begin(), key);
            map_.emplace(key, Entry{ std::move(value), lit, bytes });
            bytes_ += bytes;
            // 超上限从队尾淘汰；keep_last 时为保住"至少一条"（不变量 I4），
            // 否则（图片类）连最后一条也淘汰——调用方持 shared_ptr，不会拿到空。
            const std::size_t entries = entry_limit();
            const std::size_t keep = budget_.keep_last ? 1 : 0;
            while (lru_.size() > keep && (bytes_ > cap || map_.size() > entries)) evict_tail();
        }
        // 解锁之后才回调预算（不变量 I1：缓存锁与预算锁永不嵌套，杜绝 ABBA 死锁）。
        // 不进总预算的缓存也不触发跨缓存淘汰——它的增长不该让别人付出代价。
        if (budget_.budgeted) MemoryBudget::instance().note_insert();
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mu_);
        map_.clear();
        lru_.clear();
        bytes_.store(0, std::memory_order_relaxed);
    }

    std::size_t bytes() const { return bytes_.load(std::memory_order_relaxed); }
    std::size_t size() const { std::lock_guard<std::mutex> lk(mu_); return map_.size(); }

    // ---- BudgetClient ----
    const char* cache_name() const override { return name_; }
    std::size_t cache_bytes() const override { return bytes_.load(std::memory_order_relaxed); }
    std::size_t cache_cap() const override { return cap_bytes(); }
    std::size_t cache_floor() const override { return floor_bytes(); }
    std::uint64_t cache_last_use() const override {
        return last_use_.load(std::memory_order_relaxed);
    }

    // 预算线程调用的唯一入口：内部加锁淘汰，**不得回调预算**（不变量 I2）。
    std::size_t cache_trim(std::size_t want) override {
        const std::size_t floor = floor_bytes();
        std::size_t freed = 0;
        const std::size_t keep = budget_.keep_last ? 1 : 0;
        std::lock_guard<std::mutex> lk(mu_);
        while (freed < want && lru_.size() > keep && bytes() > floor) {
            freed += evict_tail();
        }
        return freed;
    }

    CacheSnapshot cache_stats() const override {
        CacheSnapshot s;
        s.name = name_;
        s.bytes = bytes_.load(std::memory_order_relaxed);
        s.cap = cap_bytes();
        s.floor = floor_bytes();
        s.hits = hits_.load(std::memory_order_relaxed);
        s.misses = misses_.load(std::memory_order_relaxed);
        s.evicts = evicts_.load(std::memory_order_relaxed);
        return s;
    }

private:
    struct Entry {
        V value;
        typename std::list<K>::iterator lru;
        std::size_t bytes = 0;
    };

    static constexpr std::size_t kNoLimit = std::numeric_limits<std::size_t>::max() / 2;

    std::size_t floor_bytes() const {
        if (!budget_.budgeted) return 0;   // 不进预算：没有最低保障额可言
        const MemoryBudget& b = MemoryBudget::instance();
        if (!b.enabled()) return 0;
        const double share = std::min(budget_.floor_share, budget_.cap_share);
        return static_cast<std::size_t>(double(b.limit()) * share);
    }

    // 条目数上限。预算关闭且本来就没有静态上限（legacy_bytes=0）的缓存必须真正无界，
    // 否则"改前/改后"对比会被一个隐形的条目数上限污染。
    std::size_t entry_limit() const {
        if (!MemoryBudget::instance().enabled() && budget_.legacy_bytes == 0) return kNoLimit;
        return max_entries_;
    }

    std::size_t cap_bytes() const {
        // 挂自身上界的缓存：上限与全局额度无关，只认 legacy_bytes（0 = 真无界）。
        if (!budget_.budgeted) return budget_.legacy_bytes ? budget_.legacy_bytes : kNoLimit;
        const MemoryBudget& b = MemoryBudget::instance();
        if (!b.enabled()) return budget_.legacy_bytes ? budget_.legacy_bytes : kNoLimit;
        const std::size_t by_share = static_cast<std::size_t>(double(b.limit()) * budget_.cap_share);
        const std::size_t floor = floor_bytes();
        return by_share > floor ? by_share : floor;
    }

    // 淘汰队尾条目，返回释放字节（须已持锁）。
    std::size_t evict_tail() {
        if (lru_.empty()) return 0;
        std::size_t freed = 0;
        auto it = map_.find(lru_.back());
        if (it != map_.end()) {
            freed = it->second.bytes;
            map_.erase(it);
        }
        lru_.pop_back();
        bytes_ -= freed;
        evicts_.fetch_add(1, std::memory_order_relaxed);
        return freed;
    }

    const char* name_;
    CacheBudget budget_;
    std::size_t max_entries_;

    mutable std::mutex mu_;
    std::list<K> lru_;                        // 队首 = 最近使用
    std::unordered_map<K, Entry> map_;
    std::atomic<std::size_t> bytes_{0};
    std::atomic<std::uint64_t> last_use_{0};
    std::atomic<std::uint64_t> hits_{0};
    std::atomic<std::uint64_t> misses_{0};
    std::atomic<std::uint64_t> evicts_{0};
};

}  // namespace mem
