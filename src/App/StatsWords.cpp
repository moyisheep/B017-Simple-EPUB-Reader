// StatsWords.cpp —— 读速的逐书字数来源（App 侧）：从 book_cache 取逐章字节与总字数。
// 单独成文件是为了让 StatsPageData（纯装配）不依赖 BookCache/App 头，
// 测试可以注入手工数据验证口径。
#include "StatsPageData.h"
#include "BookCache.h"

namespace stats_page {

void load_book_words(const std::vector<stats_model::BookStat>& books,
                     std::map<std::string, readstats::BookWords>& out)
{
    for (const auto& b : books) {
        ui_portable::BookCacheData cached;
        if (!ui_portable::book_cache_load_words(b.path, cached)) continue;
        if (cached.totalWords <= 0 || cached.chapterChars.empty()) continue;
        readstats::BookWords words;
        words.total_words = cached.totalWords;
        words.chapter_bytes = cached.chapterChars;
        out[b.path] = std::move(words);
    }
}

} // namespace stats_page
