// B4：冷启动书籍缓存库（<data>/cache/book_cache.db）。
// 存 TOC/逐章字符数/总字数；键 = path + size + mtime，文件变动即失效。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ui_portable {

struct CachedNavPoint {
    std::string label;
    std::string href;
    int order = 0;
    int spine = -1;        // B3：解析期归一化的 spine 下标（-1=未命中）
    std::string fragment;  // B3：章内片段（不含 '#'）
};

struct BookCacheData {
    int spineCount = 0;
    std::vector<uint32_t> chapterChars;
    int totalWords = 0;
    std::vector<CachedNavPoint> toc;
};

bool book_cache_load(const std::string& path, uint64_t size, uint64_t mtime,
                     BookCacheData& out);
void book_cache_save(const std::string& path, uint64_t size, uint64_t mtime,
                     const BookCacheData& data);
// 延迟字数统计完成后回填（仅当行键仍匹配）。
void book_cache_update_words(const std::string& path, uint64_t size, uint64_t mtime,
                             int words);

} // namespace ui_portable
