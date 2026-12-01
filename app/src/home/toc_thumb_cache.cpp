// TocThumbCache.cpp — F15 有界 LRU 缩略图缓存实现（见 TocThumbCache.h）。
#include "toc_thumb_cache.h"

namespace toc_thumb {

BoundedCache::BoundedCache(std::size_t capacity) : cap_(capacity == 0 ? 1 : capacity) {}

bool BoundedCache::get(const std::string& key, Thumb& out)
{
    auto it = map_.find(key);
    if (it == map_.end()) return false;
    lru_.splice(lru_.begin(), lru_, it->second.first);   // 提到最近使用端
    out = it->second.second;
    return true;
}

void BoundedCache::put(const std::string& key, Thumb thumb)
{
    auto it = map_.find(key);
    if (it != map_.end()) {
        it->second.second = std::move(thumb);
        lru_.splice(lru_.begin(), lru_, it->second.first);
        return;
    }
    lru_.push_front(key);
    map_[key] = {lru_.begin(), std::move(thumb)};
    while (map_.size() > cap_) {
        const std::string oldest = lru_.back();
        lru_.pop_back();
        map_.erase(oldest);
    }
}

void BoundedCache::clear()
{
    lru_.clear();
    map_.clear();
}

void BoundedCache::set_capacity(std::size_t capacity)
{
    cap_ = capacity == 0 ? 1 : capacity;
    while (map_.size() > cap_) {
        const std::string oldest = lru_.back();
        lru_.pop_back();
        map_.erase(oldest);
    }
}

std::string make_key(const std::string& bookPath, int spine)
{
    return bookPath + "#" + std::to_string(spine);
}

} // namespace toc_thumb
