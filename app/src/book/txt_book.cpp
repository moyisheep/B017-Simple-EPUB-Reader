#include "txt_book.h"
#include "text_util.h"
#include <fstream>
#include <algorithm>
#include <cstring>

// ==================== 内部实现 ====================

namespace {

    constexpr size_t TXT_MAX_FILE = 64ull * 1024 * 1024;   // 文件上限 64MB
    constexpr size_t TXT_CHUNK_TARGET = 128 * 1024;        // 每块目标大小（UTF-8 字节）
    constexpr size_t TXT_MAX_CHUNKS = 4096;
    constexpr size_t TXT_MAX_LINE = 1ull << 20;           // 单行上限 1MB：无换行极端行不得撑爆单段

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

    void build_chunks(const std::string& utf8,
                      std::vector<std::string>& chunks,
                      std::vector<std::string>& labels) {
        // 按行切（\n 与孤立 \r）
        std::vector<std::string> lines;
        lines.reserve(utf8.size() / 32 + 16);
        size_t start = 0;
        const size_t n = utf8.size();
        while (start < n) {
            size_t e = utf8.find('\n', start);
            if (e == std::string::npos) e = n;
            size_t e2 = e;
            if (e2 > start && utf8[e2 - 1] == '\r') --e2;
            lines.emplace_back(utf8.substr(start, e2 - start));
            start = e + 1;
        }

        std::string cur;
        std::string label;
        auto flush = [&]() {
            if (cur.empty()) return;
            chunks.push_back(std::move(cur));
            cur.clear();
            labels.push_back(label.empty()
                ? ("第 " + std::to_string(chunks.size()) + " 部分")
                : label);
            label.clear();
        };

        for (const auto& line : lines) {
            if (line.empty()) continue;                    // 空行 = 段落分隔
            if (chunks.size() + 1 >= TXT_MAX_CHUNKS && !cur.empty()) break; // 保护
            const bool chapter = is_chapter_line(line);
            // 超长行按 TXT_MAX_LINE 切分；回退到 UTF-8 边界，避免在续段开头留下半字
            bool head = true;
            for (size_t ls = 0; ls < line.size();) {
                size_t le = std::min(line.size(), ls + TXT_MAX_LINE);
                while (le > ls && le < line.size() && (line[le] & 0xC0) == 0x80) --le;
                std::string seg(line, ls, le - ls);
                ls = le;
                const std::string esc = bookutil::escape_html_txt(seg);
                if ((head && chapter) ||
                    (!cur.empty() && cur.size() + esc.size() > TXT_CHUNK_TARGET)) {
                    flush();
                    if (chapter) label = line.substr(0, 48);            // 目录标签
                }
                cur += "<p>" + esc + "</p>\n";
                if (cur.size() >= TXT_CHUNK_TARGET) flush();
                head = false;
            }
        }
        flush();

        if (chunks.empty()) {                              // 全空文件
            chunks.push_back("<p></p>");
            labels.push_back("第 1 部分");
        }
    }

} // anonymous namespace

// ==================== Impl ====================

struct TextBook::Impl {
    std::string book_path;
    std::string current_dir;
    std::string title;
    std::vector<std::string> chunks;        // HTML 片段（每段一个 spine 项）
    std::vector<std::string> chunk_labels;  // 目录标签（与 chunks 对齐）
    OCFPackage package;
    std::vector<OCFRef> spine;

    void clear() {
        book_path.clear();
        current_dir.clear();
        title.clear();
        chunks.clear();
        chunk_labels.clear();
        package = OCFPackage();
        spine.clear();
    }
};

TextBook::TextBook() : impl(std::make_unique<Impl>()) {}
TextBook::~TextBook() = default;

// ==================== 加载 ====================

bool TextBook::load(const std::string& path) {
    clear();
    if (path.empty()) return false;
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存
    impl->book_path = path8;
    const size_t slash = path8.find_last_of("/\\");
    impl->current_dir = (slash != std::string::npos)
        ? path8.substr(0, slash + 1) : "./";

    std::ifstream f(bookutil::os_path(path8), std::ios::binary | std::ios::ate);   // Win=宽路径 / POSIX=UTF-8 字节透传
    if (!f) return false;
    const std::streamsize sz = f.tellg();
    if (sz < 0 || static_cast<uint64_t>(sz) > TXT_MAX_FILE) return false;
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (sz > 0 && !f.read(reinterpret_cast<char*>(raw.data()), sz)) return false;

    std::string utf8;
    if (!bookutil::detect_and_convert(raw, utf8)) return false;
    raw.clear();
    raw.shrink_to_fit();

    // 标题 = 文件名（去扩展名）
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    impl->title = name;

    build_chunks(utf8, impl->chunks, impl->chunk_labels);
    utf8.clear();
    utf8.shrink_to_fit();
    if (impl->chunks.empty()) return false;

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
        nav.label = impl->chunk_labels[i];
        nav.href = "#" + id;
        nav.order = 0;
        impl->package.toc.push_back(nav);
    }
    impl->package.toc_path = "#toc";
    return true;
}

// ==================== Book 接口 ====================

std::vector<uint8_t> TextBook::get_binary(std::string base_url, std::string url) {
    (void)base_url; (void)url;
    return {};   // 纯文本无外部资源
}

std::string TextBook::get_string(const std::string& path) {
    // "#cN" → 第 N 块（完整 HTML 文档，与 DjVu 分页模式一致）
    if (path.compare(0, 2, "#c") == 0) {
        const std::string num = path.substr(2);
        if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos) {
            const unsigned idx = static_cast<unsigned>(std::atoi(num.c_str()));
            if (idx >= 1 && idx <= impl->chunks.size()) {
                std::string html =
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
                    "body{margin:1em auto;max-width:48em;}"
                    "p{margin:0.35em 0;}</style></head><body>";
                html += impl->chunks[idx - 1];
                html += "</body></html>";
                return html;
            }
        }
    }
    return "";
}

std::string TextBook::get_book_path() { return impl->book_path; }
std::string TextBook::get_current_dir() { return impl->current_dir; }
std::string TextBook::get_title() { return impl->title; }
std::string TextBook::get_author() { return {}; }
std::string TextBook::get_version() { return "TXT"; }

std::string TextBook::get_chapter_name_by_id(int spine_id) {
    if (spine_id >= 0 && spine_id < static_cast<int>(impl->package.toc.size()))
        return impl->package.toc[spine_id].label;
    return "";
}

std::vector<OCFRef>& TextBook::get_spine() { return impl->spine; }
OCFPackage& TextBook::get_ocf_package() { return impl->package; }

void TextBook::clear() { impl->clear(); }

std::string TextBook::resolve_path(std::string base_url, std::string href) {
    (void)href;
    return base_url;   // 纯文本无外部引用
}
