// B4：冷启动书籍缓存库实现（SQLite WAL，<data>/cache/book_cache.db）。
#include "BookCache.h"

#include "HostInternal.h"

#include "../Platform/Platform.h"

#include "../Book/SqliteDb.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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
        srutil::SqliteStmt st;
        if (!st.prepare(db_.get(),
                "SELECT spine_count,chapter_chars,toc,total_words FROM book_cache "
                "WHERE path=? AND size=? AND mtime=? AND parser_version=?;"))
            return false;
        st.bind_text(1, path);
        st.bind_int64(2, static_cast<sqlite3_int64>(size));
        st.bind_int64(3, static_cast<sqlite3_int64>(mtime));
        st.bind_int(4, kBookParserVersion);
        if (st.step() != SQLITE_ROW) return false;
        const int spine = st.col_int(0);
        int charsN = 0, tocN = 0;
        const void* chars = st.col_blob(1, charsN);
        const void* toc = st.col_blob(2, tocN);
        const int words = st.col_int(3);
        if (spine <= 0) return false;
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
        if (!charsOk && !tocOk) return false;
        out = std::move(d);
        return true;
    }

    bool load_words(const std::string& path, BookCacheData& out) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!ensure_open_locked()) return false;
        srutil::SqliteStmt st;
        if (!st.prepare(db_.get(),
                "SELECT spine_count,chapter_chars,total_words FROM book_cache "
                "WHERE path=?;"))
            return false;
        st.bind_text(1, path);
        if (st.step() != SQLITE_ROW) return false;
        const int spine = st.col_int(0);
        int charsN = 0;
        const void* chars = st.col_blob(1, charsN);
        if (spine <= 0) return false;
        BookCacheData d;
        d.spineCount = spine;
        d.totalWords = st.col_int(2);
        if (chars && charsN == spine * 4) {
            parse_chars(std::string(static_cast<const char*>(chars),
                                    static_cast<size_t>(charsN)),
                        static_cast<size_t>(spine), d.chapterChars);
        }
        out = std::move(d);
        return true;
    }

    void save(const std::string& path, uint64_t size, uint64_t mtime,
              const BookCacheData& data) {
        if (data.spineCount <= 0) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (!ensure_open_locked()) return;
        gc_locked();
        const std::string chars = serialize_chars(data.chapterChars);
        const std::string toc = serialize_toc(data.toc);
        srutil::SqliteStmt st;
        if (!st.prepare(db_.get(),
                "INSERT INTO book_cache(path,size,mtime,parser_version,spine_count,"
                "chapter_chars,toc,total_words,updated_us)"
                " VALUES(?,?,?,?,?,?,?,?,?) "
                "ON CONFLICT(path) DO UPDATE SET size=excluded.size,"
                "mtime=excluded.mtime,parser_version=excluded.parser_version,"
                "spine_count=excluded.spine_count,"
                "chapter_chars=excluded.chapter_chars,toc=excluded.toc,"
                "total_words=excluded.total_words,updated_us=excluded.updated_us;"))
            return;
        st.bind_text(1, path);
        st.bind_int64(2, static_cast<sqlite3_int64>(size));
        st.bind_int64(3, static_cast<sqlite3_int64>(mtime));
        st.bind_int(4, kBookParserVersion);
        st.bind_int(5, data.spineCount);
        st.bind_blob(6, chars.data(), static_cast<int>(chars.size()));
        st.bind_blob(7, toc.data(), static_cast<int>(toc.size()));
        st.bind_int(8, data.totalWords);
        st.bind_int64(9, now_us());
        st.step();
    }

    void update_words(const std::string& path, uint64_t size, uint64_t mtime,
                      int words) {
        if (words <= 0) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (!ensure_open_locked()) return;
        srutil::SqliteStmt st;
        if (!st.prepare(db_.get(),
                "UPDATE book_cache SET total_words=? "
                "WHERE path=? AND size=? AND mtime=? AND parser_version=?;"))
            return;
        st.bind_int(1, words);
        st.bind_text(2, path);
        st.bind_int64(3, static_cast<sqlite3_int64>(size));
        st.bind_int64(4, static_cast<sqlite3_int64>(mtime));
        st.bind_int(5, kBookParserVersion);
        st.step();
    }

    bool metrics_load(uint64_t book_hash, uint64_t typo_hash, int expect,
                      std::vector<uint32_t>& chars,
                      std::vector<float>& heights,
                      std::vector<uint8_t>& states) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!ensure_open_locked()) return false;
        srutil::SqliteStmt st;
        if (!st.prepare(db_.get(),
                "SELECT chapter_count,chars,heights,states FROM metrics_cache"
                " WHERE book_hash=? AND typo_hash=? AND parser_version=?;"))
            return false;
        st.bind_int64(1, static_cast<sqlite3_int64>(book_hash));
        st.bind_int64(2, static_cast<sqlite3_int64>(typo_hash));
        st.bind_int(3, kBookParserVersion);
        if (st.step() != SQLITE_ROW) return false;
        const int n = st.col_int(0);
        if (n != expect || n <= 0) return false;
        int cn = 0, hn = 0, sn = 0;
        const auto* c = st.col_blob(1, cn);
        const auto* h = st.col_blob(2, hn);
        const auto* s = st.col_blob(3, sn);
        if (!c || cn != n * 4 || !h || hn != n * 4 || !s || sn != n)
            return false;
        chars.assign(static_cast<const uint32_t*>(c),
                     static_cast<const uint32_t*>(c) + n);
        heights.assign(static_cast<const float*>(h),
                       static_cast<const float*>(h) + n);
        states.assign(static_cast<const uint8_t*>(s),
                      static_cast<const uint8_t*>(s) + n);
        return true;
    }

    void metrics_save(uint64_t book_hash, uint64_t typo_hash,
                      const std::vector<uint32_t>& chars,
                      const std::vector<float>& heights,
                      const std::vector<uint8_t>& states) {
        if (chars.empty()) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (!ensure_open_locked()) return;
        srutil::SqliteStmt st;
        if (!st.prepare(db_.get(),
                "INSERT INTO metrics_cache(book_hash,typo_hash,parser_version,"
                "chapter_count,chars,heights,states,updated_us)"
                " VALUES(?,?,?,?,?,?,?,?) "
                "ON CONFLICT(book_hash,typo_hash) DO UPDATE SET"
                " parser_version=excluded.parser_version,"
                " chapter_count=excluded.chapter_count,chars=excluded.chars,"
                " heights=excluded.heights,states=excluded.states,"
                "updated_us=excluded.updated_us;"))
            return;
        const int n = static_cast<int>(chars.size());
        st.bind_int64(1, static_cast<sqlite3_int64>(book_hash));
        st.bind_int64(2, static_cast<sqlite3_int64>(typo_hash));
        st.bind_int(3, kBookParserVersion);
        st.bind_int(4, n);
        st.bind_blob(5, chars.data(),
                     static_cast<int>(chars.size() * sizeof(uint32_t)));
        st.bind_blob(6, heights.data(),
                     static_cast<int>(heights.size() * sizeof(float)));
        st.bind_blob(7, states.data(), static_cast<int>(states.size()));
        st.bind_int64(8, now_us());
        st.step();
    }

private:
    bool ensure_open_locked() {
        const std::string want = cache_db_path();
        if (db_ && path_ == want) return true;
        db_.close();
        path_.clear();
        if (!db_.open(want)) return false;
        db_.exec("PRAGMA journal_mode=WAL;");
        if (!db_.exec(
                "CREATE TABLE IF NOT EXISTS book_cache("
                "  path          TEXT PRIMARY KEY,"
                "  size          INTEGER NOT NULL,"
                "  mtime         INTEGER NOT NULL,"
                "  parser_version INTEGER NOT NULL DEFAULT 0,"
                "  spine_count   INTEGER NOT NULL,"
                "  chapter_chars BLOB,"
                "  toc           BLOB,"
                "  total_words   INTEGER NOT NULL DEFAULT 0,"
                "  updated_us    INTEGER NOT NULL DEFAULT 0);"
                "CREATE TABLE IF NOT EXISTS metrics_cache("
                "  book_hash    INTEGER NOT NULL,"
                "  typo_hash    INTEGER NOT NULL,"
                "  parser_version INTEGER NOT NULL DEFAULT 0,"
                "  chapter_count INTEGER NOT NULL,"
                "  chars        BLOB,"
                "  heights      BLOB,"
                "  states       BLOB,"
                "  updated_us   INTEGER NOT NULL DEFAULT 0,"
                "  PRIMARY KEY(book_hash, typo_hash));")) {
            db_.close();
            return false;
        }
        // 旧库补列：CREATE TABLE IF NOT EXISTS 不会给已存在的表加列。
        // 失败（列已存在）无需处理；旧行取默认 0，永远不匹配当前版本 → 自然失效。
        db_.exec("ALTER TABLE book_cache ADD COLUMN parser_version INTEGER NOT NULL DEFAULT 0;");
        db_.exec("ALTER TABLE metrics_cache ADD COLUMN parser_version INTEGER NOT NULL DEFAULT 0;");
        path_ = want;
        gcDone_ = false;
        return true;
    }

    // B4 GC：每次打开库保留最近 512 本，防止长期使用无限增长。
    void gc_locked() {
        if (gcDone_) return;
        gcDone_ = true;
        db_.exec(
            "DELETE FROM book_cache WHERE path NOT IN ("
            "  SELECT path FROM book_cache ORDER BY updated_us DESC LIMIT 512);");
        db_.exec(
            "DELETE FROM metrics_cache WHERE (book_hash, typo_hash) NOT IN ("
            "  SELECT book_hash, typo_hash FROM metrics_cache"
            "  ORDER BY updated_us DESC LIMIT 256)");
    }

    std::mutex mu_;
    srutil::SqliteDb db_;
    std::string path_;
    bool gcDone_ = false;
};

} // namespace

bool book_cache_load(const std::string& path, uint64_t size, uint64_t mtime,
                     BookCacheData& out) {
    return Store::get().load(path, size, mtime, out);
}

bool book_cache_load_words(const std::string& path, BookCacheData& out) {
    return Store::get().load_words(path, out);
}

void book_cache_save(const std::string& path, uint64_t size, uint64_t mtime,
                     const BookCacheData& data) {
    Store::get().save(path, size, mtime, data);
}

void book_cache_update_words(const std::string& path, uint64_t size, uint64_t mtime,
                             int words) {
    Store::get().update_words(path, size, mtime, words);
}

bool metrics_cache_load(uint64_t book_hash, uint64_t typo_hash,
                        int expect_chapters,
                        std::vector<uint32_t>& chars,
                        std::vector<float>& heights,
                        std::vector<uint8_t>& states) {
    return Store::get().metrics_load(book_hash, typo_hash, expect_chapters,
                                     chars, heights, states);
}

void metrics_cache_save(uint64_t book_hash, uint64_t typo_hash,
                        const std::vector<uint32_t>& chars,
                        const std::vector<float>& heights,
                        const std::vector<uint8_t>& states) {
    Store::get().metrics_save(book_hash, typo_hash, chars, heights, states);
}

// 一次性迁移：把旧 <data>/cache/metrics/*.bin 读入 SQLite 后删除。
// 文件名格式 <bookHash16hex>-<typoHash16hex>.bin，SRMET2 二进制格式。
void metrics_cache_migrate_files() {
    std::filesystem::path dir = plat::fs_path_from_utf8(resolve_data_dir());
    dir /= "cache";
    dir /= "metrics";
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return;

    for (auto it = std::filesystem::directory_iterator(dir, ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        const auto& entry = *it;
        if (!entry.is_regular_file(ec)) continue;
        const std::string ext = entry.path().extension().u8string();
        if (ext == ".tmp") { std::filesystem::remove(entry.path(), ec); continue; }
        if (ext != ".bin") continue;

        const std::string stem = entry.path().stem().u8string();
        if (stem.size() != 33 || stem[16] != '-') continue;
        uint64_t bh = 0, th = 0;
        if (std::sscanf(stem.c_str(), "%016llx-%016llx",
                        reinterpret_cast<long long*>(&bh),
                        reinterpret_cast<long long*>(&th)) != 2) continue;

        std::ifstream f(entry.path(), std::ios::binary);
        if (!f) continue;
        char magic[6] = {};
        if (!f.read(magic, 6) || std::memcmp(magic, "SRMET2", 6) != 0) continue;
        uint32_t n = 0;
        if (!f.read(reinterpret_cast<char*>(&n), sizeof(n)) || n > 100000) continue;
        std::vector<uint32_t> chars(n);
        std::vector<float> heights(n);
        std::vector<uint8_t> states(n);
        if (!f.read(reinterpret_cast<char*>(chars.data()), sizeof(uint32_t) * n) ||
            !f.read(reinterpret_cast<char*>(heights.data()), sizeof(float) * n) ||
            !f.read(reinterpret_cast<char*>(states.data()), n)) continue;
        f.close();

        Store::get().metrics_save(bh, th, chars, heights, states);
        std::filesystem::remove(entry.path(), ec);
    }
    std::filesystem::remove(dir, ec);
}

} // namespace ui_portable
