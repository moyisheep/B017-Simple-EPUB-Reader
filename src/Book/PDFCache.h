#ifndef PDF_CACHE_H
#define PDF_CACHE_H

// PDFCache.h —— pdfdoc 库内字节上限 LRU（独立库小件，头文件实现）
//
// 约束（方案 §5.3 / §5.3.1）：
//   * 库内只留解析复用必需的小缓存（对象/xref、DisplayList、解码后的字体与图像）；
//   * 上限由宿主经 PDFOptions 传入，不读环境变量、不接 mem::MemoryBudget 单例；
//   * 线程安全（一把互斥锁）；keep_last=true 时单条大于上限也保留最近一条（重算贵）。

#include <cstddef>
#include <list>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace pdfdoc {

template <class K, class V>
class PDFCache {
 public:
    PDFCache() = default;
    explicit PDFCache(std::size_t max_bytes, bool keep_last = false)
        : max_bytes_(max_bytes), keep_last_(keep_last) {}

    bool get(const K& key, V& out) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = map_.find(key);
        if (it == map_.end()) return false;
        order_.splice(order_.begin(), order_, it->second);
        out = it->second->value;
        return true;
    }

    void put(const K& key, V value, std::size_t bytes) {
        if (max_bytes_ == 0) return;  // 0 = 不缓存
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = map_.find(key);
        if (it != map_.end()) {
            total_ -= it->second->bytes;
            it->second->value = std::move(value);
            it->second->bytes = bytes;
            total_ += bytes;
            order_.splice(order_.begin(), order_, it->second);
            evict_locked();
            return;
        }
        order_.push_front(Entry{key, std::move(value), bytes});
        map_.emplace(key, order_.begin());
        total_ += bytes;
        evict_locked();
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mtx_);
        order_.clear();
        map_.clear();
        total_ = 0;
    }

    std::size_t total_bytes() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return total_;
    }

    std::size_t count() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return order_.size();
    }

    std::size_t max_bytes() const { return max_bytes_; }

 private:
    struct Entry {
        K key;
        V value;
        std::size_t bytes = 0;
    };

    void evict_locked() {
        while (total_ > max_bytes_ && !order_.empty()) {
            if (keep_last_ && order_.size() == 1) break;
            const Entry& victim = order_.back();
            total_ -= victim.bytes;
            map_.erase(victim.key);
            order_.pop_back();
        }
    }

    mutable std::mutex mtx_;
    std::list<Entry> order_;                                             // 最近使用在前
    std::unordered_map<K, typename std::list<Entry>::iterator> map_;
    std::size_t total_ = 0;
    std::size_t max_bytes_ = 0;
    bool keep_last_ = false;
};

}  // namespace pdfdoc

#endif  // PDF_CACHE_H
