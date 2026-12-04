// B4：冷启动书籍缓存库实现（SQLite WAL，<data>/cache/book_cache.db）。
#include "BookCache.h"

#include "HostInternal.h"

#include "../Platform/Platform.h"

#include <sqlite3.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <utility>

namespace ui_portable {

namespace {

int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string cache_db_path() {
    std::filesystem::path p = plat::fs_path_from_utf8(resolve_data_dir());
    p /= "cache";
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    p /= "book_cache.db";
    const auto u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

void put_u32(std::string& b, uint32_t v) {
    b.push_back(static_cast<char>(v & 0xFF));
    b.push_back(static_cast<char>((v >> 8) & 0xFF));
    b.push_back(static_cast<char>((v >> 16) & 0xFF));
    b.push_back(static_cast<char>((v >> 24) & 0xFF));
}

bool get_u32(const std::string& b, size_t& pos, uint32_t& v) {
    if (pos + 4 > b.size()) return false;
    v = static_cast<uint32_t>(static_cast<unsigned char>(b[pos])) |
        (static_cast<uint32_t>(static_cast<unsigned char>(b[pos + 1])) << 8) |
        (static_cast<uint32_t>(static_cast<unsigned char>(b[pos + 2])) << 16) |
        (static_cast<uint32_t>(static_cast<unsigned char>(b[pos + 3])) << 24);
    pos += 4;
    return true;
}

std::string serialize_chars(const std::vector<uint32_t>& chars) {
    std::string b;
    b.reserve(chars.size() * 4);
    for (uint32_t v : chars) put_u32(b, v);
    return b;
}

bool parse_chars(const std::string& b, size_t expect, std::vector<uint32_t>& out) {
    if (b.size() != expect * 4) return false;
    std::vector<uint32_t> chars;
    chars.reserve(expect);
    size_t pos = 0;
    for (size_t i = 0; i < expect; ++i) {
        uint32_t v = 0;
        if (!get_u32(b, pos, v)) return false;
        chars.push_back(v);
    }
    out = std::move(chars);
    return true;
}

// ---- 序列化：chapter_chars = u32 LE 数组；toc = "SRT2" + count +
//      [order,spine,label,href,fragment]。旧格式（无魔数）读取即视为未命中。 ----
std::string serialize_toc(const std::vector<CachedNavPoint>& toc) {
    std::string b;
    b.reserve(16 + toc.size() * 32);
    b += "SRT2";
    put_u32(b, static_cast<uint32_t>(toc.size()));
    for (const auto& n : toc) {
        put_u32(b, static_cast<uint32_t>(n.order));
        put_u32(b, static_cast<uint32_t>(n.spine));
        put_u32(b, static_cast<uint32_t>(n.label.size()));
        b += n.label;
        put_u32(b, static_cast<uint32_t>(n.href.size()));
        b += n.href;
        put_u32(b, static_cast<uint32_t>(n.fragment.size()));
        b += n.fragment;
    }
    return b;
}

bool parse_toc(const std::string& b, std::vector<CachedNavPoint>& out) {
    if (b.size() < 8 || b.compare(0, 4, "SRT2") != 0) return false;
    size_t pos = 4;
    uint32_t count = 0;
    if (!get_u32(b, pos, count)) return false;
    if (count > 100000) return false;
    std::vector<CachedNavPoint> toc;
    toc.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t order = 0, spine = 0, llen = 0, hlen = 0, flen = 0;
        if (!get_u32(b, pos, order) || !get_u32(b, pos, spine) ||
            !get_u32(b, pos, llen))
            return false;
        if (pos + llen > b.size()) return false;
        CachedNavPoint n;
        n.order = static_cast<int>(order);
        n.spine = static_cast<int>(static_cast<int32_t>(spine));
        n.label.assign(b, pos, llen);
        pos += llen;
        if (!get_u32(b, pos, hlen) || pos + hlen > b.size()) return false;
        n.href.assign(b, pos, hlen);
        pos += hlen;
        if (!get_u32(b, pos, flen) || pos + flen > b.size()) return false;
        n.fragment.assign(b, pos, flen);
        pos += flen;
        toc.push_back(std::move(n));
    }
    out = std::move(toc);
    return true;
}

class Store {
public:
    static Store& get() {
        static Store s;
        return s;
    }

    bool load(const std::string& path, uint64_t size, uint64_t mtime,
              BookCacheData& out) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!ensure_open_locked()) return false;
        gc_locked();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT spine_count,chapter_chars,toc,total_words FROM book_cache "
                "WHERE path=? AND size=? AND mtime=?;",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(st, 1, path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, static_cast<sqlite3_int64>(size));
        sqlite3_bind_int64(st, 3, static_cast<sqlite3_int64>(mtime));
        bool found = false;
        if (sqlite3_step(st) == SQLITE_ROW) {
            const int spine = sqlite3_column_int(st, 0);
            const void* chars = sqlite3_column_blob(st, 1);
            const int charsN = sqlite3_column_bytes(st, 1);
            const void* toc = sqlite3_column_blob(st, 2);
            const int tocN = sqlite3_column_bytes(st, 2);
            const int words = sqlite3_column_int(st, 3);
            if (spine > 0) {
                BookCacheData d;
                d.spineCount = spine;
                d.totalWords = words;
                const bool charsOk = charsN == spine * 4 && chars &&
                    parse_chars(std::string(static_cast<const char*>(chars),
                                            static_cast<size_t>(charsN)),
                                static_cast<size_t>(spine), d.chapterChars);
                const bool tocOk = toc && tocN > 0 &&
                    parse_toc(std::string(static_cast<const char*>(toc),
                                          static_cast<size_t>(tocN)), d.toc);
                if (charsOk || tocOk) {
                    out = std::move(d);
                    found = true;
                }
            }
        }
        sqlite3_finalize(st);
        return found;
    }

    void save(const std::string& path, uint64_t size, uint64_t mtime,
              const BookCacheData& data) {
        if (data.spineCount <= 0) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (!ensure_open_locked()) return;
        gc_locked();
        const std::string chars = serialize_chars(data.chapterChars);
        const std::string toc = serialize_toc(data.toc);
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO book_cache(path,size,mtime,spine_count,"
                "chapter_chars,toc,total_words,updated_us) VALUES(?,?,?,?,?,?,?,?) "
                "ON CONFLICT(path) DO UPDATE SET size=excluded.size,"
                "mtime=excluded.mtime,spine_count=excluded.spine_count,"
                "chapter_chars=excluded.chapter_chars,toc=excluded.toc,"
                "total_words=excluded.total_words,updated_us=excluded.updated_us;",
                -1, &st, nullptr) != SQLITE_OK)
            return;
        sqlite3_bind_text(st, 1, path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, static_cast<sqlite3_int64>(size));
        sqlite3_bind_int64(st, 3, static_cast<sqlite3_int64>(mtime));
        sqlite3_bind_int(st, 4, data.spineCount);
        sqlite3_bind_blob(st, 5, chars.data(), static_cast<int>(chars.size()),
                          SQLITE_TRANSIENT);
        sqlite3_bind_blob(st, 6, toc.data(), static_cast<int>(toc.size()),
                          SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 7, data.totalWords);
        sqlite3_bind_int64(st, 8, now_us());
        sqlite3_step(st);
        sqlite3_finalize(st);
    }

    void update_words(const std::string& path, uint64_t size, uint64_t mtime,
                      int words) {
        if (words <= 0) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (!ensure_open_locked()) return;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "UPDATE book_cache SET total_words=? WHERE path=? AND size=? AND mtime=?;",
                -1, &st, nullptr) != SQLITE_OK)
            return;
        sqlite3_bind_int(st, 1, words);
        sqlite3_bind_text(st, 2, path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, static_cast<sqlite3_int64>(size));
        sqlite3_bind_int64(st, 4, static_cast<sqlite3_int64>(mtime));
        sqlite3_step(st);
        sqlite3_finalize(st);
    }

private:
    bool ensure_open_locked() {
        const std::string want = cache_db_path();
        if (db_ && path_ == want) return true;
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        path_.clear();
        if (sqlite3_open(want.c_str(), &db_) != SQLITE_OK) {
            if (db_) sqlite3_close(db_);
            db_ = nullptr;
            return false;
        }
        sqlite3_busy_timeout(db_, 2000);
        sqlite3_exec(db_, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
        sqlite3_exec(db_,
                     "CREATE TABLE IF NOT EXISTS book_cache("
                     "  path          TEXT PRIMARY KEY,"
                     "  size          INTEGER NOT NULL,"
                     "  mtime         INTEGER NOT NULL,"
                     "  spine_count   INTEGER NOT NULL,"
                     "  chapter_chars BLOB,"
                     "  toc           BLOB,"
                     "  total_words   INTEGER NOT NULL DEFAULT 0,"
                     "  updated_us    INTEGER NOT NULL DEFAULT 0);",
                     nullptr, nullptr, nullptr);
        path_ = want;
        gcDone_ = false;
        return true;
    }

    // B4 GC：每次打开库保留最近 512 本，防止长期使用无限增长。
    void gc_locked() {
        if (gcDone_) return;
        gcDone_ = true;
        sqlite3_exec(db_,
            "DELETE FROM book_cache WHERE path NOT IN ("
            "  SELECT path FROM book_cache ORDER BY updated_us DESC LIMIT 512);",
            nullptr, nullptr, nullptr);
    }

    std::mutex mu_;
    sqlite3* db_ = nullptr;
    std::string path_;
    bool gcDone_ = false;
};

} // namespace

bool book_cache_load(const std::string& path, uint64_t size, uint64_t mtime,
                     BookCacheData& out) {
    return Store::get().load(path, size, mtime, out);
}

void book_cache_save(const std::string& path, uint64_t size, uint64_t mtime,
                     const BookCacheData& data) {
    Store::get().save(path, size, mtime, data);
}

void book_cache_update_words(const std::string& path, uint64_t size, uint64_t mtime,
                             int words) {
    Store::get().update_words(path, size, mtime, words);
}

} // namespace ui_portable
