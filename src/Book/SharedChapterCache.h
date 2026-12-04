#ifndef BOOK_SHARED_CHAPTER_CACHE_H
#define BOOK_SHARED_CHAPTER_CACHE_H

// 进程级共享章节正文缓存：替代每本书独立的 48MB LRU，
// 上限全局生效，多书并存时按最近使用淘汰。

#include "OnDemand.h"
#include <memory>
#include <string>
#include <vector>

namespace bookutil {

inline BoundedLruCache<std::string, std::shared_ptr<std::vector<uint8_t>>>&
sharedChapterCache() {
    static BoundedLruCache<std::string, std::shared_ptr<std::vector<uint8_t>>> cache(
        48ull * 1024 * 1024, 512);
    return cache;
}

}  // namespace bookutil

#endif  // BOOK_SHARED_CHAPTER_CACHE_H
