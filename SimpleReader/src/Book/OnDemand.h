#ifndef BOOK_ON_DEMAND_H
#define BOOK_ON_DEMAND_H

// 全格式按需加载共享基础设施（2026-12-01 解析器安全修复 + 按需加载改造）。
//
// 设计口径（用户拍板）：
//   * 取消所有“整文件大小上限”——任意大小的书都应能打开；
//   * 内存受控靠“有界 LRU 缓存 + 章节/条目惰性解压 + 累计解压闸门”，
//     而不是在 open/load 热路径按容器字节数拒绝；
//   * 累计闸门只在“条目解压/取页”路径生效，绝不以累计总量为由拒绝打开大书。
//
// 本头文件为纯标准库 header-only，不新增 .cpp，因此无需改动 core.cmake 源集。

#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <list>
#include <unordered_map>
#include <mutex>
#include <string>
#include <vector>
#include <algorithm>

#include "../Platform/Platform.h"

namespace bookutil {

// ---------------------------------------------------------------------------
// 只读随机访问文件句柄（按需/分块读取，不把整文件读入内存）。
//
// 供 PDF / MOBI / CHM / CBR 等容器解析器作 backing store：load 期只定位目录、
// 记录索引等小头部；条目/记录/页载荷在 get_* 时按偏移 read_at 按需取回，
// 进程驻留内存与文件大小解耦。内部互斥锁串行化底层 FILE* 的 seek/read
// （pdfium 回调与 worker/UI 线程可能并发进入）。
// ---------------------------------------------------------------------------
class RandomAccessFile {
public:
    RandomAccessFile() = default;
    ~RandomAccessFile() { close(); }
    RandomAccessFile(const RandomAccessFile&) = delete;
    RandomAccessFile& operator=(const RandomAccessFile&) = delete;

    bool open(const std::string& utf8_path) {
        close();
        f_ = plat::fopen_utf8(utf8_path, "rb");
        if (!f_) return false;
        if (plat::fseek64(f_, 0, SEEK_END) != 0) { close(); return false; }
        const long long sz = plat::ftell64(f_);
        if (sz < 0) { close(); return false; }
        size_ = static_cast<uint64_t>(sz);
        plat::fseek64(f_, 0, SEEK_SET);
        return true;
    }

    void close() {
        std::lock_guard<std::mutex> lk(mtx_);
        if (f_) { std::fclose(f_); f_ = nullptr; }
        size_ = 0;
    }

    bool open() const { return f_ != nullptr; }
    uint64_t size() const { return size_; }

    bool range_ok(uint64_t off, uint64_t len) const {
        return off <= size_ && len <= size_ - off;
    }

    // 按偏移读满 len 字节；越界 / 短读返回 false。
    bool read_at(uint64_t off, void* buf, size_t len) const {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!f_ || !buf || !range_ok(off, len)) return false;
        if (len == 0) return true;
        if (plat::fseek64(f_, static_cast<long long>(off), SEEK_SET) != 0) return false;
        return std::fread(buf, 1, len, f_) == len;
    }

    // 按偏移取回一段（越界返回空 vector）。
    std::vector<uint8_t> read_vec(uint64_t off, uint64_t len) const {
        std::vector<uint8_t> out;
        if (!range_ok(off, len)) return out;
        out.resize(static_cast<size_t>(len));
        if (!read_at(off, out.data(), out.size())) out.clear();
        return out;
    }

private:
    mutable std::mutex mtx_;
    FILE* f_ = nullptr;
    uint64_t size_ = 0;
};


// ---------------------------------------------------------------------------
// 有界 LRU 缓存（线程安全；按字节预算 + 条目数双上限）。
// 用于归档格式（CBZ/CBR/EPUB 等）按需解压后的条目驻留，避免换入换出间峰值内存。
// V 需可拷贝（建议 std::shared_ptr<std::vector<uint8_t>> 零拷贝共享）。
// ---------------------------------------------------------------------------
template <class K, class V>
class BoundedLruCache {
public:
    BoundedLruCache(size_t max_bytes, size_t max_entries = 4096)
        : max_bytes_(max_bytes), max_entries_(max_entries) {}

    bool get(const K& key, V& out) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = map_.find(key);
        if (it == map_.end()) return false;
        lru_.splice(lru_.begin(), lru_, it->second.lru);   // 命中移到队首
        out = it->second.value;
        return true;
    }

    void put(const K& key, V value, size_t bytes) {
        std::lock_guard<std::mutex> lk(mu_);
        auto old = map_.find(key);
        if (old != map_.end()) {
            bytes_ -= old->second.bytes;
            lru_.erase(old->second.lru);
            map_.erase(old);
        }
        // 单条本身超过字节预算：不入库（调用方仍可把该条直接返回给上层），
        // 避免一条超大条目把整个缓存预算击穿。
        if (bytes > max_bytes_) return;
        while (!lru_.empty() &&
               (bytes_ + bytes > max_bytes_ || map_.size() >= max_entries_)) {
            auto vit = map_.find(lru_.back());
            bytes_ -= vit->second.bytes;
            map_.erase(vit);
            lru_.pop_back();
        }
        auto lit = lru_.insert(lru_.begin(), key);
        map_.emplace(key, Entry{std::move(value), lit, bytes});
        bytes_ += bytes;
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mu_);
        map_.clear();
        lru_.clear();
        bytes_ = 0;
    }

    size_t bytes() const { std::lock_guard<std::mutex> lk(mu_); return bytes_; }
    size_t size() const  { std::lock_guard<std::mutex> lk(mu_); return map_.size(); }

private:
    struct Entry {
        V value;
        typename std::list<K>::iterator lru;
        size_t bytes;
    };
    mutable std::mutex mu_;
    std::list<K> lru_;                       // 队首 = 最近使用
    std::unordered_map<K, Entry> map_;
    size_t max_bytes_;
    size_t max_entries_;
    size_t bytes_ = 0;
};

// ---------------------------------------------------------------------------
// 跨条目累计解压闸门（F5 调和口径）。
//
// 保留单条目/单记录解压上限与压缩比防线（调用方在解压前按中央目录声明尺寸预检）；
// 本闸门在“整本归档累计解压字节 / 累计压缩比”维度做资源放大兜底：
//   * 阈值取宽松安全值（默认累计输出 8GiB、累计压缩比 200:1），正常书籍远低于此；
//   * 一旦跳闸，仅拒绝“后续条目”的解压（allow()=false），已缓存内容仍可读取，
//     load()/打开书籍本身绝不因累计量被拒绝；
//   * 每次 load/clear 调用 reset()。
//
// 调用方自行串行化（EPUB/CBZ 已持各自互斥锁），本类不加内部锁。
// ---------------------------------------------------------------------------
class ArchiveExtractGate {
public:
    explicit ArchiveExtractGate(uint64_t max_total_out = 8ull * 1024 * 1024 * 1024,
                                uint64_t max_cum_ratio = 200)
        : max_total_out_(max_total_out), max_cum_ratio_(max_cum_ratio) {}

    void reset() {
        total_out_ = 0;
        total_in_ = 0;
        tripped_ = false;
    }

    // 解压前预检：本次（comp_size 压缩字节 / uncomp_size 解压字节）是否允许。
    // 不修改累计状态；真正解压成功后调用 commit()。
    bool allow(uint64_t comp_size, uint64_t uncomp_size) const {
        if (tripped_) return false;
        if (uncomp_size == 0) return true;
        if (total_out_ + uncomp_size > max_total_out_) return false;
        const uint64_t new_in = total_in_ + comp_size;
        const uint64_t new_out = total_out_ + uncomp_size;
        if (new_in > 0 && new_out > max_cum_ratio_ * new_in) return false;
        return true;
    }

    // 解压成功后累计。
    void commit(uint64_t comp_size, uint64_t uncomp_size) {
        total_out_ += uncomp_size;
        total_in_ += comp_size;
        if (total_out_ > max_total_out_ ||
            (total_in_ > 0 && total_out_ > max_cum_ratio_ * total_in_)) {
            tripped_ = true;
        }
    }

    bool tripped() const { return tripped_; }
    uint64_t total_out() const { return total_out_; }
    uint64_t total_in() const { return total_in_; }

private:
    uint64_t max_total_out_;
    uint64_t max_cum_ratio_;
    uint64_t total_out_ = 0;
    uint64_t total_in_ = 0;
    bool tripped_ = false;
};

} // namespace bookutil

#endif // BOOK_ON_DEMAND_H
