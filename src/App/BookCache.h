// B4：冷启动书籍缓存库（<data>/cache/book_cache.db）。
// 存 TOC/逐章字符数/总字数；键 = path + size + mtime + 解析器版本，任一变动即失效。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ui_portable {

// 解析器版本（缓存键的一部分）。
// 语义：src/Book 下任何改变 spine 划分 / 目录内容 / 字数口径的改动都必须 +1。
// 否则文件没变而解析器变了，用户会一直读到旧的目录与字数，且没有任何自愈路径。
// +1 的代价是每本书首次打开重算一次 TOC/字数/高度表。
// 变更历史：
//   1 = 初版（B4 起）
//   2 = SIMP-15：TXT 章节识别 + 章节对齐分块；HTML/Markdown 标题树目录
inline constexpr int kBookParserVersion = 2;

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
// 统计页用：只按 path 取（不校验 size/mtime，读到的是缓存快照）。
// 找不到 / spine_count 无效返回 false；total_words 可能是 0（字数统计还没回填）。
bool book_cache_load_words(const std::string& path, BookCacheData& out);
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
