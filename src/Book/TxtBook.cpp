#include "TxtBook.h"
#include "TextUtil.h"
#include "OnDemand.h"
#include "WordCount.h"
#include <fstream>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <mutex>

// ==================== 内部实现 ====================
//
// 按需加载改造（2026-12-01，F6 + 全格式按需口径）：
// 旧实现 load() 一次性读入整文件、detect_and_convert 整册转码、build_chunks 再把
// 全部 HTML 片段驻留 impl->chunks，大 TXT 内存偏高且逐行多次字符串拷贝。
// 新实现：
//   1. load() 仅流式扫描文件建立“块字节区间 + 目录标签”索引（O(块数) 内存，
//      不保留正文），取消 64MB 整文件上限，任意大小 TXT 均可打开；
//   2. get_string("#cN") 时按区间 seek 读取该块、按需转码、就地转义渲染，
//      渲染结果进有界 LRU（默认 16MB / 12 块），章节惰性解析；
//   3. 转义直接写入输出串（append_escaped_html），消除 seg/esc 中间副本（F6）。

namespace {

    constexpr size_t TXT_INDEX_BLOCK = 256 * 1024;     // 索引扫描读块
    constexpr size_t TXT_CHUNK_TARGET = 128 * 1024;    // 每块目标原始字节
    constexpr size_t TXT_CHUNK_HARD_CAP = 512 * 1024;  // 无换行超长行的强制切分上限
    constexpr size_t TXT_CACHE_BYTES = 16ull * 1024 * 1024;
    constexpr size_t TXT_CACHE_ENTRIES = 12;

    enum class TxtEnc { Utf8, Utf16Le, Utf16Be, Acp };

    // 章节标题探测：短行且形如「第…章/节/回/卷/篇/集」或 "Chapter N"
    bool is_chapter_line(const std::string& line) {
        if (line.empty() || line.size() > 60) return false;
        if (line.compare(0, 3, "\xE7\xAC\xAC") == 0) {   // 「第」
            const char* keys[] = { "\xE7\xAB\xA0"   /* 章 */,
                                   "\xE8\x8A\x82"   /* 节 */,
                                   "\xE5\x9B\x9E"   /* 回 */,
                                   "\xE5\x8D\xB7"   /* 卷 */,
                                   "\xE7\xAF\x87"   /* 篇 */,
                                   "\xE9\x9B\x86" }; /* 集 */
            const size_t win = std::min<size_t>(line.size(), 30);
            for (const char* k : keys) {
                const size_t p = line.find(k, 3);
                if (p != std::string::npos && p <= win) return true;
            }
            return false;
        }
        if (line.rfind("Chapter", 0) == 0 || line.rfind("CHAPTER", 0) == 0) return true;
        return false;
    }

    // 解码一段原始字节为 UTF-8（按检测到的编码）。
    std::string decode_range(const std::vector<uint8_t>& raw, TxtEnc enc) {
        std::string out;
        if (enc == TxtEnc::Utf16Le) {
            bookutil::convert_utf16(raw, 0, false, out);
        } else if (enc == TxtEnc::Utf16Be) {
            bookutil::convert_utf16(raw, 0, true, out);
        } else {
            // UTF-8 / ACP：无 BOM 时严格 UTF-8 校验，失败分块回退 ACP（text_util）。
            bookutil::detect_and_convert(raw, out);
        }
        return out;
    }

    // 在当前累积缓冲中找“最后一个换行”的切分位置（换行之后的偏移）；无则 npos。
    size_t last_newline_cut(const std::vector<uint8_t>& cur, TxtEnc enc) {
        for (size_t i = cur.size(); i-- > 0;) {
            if (cur[i] != 0x0A) continue;
            if (enc == TxtEnc::Utf16Le) {
                // LE 换行 = 0A 00；块起点为偶数偏移，0A 位于偶数字节。
                if (i + 1 < cur.size() && cur[i + 1] == 0x00 && (i & 1u) == 0)
                    return i + 2;
            } else if (enc == TxtEnc::Utf16Be) {
                // BE 换行 = 00 0A；0A 位于奇数字节。
                if (i > 0 && cur[i - 1] == 0x00 && (i & 1u) == 1)
                    return i + 1;
            } else {
                return i + 1;
            }
        }
        return std::string::npos;
    }

    // 超长无换行行的强制切分对齐：UTF-8 回退到字符边界，UTF-16 对齐偶数字节。
    size_t aligned_force_cut(const std::vector<uint8_t>& cur, size_t want, TxtEnc enc) {
        size_t cut = std::min(want, cur.size());
        if (enc == TxtEnc::Utf16Le || enc == TxtEnc::Utf16Be) {
            cut &= ~size_t(1);
            if (cut == 0) cut = std::min<size_t>(2, cur.size());
            return cut;
        }
        while (cut > 0 && cut < cur.size() && (cur[cut] & 0xC0) == 0x80) --cut;
        if (cut == 0) cut = std::min<size_t>(1, cur.size());
        return cut;
    }

} // anonymous namespace

// ==================== Impl ====================

struct TextBook::Impl {
    struct ChunkIndex {
        uint64_t offset = 0;
        uint64_t length = 0;
        std::string label;
    };

    std::string book_path;
    std::string current_dir;
    std::string title;
    TxtEnc enc = TxtEnc::Utf8;
    std::vector<ChunkIndex> chunks;        // 块字节区间 + 目录标签（惰性取块）
    OCFPackage package;
    std::vector<OCFRef> spine;
    // 字数惰性统计（首次 get_total_words 计算后缓存；不参与 load 热路径）
    size_t total_words = 0;
    bool words_computed = false;
    // B6：最近一次 load 失败类别与可展示文案（成功后清空）。
    std::string error;
    LoadErrorKind error_kind = LoadErrorKind::None;

    mutable std::mutex mtx;
    // load() 成功置位；clear() 复位（未 load 实例 format_info 返回空）。
    bool loaded = false;
    // 渲染后 HTML 有界 LRU（#cN → 完整文档），章节惰性解析。
    bookutil::BoundedLruCache<std::string, std::string> html_cache{
        TXT_CACHE_BYTES, TXT_CACHE_ENTRIES};

    void clear() {
        book_path.clear();
        current_dir.clear();
        title.clear();
        chunks.clear();
        package = OCFPackage();
        spine.clear();
        error.clear();
        error_kind = LoadErrorKind::None;
        total_words = 0;
        words_computed = false;
        html_cache.clear();
        loaded = false;
    }
};

TextBook::TextBook() : impl(std::make_unique<Impl>()) {}
TextBook::~TextBook() = default;

// ==================== 加载（流式建索引，不保留正文） ====================

bool TextBook::load(const std::string& path) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    impl->clear();   // 已持 impl->mtx，直接清 Impl（公共 clear() 会重复加锁）
    if (path.empty()) {
        impl->error = "文件路径为空";
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存
    impl->book_path = path8;
    const size_t slash = path8.find_last_of("/\\");
    impl->current_dir = (slash != std::string::npos)
        ? path8.substr(0, slash + 1) : "./";

    std::ifstream f(bookutil::os_path(path8), std::ios::binary | std::ios::ate);
    if (!f) {
        impl->error = "无法打开文本文件（不存在或没有读取权限）：" + path8;
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    const std::streamoff fsz = f.tellg();
    if (fsz < 0) {   // 不再设整文件大小上限（按需加载口径）
        impl->error = "无法读取文件大小（文件可能被占用或读取失败）";
        impl->error_kind = LoadErrorKind::Io;
        return false;
    }

    // ---- 编码探测（读头部，不整册读入） ----
    uint64_t index_start = 0;
    {
        std::vector<uint8_t> head(static_cast<size_t>(std::min<std::streamoff>(fsz, 64 * 1024)));
        if (!head.empty()) {
            f.seekg(0, std::ios::beg);
            f.read(reinterpret_cast<char*>(head.data()),
                   static_cast<std::streamsize>(head.size()));
        }
        if (head.size() >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF) {
            impl->enc = TxtEnc::Utf8;
            index_start = 3;
        } else if (head.size() >= 2 && head[0] == 0xFF && head[1] == 0xFE) {
            impl->enc = TxtEnc::Utf16Le;
            index_start = 2;
        } else if (head.size() >= 2 && head[0] == 0xFE && head[1] == 0xFF) {
            impl->enc = TxtEnc::Utf16Be;
            index_start = 2;
        } else {
            // 无 BOM：头部严格 UTF-8 校验，通过则 UTF-8，否则按 ACP（分块回退）。
            bool strict_utf8 = false;
            if (!head.empty()) {
                strict_utf8 = !plat::utf8_to_utf16(
                    reinterpret_cast<const char*>(head.data()), head.size()).empty();
            }
            impl->enc = strict_utf8 ? TxtEnc::Utf8 : TxtEnc::Acp;
        }
    }

    // 标题 = 文件名（去扩展名）
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    impl->title = name;

    // ---- 流式扫描：按行边界切块，仅记录区间与标签 ----
    f.clear();
    f.seekg(static_cast<std::streamoff>(index_start), std::ios::beg);
    auto emit_chunk = [&](uint64_t abs_off, size_t len, const uint8_t* data) {
        if (len == 0) return;
        // 标签：解码块首行（最多 120 字节）探测章节标题。
        std::string label;
        {
            const size_t probe_len = std::min<size_t>(len, 120);
            std::vector<uint8_t> probe(data, data + probe_len);
            std::string head_utf8 = decode_range(probe, impl->enc);
            size_t le = head_utf8.find('\n');
            if (le != std::string::npos) head_utf8.resize(le);
            if (!head_utf8.empty() && head_utf8.back() == '\r') head_utf8.pop_back();
            if (is_chapter_line(head_utf8)) {
                // 目录标签按字节预算截断：必须停在 UTF-8 字符边界，避免切出半截汉字。
                constexpr size_t kLabelClipBytes = 48;
                label = bookutil::utf8_clip(head_utf8, kLabelClipBytes);
            }
        }
        if (label.empty())
            label = "第 " + std::to_string(impl->chunks.size() + 1) + " 部分";
        impl->chunks.push_back({abs_off, static_cast<uint64_t>(len), std::move(label)});
    };

    std::vector<uint8_t> cur;
    cur.reserve(TXT_CHUNK_HARD_CAP + TXT_INDEX_BLOCK);
    uint64_t cur_start = index_start;
    std::vector<uint8_t> block(TXT_INDEX_BLOCK);

    while (f) {
        f.read(reinterpret_cast<char*>(block.data()),
               static_cast<std::streamsize>(block.size()));
        const size_t got = static_cast<size_t>(f.gcount());
        if (got == 0) break;
        cur.insert(cur.end(), block.begin(), block.begin() + got);

        while (cur.size() >= TXT_CHUNK_TARGET) {
            size_t cut = last_newline_cut(cur, impl->enc);
            if (cut == std::string::npos || cut < TXT_CHUNK_TARGET) {
                if (cur.size() >= TXT_CHUNK_HARD_CAP)
                    cut = aligned_force_cut(cur, TXT_CHUNK_TARGET, impl->enc);
                else
                    break;
            }
            if (cut == 0 || cut > cur.size()) break;
            emit_chunk(cur_start, cut, cur.data());
            cur.erase(cur.begin(), cur.begin() + static_cast<std::ptrdiff_t>(cut));
            cur_start += cut;
        }
    }
    if (!cur.empty()) emit_chunk(cur_start, cur.size(), cur.data());

    if (impl->chunks.empty()) {
        // 全空文件：保留一个空块，get_string 渲染 <p></p>
        impl->chunks.push_back({0, 0, "第 1 部分"});
    }

    // OCF/spine/toc（目录与块一一对应，扁平层级）
    impl->package.rootfile = path8;
    impl->package.opf_dir = impl->current_dir;
    impl->package.version = "TXT";
    impl->package.meta["dc:title"] = impl->title;

    OCFItem main_item;
    main_item.id = "txt_main";
    main_item.href = name + ".txt";
    main_item.media_type = "text/plain";
    impl->package.manifest.push_back(main_item);

    for (size_t i = 0; i < impl->chunks.size(); ++i) {
        const std::string id = "c" + std::to_string(i + 1);

        OCFItem it;
        it.id = id;
        it.href = "#" + id;
        it.media_type = "text/html";
        impl->package.manifest.push_back(it);

        OCFRef ref;
        ref.idref = id;
        ref.href = "#" + id;
        ref.linear = "yes";
        impl->spine.push_back(ref);
        impl->package.spine.push_back(ref);

        OCFNavPoint nav;
        nav.label = impl->chunks[i].label;
        nav.href = "#" + id;
        nav.order = 0;
        impl->package.toc.push_back(nav);
    }
    impl->package.toc_path = "#toc";
    booktoc::resolve_targets(impl->package.toc, impl->package.spine);
    impl->loaded = true;
    return true;
}

std::string TextBook::get_error() {
    std::lock_guard<std::mutex> lk(impl->mtx);
    return impl->error;
}

LoadErrorKind TextBook::load_error_kind() const {
    std::lock_guard<std::mutex> lk(impl->mtx);
    return impl->error_kind;
}

// ==================== Book 接口 ====================

std::vector<uint8_t> TextBook::get_binary(std::string base_url, std::string url) {
    (void)base_url; (void)url;
    return {};   // 纯文本无外部资源
}

std::string TextBook::get_string(const std::string& path) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    // "#cN" → 第 N 块（完整 HTML 文档，与 DjVu 分页模式一致）
    if (path.compare(0, 2, "#c") == 0) {
        const std::string num = path.substr(2);
        if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos) {
            const unsigned idx = static_cast<unsigned>(std::atoi(num.c_str()));
            if (idx >= 1 && idx <= impl->chunks.size()) {
                const std::string cache_key = std::to_string(idx);
                std::string cached;
                if (impl->html_cache.get(cache_key, cached)) return cached;

                const Impl::ChunkIndex& ci = impl->chunks[idx - 1];
                std::string body;
                if (ci.length > 0) {
                    std::ifstream cf(bookutil::os_path(impl->book_path),
                                     std::ios::binary);
                    if (cf) {
                        cf.seekg(static_cast<std::streamoff>(ci.offset), std::ios::beg);
                        std::vector<uint8_t> raw(static_cast<size_t>(ci.length));
                        cf.read(reinterpret_cast<char*>(raw.data()),
                                static_cast<std::streamsize>(ci.length));
                        if (static_cast<uint64_t>(cf.gcount()) == ci.length) {
                            const std::string utf8 = decode_range(raw, impl->enc);
                            body.reserve(utf8.size() + 32);
                            size_t start = 0;
                            while (start < utf8.size()) {
                                size_t e = utf8.find('\n', start);
                                if (e == std::string::npos) e = utf8.size();
                                size_t e2 = e;
                                if (e2 > start && utf8[e2 - 1] == '\r') --e2;
                                if (e2 > start) {
                                    body += "<p>";
                                    bookutil::append_escaped_html(
                                        body, utf8.substr(start, e2 - start));
                                    body += "</p>\n";
                                }
                                start = e + 1;
                            }
                        }
                    }
                }
                if (body.empty()) body = "<p></p>";

                std::string html =
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
                    "body{margin:1em auto;max-width:48em;}"
                    "p{margin:0.35em 0;}</style></head><body>";
                html += body;
                html += "</body></html>";
                impl->html_cache.put(cache_key, html, html.size());
                return html;
            }
        }
    }
    return "";
}

std::string TextBook::get_book_path() { std::lock_guard<std::mutex> lk(impl->mtx); return impl->book_path; }
std::string TextBook::get_current_dir() { std::lock_guard<std::mutex> lk(impl->mtx); return impl->current_dir; }
std::string TextBook::get_title() { std::lock_guard<std::mutex> lk(impl->mtx); return impl->title; }
std::string TextBook::get_author() { return {}; }
std::string TextBook::get_version() { return "TXT"; }

size_t TextBook::get_total_words() {
    // 锁内只取快照（块区间/编码/路径），读取与计数在锁外进行，
    // 避免字数统计长时间占锁拖慢 UI 的 get_string。
    std::vector<Impl::ChunkIndex> chunks;
    TxtEnc enc = TxtEnc::Utf8;
    std::string path;
    {
        std::lock_guard<std::mutex> lk(impl->mtx);
        if (impl->words_computed) return impl->total_words;
        chunks = impl->chunks;
        enc = impl->enc;
        path = impl->book_path;
    }
    if (path.empty() || chunks.empty()) {
        std::lock_guard<std::mutex> lk(impl->mtx);
        impl->words_computed = true;
        return 0;
    }
    // 按块区间重开文件读取并计数：不驻留正文，单块 ≤512KB，内存有界。
    std::ifstream f(bookutil::os_path(path), std::ios::binary);
    if (!f) return 0;   // 文件已不可读：不缓存 0，下次再试
    size_t total = 0;
    std::vector<uint8_t> buf;
    for (const auto& c : chunks) {
        if (c.length == 0) continue;
        buf.resize(static_cast<size_t>(c.length));
        f.clear();
        f.seekg(static_cast<std::streamoff>(c.offset), std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(buf.data()),
                    static_cast<std::streamsize>(buf.size())))
            continue;
        total += bookword::count_text(decode_range(buf, enc));
    }
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (!impl->words_computed) {
        impl->total_words = total;
        impl->words_computed = true;
    }
    return impl->total_words;
}

std::vector<uint32_t> TextBook::get_chapter_text_sizes() {
    std::lock_guard<std::mutex> lk(impl->mtx);
    std::vector<uint32_t> out;
    out.reserve(impl->chunks.size());
    for (const auto& c : impl->chunks)
        out.push_back(static_cast<uint32_t>(std::min<uint64_t>(c.length, 0xFFFFFFFFu)));
    return out;
}

BookFormatInfo TextBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "TXT";
    info.features.push_back(bookfmt::kTextLayer);
    info.features.push_back(bookfmt::kReflow);
    info.features.push_back(bookfmt::kEncodingDetect);
    if (!impl->package.toc.empty()) {
        info.features.push_back(bookfmt::kOutline);
        bool deep = false;
        for (const auto& n : impl->package.toc) if (n.order > 0) { deep = true; break; }
        if (deep) info.features.push_back(bookfmt::kTocHierarchy);
    }
    if (!impl->title.empty()) info.features.push_back(bookfmt::kMetadata);
    const char* enc = "UTF-8";
    switch (impl->enc) {
        case TxtEnc::Utf8:    enc = "UTF-8";   break;
        case TxtEnc::Utf16Le: enc = "UTF-16LE"; break;
        case TxtEnc::Utf16Be: enc = "UTF-16BE"; break;
        case TxtEnc::Acp:     enc = "ACP";     break;
    }
    info.raw_info["encoding"] = enc;
    info.raw_info["chunk_count"] = std::to_string(impl->chunks.size());
    info.raw_info["toc_count"] = std::to_string(impl->package.toc.size());
    if (!impl->title.empty()) info.raw_info["title"] = impl->title;
    return info;
}

std::string TextBook::get_chapter_name_by_id(int spine_id) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (spine_id >= 0 && spine_id < static_cast<int>(impl->package.toc.size()))
        return impl->package.toc[spine_id].label;
    return "";
}

std::vector<OCFRef>& TextBook::get_spine() { return impl->spine; }
OCFPackage& TextBook::get_ocf_package() { return impl->package; }

void TextBook::clear() { std::lock_guard<std::mutex> lk(impl->mtx); impl->clear(); }

std::string TextBook::resolve_path(std::string base_url, std::string href) {
    (void)href;
    return base_url;   // 纯文本无外部引用
}
