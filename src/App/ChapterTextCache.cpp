// B4：进程级共享章节纯文本缓存实现（32MB / 4096 条上限）。
#include "ChapterTextCache.h"
#include "../Platform/CachePolicy.h"

#include "../Book/OnDemand.h"

#include <cstdint>

namespace ui_portable {

namespace {

struct Entry {
    std::weak_ptr<Book> owner;
    std::shared_ptr<const std::string> text;
};

using Cache = mem::BoundedLruCache<std::string, std::shared_ptr<Entry>>;

Cache& cache() {
    // 滚动/搜索路径的一等公民：上限 8% 额度，最低保障 5%——预算吃紧时它最多
    // 缩到 5%，不会被 EPUB 条目或漫画页缓存挤到 0（那会让滚动反复重算纯文本）。
    static Cache c("chapter-text", mem::policy::kChapterText, 4096);
    return c;
}

std::string make_key(Book* book, int spine) {
    return std::to_string(reinterpret_cast<uintptr_t>(book)) + "#" +
           std::to_string(spine);
}

// 估算条目内存：正文 + 键 + 条目壳，供字节预算记账。
size_t entry_bytes(const std::string& key, const std::string& text) {
    return text.size() + key.size() + sizeof(Entry) + 48;
}

} // namespace

std::shared_ptr<const std::string> chapter_text_cache_get(Book* book, int spine) {
    if (!book) return {};
    std::shared_ptr<Entry> e;
    const std::string key = make_key(book, spine);
    if (!cache().get(key, e) || !e || !e->text) return {};
    const auto owner = e->owner.lock();
    if (!owner || owner.get() != book) return {};   // 旧条目（Book 已释放）
    return e->text;
}

void chapter_text_cache_put(const std::shared_ptr<Book>& book, int spine,
                            std::shared_ptr<const std::string> text) {
    if (!book || !text) return;
    const std::string key = make_key(book.get(), spine);
    auto e = std::make_shared<Entry>();
    e->owner = book;
    e->text = std::move(text);
    cache().put(key, std::move(e), entry_bytes(key, *e->text));
}

} // namespace ui_portable
