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

// ---- 高度表缓存（metrics_cache 表，同一 SQLite 库）----
// key = (book_hash, typo_hash)；value = 每章 chars/heights/states 三组 BLOB。
bool metrics_cache_load(uint64_t book_hash, uint64_t typo_hash,
                        int expect_chapters,
                        std::vector<uint32_t>& chars,
                        std::vector<float>& heights,
                        std::vector<uint8_t>& states);

void metrics_cache_save(uint64_t book_hash, uint64_t typo_hash,
                        const std::vector<uint32_t>& chars,
                        const std::vector<float>& heights,
                        const std::vector<uint8_t>& states);

// 一次性迁移：把旧 <data>/cache/metrics/*.bin 读入 SQLite 后删除文件。
void metrics_cache_migrate_files();

} // namespace ui_portable
