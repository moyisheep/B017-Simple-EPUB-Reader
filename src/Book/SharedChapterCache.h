#ifndef BOOK_SHARED_CHAPTER_CACHE_H
#define BOOK_SHARED_CHAPTER_CACHE_H

// 进程级共享章节正文缓存：替代每本书独立的 48MB LRU，
// 上限全局生效，多书并存时按最近使用淘汰。

#include "OnDemand.h"
#include "../Platform/CachePolicy.h"
#include <memory>
#include <string>
#include <vector>

namespace bookutil {

inline mem::BoundedLruCache<std::string, std::shared_ptr<std::vector<uint8_t>>>&
sharedChapterCache() {
    // 上限：预算关闭时保持改前的 48MB/512 条；预算开启时按额度 10% 浮动，
    // 最低保障 6%（多书并存时不会被 EPUB 条目缓存挤空）。
    static mem::BoundedLruCache<std::string, std::shared_ptr<std::vector<uint8_t>>> cache(
        "shared-chapter", mem::policy::kSharedChapter, 512);
    return cache;
}

}  // namespace bookutil

#endif  // BOOK_SHARED_CHAPTER_CACHE_H
