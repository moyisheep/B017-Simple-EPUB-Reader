// ============================================================
// MemoryBudget.h —— 进程级统一内存预算（SIMP-26）
//
// 现状问题：七套 Book 缓存各自写死上限（48+96+16+48+48+256+256+32 ≈ 800MB），
// 两处解码图缓存（HtmlPanel / SdlBackend）完全没有上限，一张 2000×3000 页
// 解码成 RGBA 就是 24MB。全进程没有"总账"，谁先填满谁赢。
//
// 本预算做三件事：
//   1. 额度按**可用物理内存的比例**推导（默认 10%，下限 48MB、上限 256MB——
//      本机只有 3981MB 物理内存，进程本身还要留渲染/字体/litehtml 的余量），
//      单位是**字节**不是条目数——按条目数计，一张 4K 图就能顶掉几十张小图。
//   2. 每类缓存向预算申报占用；超预算时按**跨缓存 LRU** 淘汰：在"高于最低
//      保障额"的缓存里挑最久未使用的那个，一次只动一个缓存、只腾够用的量。
//   3. 可观测性：SR_MEM_TRACE=1 打印各缓存占用/上限/保障额/命中率/淘汰次数。
//
// 公平性选型：**最低保障额（per-cache floor）**，不是分级优先级。理由：
//   * 分级优先级只有"能淘汰/不能淘汰"两档，被划成可淘汰的那一档在同级里
//     仍会被大缓存挤到 0，滚动路径照样反复重算；
//   * floor 是字节数，和预算同单位，可以随预算等比缩放（降级到 64MB 时
//     保障额一起缩，不会出现"保障额之和 > 总预算"的死锁）；
//   * floor 能直接写进统计行，用户/测试一眼看出"谁被保护、保护多少"。
//
// 并发不变量（注释级断言：改动本文件或 BoundedLruCache 前，先证明这四条仍成立）
//   I1 缓存锁与预算锁**永不嵌套**。缓存 put() 释放自身锁之后才回调 note_insert()；
//      note_insert() 在调用 victim->cache_trim() 之前不持预算锁（先取客户端快照）。
//      => 不存在 "A 持 cacheA 等 cacheB、B 持 cacheB 等 cacheA" 的 ABBA 死锁。
//   I2 cache_trim() 内不得回调预算（不得再触发 note_insert），否则递归。
//   I3 预算线程不触碰缓存容器，只通过 BudgetClient 的原子读取与 cache_trim()。
//   I4 单条大于 cap 时缓存至少保留最近一条：宁可短暂超预算，也不让调用方拿到空白页；
//      所以 "总量 <= 额度" 的强断言要放宽到 "总量 <= 额度 + 单条最大条目"。
//
// 环境变量（全部可选）：
//   SR_MEM_BUDGET_MB=<MB>   绝对额度；=0 关闭预算（回到改前无全局约束的行为，
//                           用于改前/改后 A/B 与故障排查）
//   SR_MEM_BUDGET_SHARE=<f> 物理内存比例，默认 0.10
//   SR_MEM_BUDGET_MAX_MB=<MB> 比例推导结果的绝对上限，默认 256
//   SR_MEM_TRACE=1          打印统计
// ============================================================
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace mem {

// 一类缓存的统计快照（供 SR_MEM_TRACE 与测试断言复用同一份口径）。
struct CacheSnapshot {
    const char*   name = "";
    std::size_t   bytes = 0;    // 当前占用（字节）
    std::size_t   cap = 0;      // 本类上限（随总预算缩放）
    std::size_t   floor = 0;    // 最低保障额（预算淘汰不得低于此值）
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t evicts = 0;
};

// 缓存侧需要实现的接口。实现方（BoundedLruCache）保证：
//   * cache_bytes / cache_cap / cache_floor / cache_last_use / cache_stats 可在
//     不持锁的情况下调用（内部用原子量）；
//   * cache_trim 必须自己加锁、不得回调预算（否则会递归），返回实际腾出的字节。
class BudgetClient {
public:
    virtual ~BudgetClient() = default;
    virtual const char* cache_name() const = 0;
    virtual std::size_t cache_bytes() const = 0;
    virtual std::size_t cache_cap() const = 0;
    virtual std::size_t cache_floor() const = 0;
    virtual std::uint64_t cache_last_use() const = 0;   // 跨缓存 LRU 排序（越大越新）
    virtual std::size_t cache_trim(std::size_t want) = 0;
    virtual CacheSnapshot cache_stats() const = 0;
};

class MemoryBudget {
public:
    static MemoryBudget& instance();

    bool enabled() const { return limit_ > 0; }
    std::size_t limit() const { return limit_; }

    // 单调访问序号：缓存每次 get/put 取一个，作为跨缓存 LRU 的时间基准。
    std::uint64_t tick();

    void add_client(BudgetClient* client);
    void remove_client(BudgetClient* client);

    // 某类缓存刚变大：总量超预算时做一轮跨缓存淘汰。
    // **调用方不得持有任何缓存锁**（不变量 I1）——BoundedLruCache::put 在解锁后才调它。
    void note_insert();

    std::size_t total_bytes();
    void snapshot(std::vector<CacheSnapshot>& out);
    void dump(const char* reason);   // SR_MEM_TRACE=1 时打印，否则空操作

private:
    MemoryBudget();
    MemoryBudget(const MemoryBudget&) = delete;
    MemoryBudget& operator=(const MemoryBudget&) = delete;

    BudgetClient* pick_victim(const std::vector<BudgetClient*>& clients,
                              const std::vector<BudgetClient*>& blocked) const;

    std::size_t limit_ = 0;
    std::size_t physical_ = 0;
    bool traced_ = false;

    mutable std::mutex mu_;
    std::vector<BudgetClient*> clients_;

    std::atomic<std::uint64_t> tick_{0};
    std::atomic<std::uint64_t> trims_{0};
};

}  // namespace mem
