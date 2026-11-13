#include "DJVUBook.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <algorithm>
#include <cstring>
#include <cctype>
#include <miniz/miniz.h>

// ==================== 内部数据结构 ====================

namespace {

    constexpr size_t DJVU_MAX_FILE_SIZE = 256ull * 1024 * 1024;  // 文件上限 256MB
    constexpr size_t DJVU_MAX_INFLATE = 16ull * 1024 * 1024;     // 解压上限 16MB
    constexpr int DJVU_MAX_DEPTH = 8;                            // IFF 嵌套深度上限
    constexpr size_t DJVU_MAX_PAGES = 20000;                     // 页数上限

    struct DjVuPage {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t dpi = 300;
        std::string text;             // 提取出的 UTF-8 文本
        bool has_image = false;       // 是否含图像层（BG44/FG44/Sjbz 等）
        bool has_text_layer = false;
    };

    // 5x7 点阵数字（用于占位图页码）
    const uint8_t kDigitFont[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, // 0
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, // 1
        {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, // 2
        {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, // 3
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, // 4
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, // 5
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, // 6
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, // 7
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, // 8
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}  // 9
    };

    // 从 (metadata ...) S 表达式中提取键值
    void sexpr_collect(const std::string& s, std::map<std::string, std::string>& kv) {
        size_t i = 0, n = s.size();
        while (i < n) {
            if (s[i] != '(') { ++i; continue; }
            ++i;
            // 键名（允许字母数字与 - _ :）
            size_t ks = i;
            while (i < n && (std::isalnum(static_cast<unsigned char>(s[i])) ||
                s[i] == '-' || s[i] == '_' || s[i] == ':')) ++i;
            if (i == ks) continue;
            std::string key = s.substr(ks, i - ks);
            // 跳过空白
            while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            if (i >= n) break;
            std::string value;
            if (s[i] == '"') {
                ++i;
                while (i < n && s[i] != '"') {
                    if (s[i] == '\\' && i + 1 < n) {
                        ++i;
                        switch (s[i]) {
                        case 'n': value += '\n'; break;
                        case 't': value += '\t'; break;
                        default: value += s[i];
                        }
                    }
                    else {
                        value += s[i];
                    }
                    ++i;
                }
                if (i < n) ++i;
            }
            else if (s[i] == '(') {
                continue;   // 嵌套结构，跳过
            }
            else {
                size_t vs = i;
                while (i < n && !std::isspace(static_cast<unsigned char>(s[i])) &&
                    s[i] != ')' && s[i] != '(') ++i;
                value = s.substr(vs, i - vs);
            }
            if (!key.empty() && !value.empty() && kv.find(key) == kv.end()) {
                kv[key] = value;
            }
        }
    }

} // anonymous namespace

struct DjVuBook::Internal {
    std::string book_path;
    std::string current_dir;
    OCFPackage package;
    std::vector<OCFRef> spine;
    std::string title;
    std::string author;
    std::string publisher;
    std::string date;
    std::string language;
    std::string version = "DJVU/1.0";

    std::vector<uint8_t> file_data;
    std::vector<DjVuPage> pages;
    size_t shared_dicts = 0;
    std::map<int, std::vector<uint8_t>> placeholder_cache;

    void clear() {
        book_path.clear();
        current_dir.clear();
        package = OCFPackage();
        spine.clear();
        title.clear();
        author.clear();
        publisher.clear();
        date.clear();
        language.clear();
        version = "DJVU/1.0";
        file_data.clear();
        pages.clear();
        shared_dicts = 0;
        placeholder_cache.clear();
    }
};

DjVuBook::DjVuBook() : impl(std::make_unique<Internal>()) {}

DjVuBook::~DjVuBook() = default;

// ==================== 安全读取工具 ====================

bool DjVuBook::in_bounds(uint64_t off, uint64_t len) const {
    return off <= impl->file_data.size() && len <= impl->file_data.size() - off;
}

uint16_t DjVuBook::read_be16(uint64_t off) const {
    if (!in_bounds(off, 2)) return 0;
    const uint8_t* p = impl->file_data.data() + off;
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t DjVuBook::read_be32(uint64_t off) const {
    if (!in_bounds(off, 4)) return 0;
    const uint8_t* p = impl->file_data.data() + off;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
        (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

std::string DjVuBook::read_str(uint64_t off, uint32_t len) const {
    if (len == 0 || !in_bounds(off, len)) return "";
    return std::string(reinterpret_cast<const char*>(impl->file_data.data() + off), len);
}

// zlib 解压（TXTz/ANTz/METz），使用 tinfl 流式接口（跨 miniz 版本稳定），自动扩容并带上限保护
bool DjVuBook::inflate_data(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out) const {
    if (src == nullptr || src_len == 0) return false;

    tinfl_decompressor inflator;
    tinfl_init(&inflator);

    out.resize(64 * 1024);
    size_t in_pos = 0, out_pos = 0;

    while (true) {
        size_t in_avail = src_len - in_pos;
        size_t out_avail = out.size() - out_pos;
        const mz_uint8* in_next = src + in_pos;
        mz_uint8* out_next = out.data() + out_pos;

        tinfl_status st = tinfl_decompress(&inflator, in_next, &in_avail,
            out.data(), out_next, &out_avail, TINFL_FLAG_PARSE_ZLIB_HEADER);
        in_pos += in_avail;
        out_pos += out_avail;

        if (st == TINFL_STATUS_DONE) {
            out.resize(out_pos);
            return true;
        }
        if (st == TINFL_STATUS_HAS_MORE_OUTPUT) {
            if (out.size() >= DJVU_MAX_INFLATE) {
                out.clear();
                return false;
            }
            out.resize(out.size() * 2);
            continue;
        }
        if (st == TINFL_STATUS_NEEDS_MORE_INPUT) {
            if (in_pos >= src_len) {   // 输入耗尽仍未完成：数据截断
                out.clear();
                return false;
            }
            continue;
        }
        // FAILED / BAD_PARAM / ADLER32_MISMATCH 等
        out.clear();
        return false;
    }
}

// ==================== 加载 ====================

bool DjVuBook::load(const std::string& book_path) {
    clear();
    if (book_path.empty()) return false;

    impl->book_path = book_path;
    size_t last_slash = book_path.find_last_of("/\\");
    impl->current_dir = (last_slash != std::string::npos)
        ? book_path.substr(0, last_slash + 1) : "./";

    // 一次性读入文件（带上限）
    std::ifstream file(book_path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    std::streamsize fsize = file.tellg();
    if (fsize < 16 || static_cast<uint64_t>(fsize) > DJVU_MAX_FILE_SIZE) return false;
    file.seekg(0, std::ios::beg);
    impl->file_data.resize(static_cast<size_t>(fsize));
    if (!file.read(reinterpret_cast<char*>(impl->file_data.data()), fsize)) {
        impl->file_data.clear();
        return false;
    }

    if (!parse_buffer()) return false;
    if (impl->pages.empty()) return false;

    build_package();
    return true;
}

bool DjVuBook::parse_buffer() {
    uint64_t off = 0;
    // 可选的 AT&T 前缀
    if (read_str(0, 4) == "AT&T") {
        off = 4;
    }
    if (read_str(off, 4) != "FORM") return false;
    uint32_t form_size = read_be32(off + 4);
    std::string form_type = read_str(off + 8, 4);
    if (form_type != "DJVM" && form_type != "DJVU") return false;

    // FORM 声明大小覆盖的数据区（不含 form_type 自身 4 字节）
    uint64_t data_off = off + 12;
    uint64_t data_size = (form_size >= 4) ? form_size - 4 : 0;
    if (!in_bounds(data_off, data_size)) {
        // 声明大小超出文件：按实际可用范围解析（容错）
        if (data_off > impl->file_data.size()) return false;
        data_size = impl->file_data.size() - data_off;
    }

    impl->version = (form_type == "DJVM") ? "DJVM/1.0" : "DJVU/1.0";

    if (form_type == "DJVU") {
        return parse_page_form(data_off, data_size, 0);
    }
    return walk_form(data_off, data_size, form_type, 0);
}

// 遍历 DJVM 顶层：FORM:DJVU → 页面；FORM:DJVI → 共享组件；METa/METz → 元数据
bool DjVuBook::walk_form(uint64_t off, uint64_t size, const std::string& form_type, int depth) {
    if (depth > DJVU_MAX_DEPTH) return false;
    uint64_t end = off + size;
    uint64_t pos = off;

    while (pos + 8 <= end) {
        std::string id = read_str(pos, 4);
        uint32_t chunk_size = read_be32(pos + 4);
        uint64_t data_off = pos + 8;
        if (data_off + chunk_size > end) break;   // 截断块，停止

        if (id == "FORM") {
            if (chunk_size >= 4) {
                std::string sub_type = read_str(data_off, 4);
                uint64_t sub_off = data_off + 4;
                uint64_t sub_size = chunk_size - 4;
                if (sub_type == "DJVU") {
                    if (impl->pages.size() >= DJVU_MAX_PAGES) return false;
                    parse_page_form(sub_off, sub_size, depth + 1);
                }
                else if (sub_type == "DJVI") {
                    // 共享组件：统计 Djbz 字典
                    walk_form(sub_off, sub_size, sub_type, depth + 1);
                }
                // 其他 FORM（如 THUM 缩略图）忽略
            }
        }
        else if (id == "METa") {
            parse_metadata_chunk(data_off, chunk_size, false);
        }
        else if (id == "METz") {
            parse_metadata_chunk(data_off, chunk_size, true);
        }
        else if (id == "Djbz") {
            ++impl->shared_dicts;
        }
        // INFO/NAVM 等顶层块忽略

        pos = data_off + chunk_size;
        if (chunk_size & 1) ++pos;   // IFF 偶数对齐
    }
    return true;
}

// 解析单页 FORM:DJVU
bool DjVuBook::parse_page_form(uint64_t off, uint64_t size, int depth) {
    if (depth > DJVU_MAX_DEPTH) return false;
    impl->pages.emplace_back();
    DjVuPage& page = impl->pages.back();

    uint64_t end = off + size;
    uint64_t pos = off;
    while (pos + 8 <= end) {
        std::string id = read_str(pos, 4);
        uint32_t chunk_size = read_be32(pos + 4);
        uint64_t data_off = pos + 8;
        if (data_off + chunk_size > end) break;

        if (id == "INFO") {
            parse_info_chunk(data_off, chunk_size);
        }
        else if (id == "TXTa") {
            parse_text_chunk(data_off, chunk_size, false);
        }
        else if (id == "TXTz") {
            parse_text_chunk(data_off, chunk_size, true);
        }
        else if (id == "ANTa") {
            parse_annotation_chunk(data_off, chunk_size, false);
        }
        else if (id == "ANTz") {
            parse_annotation_chunk(data_off, chunk_size, true);
        }
        else if (id == "BG44" || id == "BG2K" || id == "BGjp" ||
                 id == "FG44" || id == "FG2K" || id == "FGjp" ||
                 id == "Sjbz" || id == "TH44") {
            page.has_image = true;
        }
        else if (id == "Djbz") {
            ++impl->shared_dicts;
            page.has_image = true;
        }
        else if (id == "INCL") {
            // 共享组件引用：图像解码不在范围内，安全跳过
            page.has_image = true;
        }
        else if (id == "FORM") {
            // 页内嵌套 FORM（少见），忽略内容
        }

        pos = data_off + chunk_size;
        if (chunk_size & 1) ++pos;
    }

    // 无尺寸信息时给默认值，避免渲染除零
    if (page.width == 0) page.width = 850;
    if (page.height == 0) page.height = 1100;
    if (page.dpi == 0) page.dpi = 300;
    return true;
}

void DjVuBook::parse_info_chunk(uint64_t off, uint32_t size) {
    if (size < 8 || impl->pages.empty()) return;
    DjVuPage& page = impl->pages.back();
    page.width = read_be16(off);
    page.height = read_be16(off + 2);
    page.dpi = read_be16(off + 4);
    // off+6: version, off+7: flags
}

// TXTa/TXTz：uint32 文本长度 + UTF-8 文本 + 二进制结构（忽略结构部分）
void DjVuBook::parse_text_chunk(uint64_t off, uint32_t size, bool compressed) {
    if (impl->pages.empty()) return;

    std::vector<uint8_t> buf;
    const uint8_t* data = nullptr;
    size_t data_len = 0;

    if (compressed) {
        if (!inflate_data(impl->file_data.data() + off, size, buf)) return;
        data = buf.data();
        data_len = buf.size();
    }
    else {
        if (!in_bounds(off, size)) return;
        data = impl->file_data.data() + off;
        data_len = size;
    }

    if (data_len < 4) return;
    uint32_t text_len = (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) |
        (uint32_t(data[2]) << 8) | uint32_t(data[3]);
    if (text_len == 0 || uint64_t(4) + text_len > data_len) return;

    std::string text(reinterpret_cast<const char*>(data + 4), text_len);
    // 文本层以 \n 分隔行、\t 分隔词；规范化为可读文本
    std::string cleaned;
    cleaned.reserve(text.size());
    for (char c : text) {
        if (c == '\t') cleaned += ' ';
        else if (c == '\r') continue;
        else cleaned += c;
    }
    DjVuPage& page = impl->pages.back();
    if (!page.text.empty()) page.text += "\n";
    page.text += cleaned;
    page.has_text_layer = true;
}

void DjVuBook::parse_annotation_chunk(uint64_t off, uint32_t size, bool compressed) {
    std::vector<uint8_t> buf;
    const uint8_t* data = nullptr;
    size_t data_len = 0;
    if (compressed) {
        if (!inflate_data(impl->file_data.data() + off, size, buf)) return;
        data = buf.data();
        data_len = buf.size();
    }
    else {
        if (!in_bounds(off, size)) return;
        data = impl->file_data.data() + off;
        data_len = size;
    }
    std::string ant(reinterpret_cast<const char*>(data), data_len);
    // 注释中可能内嵌 (metadata ...)
    extract_metadata(ant);
}

void DjVuBook::parse_metadata_chunk(uint64_t off, uint32_t size, bool compressed) {
    std::vector<uint8_t> buf;
    const uint8_t* data = nullptr;
    size_t data_len = 0;
    if (compressed) {
        if (!inflate_data(impl->file_data.data() + off, size, buf)) return;
        data = buf.data();
        data_len = buf.size();
    }
    else {
        if (!in_bounds(off, size)) return;
        data = impl->file_data.data() + off;
        data_len = size;
    }
    std::string meta(reinterpret_cast<const char*>(data), data_len);
    extract_metadata(meta);
}

void DjVuBook::extract_metadata(const std::string& sexpr) {
    std::map<std::string, std::string> kv;
    sexpr_collect(sexpr, kv);
    auto pick = [&](const char* key, std::string& dst) {
        auto it = kv.find(key);
        if (it != kv.end() && dst.empty()) dst = it->second;
    };
    pick("title", impl->title);
    pick("author", impl->author);
    pick("publisher", impl->publisher);
    pick("date", impl->date);
    pick("language", impl->language);
    // 部分文件使用 dublin core 风格键名
    pick("dc:title", impl->title);
    pick("dc:creator", impl->author);
}

// ==================== OCF 包构建 ====================

std::string DjVuBook::utf8_preview(const std::string& text, size_t max_chars) {
    // 按 UTF-8 字符边界截取，避免截断多字节字符
    size_t chars = 0, bytes = 0;
    while (bytes < text.size() && chars < max_chars) {
        unsigned char c = static_cast<unsigned char>(text[bytes]);
        size_t len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (bytes + len > text.size()) break;
        bytes += len;
        ++chars;
    }
    std::string out = text.substr(0, bytes);
    // 压缩空白
    std::string compact;
    bool sp = false;
    for (char c : out) {
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!sp && !compact.empty()) { compact += ' '; sp = true; }
        }
        else { compact += c; sp = false; }
    }
    if (!compact.empty() && compact.back() == ' ') compact.pop_back();
    if (chars >= max_chars) compact += "...";
    return compact;
}

void DjVuBook::build_package() {
    impl->package = OCFPackage();
    impl->spine.clear();

    // 标题回退：文件名
    if (impl->title.empty()) {
        std::string name = impl->book_path;
        size_t slash = name.find_last_of("/\\");
        if (slash != std::string::npos) name = name.substr(slash + 1);
        size_t dot = name.find_last_of('.');
        if (dot != std::string::npos) name = name.substr(0, dot);
        impl->title = name;
    }

    impl->package.version = impl->version;
    impl->package.rootfile = impl->book_path;
    impl->package.opf_dir = impl->current_dir;

    OCFItem main_item;
    main_item.id = "djvu_main";
    size_t slash = impl->book_path.find_last_of("/\\");
    main_item.href = (slash != std::string::npos)
        ? impl->book_path.substr(slash + 1) : impl->book_path;
    main_item.media_type = "image/vnd.djvu";
    impl->package.manifest.push_back(main_item);

    impl->package.meta["dc:title"] = impl->title;
    impl->package.meta["dc:creator"] = impl->author;
    impl->package.meta["dc:publisher"] = impl->publisher;
    impl->package.meta["dc:date"] = impl->date;
    impl->package.meta["dc:language"] = impl->language;

    for (size_t i = 0; i < impl->pages.size(); ++i) {
        std::string id = "page_" + std::to_string(i + 1);
        std::string href = "#page=" + std::to_string(i + 1);

        OCFItem page_item;
        page_item.id = id;
        page_item.href = href;
        page_item.media_type = "image/vnd.djvu";
        impl->package.manifest.push_back(page_item);

        OCFRef ref;
        ref.idref = id;
        ref.href = href;
        ref.linear = "yes";
        impl->spine.push_back(ref);
        impl->package.spine.push_back(ref);

        OCFNavPoint nav;
        nav.label = "Page " + std::to_string(i + 1);
        if (!impl->pages[i].text.empty()) {
            std::string preview = utf8_preview(impl->pages[i].text, 50);
            if (!preview.empty()) nav.label = preview;
        }
        nav.href = href;
        nav.order = static_cast<int>(i + 1);
        impl->package.toc.push_back(nav);
    }
    impl->package.toc_path = "#toc";
}

// ==================== 页面渲染 ====================

std::string DjVuBook::escape_html(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

std::string DjVuBook::render_page_html(size_t page_index) const {
    const DjVuPage& page = impl->pages[page_index];
    std::ostringstream html;
    html << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
         << "<style>body{margin:1.5em auto;max-width:46em;line-height:1.7;}"
         << ".djvu-pageinfo{color:#888;font-size:0.85em;margin-bottom:1em;}"
         << ".djvu-note{color:#999;font-size:0.9em;margin-top:1em;}"
         << "img.djvu-placeholder{max-width:100%;height:auto;border:1px solid #ddd;}"
         << "</style></head><body>";
    html << "<div class=\"djvu-pageinfo\">DjVu · Page " << (page_index + 1)
         << " · " << page.width << "×" << page.height
         << " · " << page.dpi << " dpi</div>";

    if (!page.text.empty()) {
        // 文本层优先：按空行分段，行内换行保留
        std::istringstream ss(page.text);
        std::string line, para;
        auto flush_para = [&]() {
            if (!para.empty()) {
                html << "<p>" << escape_html(para) << "</p>";
                para.clear();
            }
        };
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            // 去掉行首尾空白
            size_t b = line.find_first_not_of(" \t");
            size_t e = line.find_last_not_of(" \t");
            if (b == std::string::npos) {
                flush_para();
            }
            else {
                if (!para.empty()) para += "\n";
                para += line.substr(b, e - b + 1);
            }
        }
        flush_para();
        if (page.has_image) {
            html << "<div class=\"djvu-note\">（此页含扫描图像，当前显示其文本层）</div>";
        }
    }
    else {
        html << "<img class=\"djvu-placeholder\" src=\"#page=" << (page_index + 1)
             << "\" alt=\"DjVu page " << (page_index + 1) << "\">";
        html << "<div class=\"djvu-note\">此页为扫描图像，暂无文本层。"
                "DjVu 图像解码（JB2/IW44）尚未支持。</div>";
    }
    html << "</body></html>";
    return html.str();
}

// 生成占位 BMP（24 位，含页码点阵），尺寸按页面比例缩放
std::vector<uint8_t> DjVuBook::render_placeholder_bmp(size_t page_index) const {
    const DjVuPage& page = impl->pages[page_index];
    uint32_t w = page.width, h = page.height;
    if (w == 0 || h == 0) { w = 850; h = 1100; }
    // 限制占位图尺寸
    const uint32_t MAX_DIM = 1200;
    if (w > MAX_DIM || h > MAX_DIM) {
        double scale = std::min(double(MAX_DIM) / w, double(MAX_DIM) / h);
        w = std::max(1u, uint32_t(w * scale));
        h = std::max(1u, uint32_t(h * scale));
    }
    w = std::max(w, 64u);
    h = std::max(h, 64u);

    const uint32_t row_bytes = (w * 3 + 3) & ~3u;
    const uint32_t pixel_size = row_bytes * h;
    const uint32_t file_size = 14 + 40 + pixel_size;

    std::vector<uint8_t> bmp(file_size, 0);
    // BITMAPFILEHEADER
    bmp[0] = 'B'; bmp[1] = 'M';
    auto put32 = [&](size_t off, uint32_t v) {
        bmp[off] = uint8_t(v); bmp[off + 1] = uint8_t(v >> 8);
        bmp[off + 2] = uint8_t(v >> 16); bmp[off + 3] = uint8_t(v >> 24);
    };
    put32(2, file_size);
    put32(10, 14 + 40);
    // BITMAPINFOHEADER
    put32(14, 40);
    put32(18, w);
    put32(22, h);
    bmp[26] = 1;              // planes
    bmp[28] = 24;             // bpp
    put32(34, pixel_size);

    uint8_t* pixels = bmp.data() + 14 + 40;
    // 浅色背景 + 边框
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* row = pixels + size_t(y) * row_bytes;
        for (uint32_t x = 0; x < w; ++x) {
            bool border = (x < 2 || y < 2 || x + 2 >= w || y + 2 >= h);
            uint8_t v = border ? 0xCC : 0xF5;
            row[x * 3] = v; row[x * 3 + 1] = v; row[x * 3 + 2] = v;
        }
    }

    // 页码点阵（放大绘制，居中）
    std::string num = std::to_string(page_index + 1);
    uint32_t scale = std::max(2u, std::min(w, h) / 40);
    uint32_t glyph_w = 5 * scale, glyph_h = 7 * scale, gap = scale;
    uint32_t total_w = uint32_t(num.size()) * glyph_w + uint32_t(num.size() - 1) * gap;
    if (total_w < w - 8 && glyph_h < h - 8) {
        uint32_t x0 = (w - total_w) / 2;
        uint32_t y0 = (h - glyph_h) / 2;
        for (size_t d = 0; d < num.size(); ++d) {
            int digit = num[d] - '0';
            if (digit < 0 || digit > 9) continue;
            for (uint32_t gy = 0; gy < 7; ++gy) {
                for (uint32_t gx = 0; gx < 5; ++gx) {
                    if (kDigitFont[digit][gy] & (1 << (4 - gx))) {
                        for (uint32_t sy = 0; sy < scale; ++sy) {
                            for (uint32_t sx = 0; sx < scale; ++sx) {
                                uint32_t px = x0 + uint32_t(d) * (glyph_w + gap) + gx * scale + sx;
                                uint32_t py = y0 + gy * scale + sy;
                                // BMP 自底向上
                                uint8_t* row = pixels + size_t(h - 1 - py) * row_bytes;
                                row[px * 3] = 0x66; row[px * 3 + 1] = 0x66; row[px * 3 + 2] = 0x66;
                            }
                        }
                    }
                }
            }
        }
    }
    return bmp;
}

// ==================== Book 接口 ====================

std::vector<uint8_t> DjVuBook::get_binary(std::string base_url, std::string url) {
    (void)base_url;
    // 去除查询参数
    size_t q = url.find('?');
    if (q != std::string::npos) url = url.substr(0, q);

    if (url.compare(0, 6, "#page=") == 0) {
        std::string num = url.substr(6);
        if (num.empty() || num.size() > 9) return {};
        long long page_num = 0;
        for (char c : num) {
            if (c < '0' || c > '9') return {};
            page_num = page_num * 10 + (c - '0');
        }
        page_num -= 1;
        if (page_num < 0 || page_num >= static_cast<long long>(impl->pages.size())) {
            return {};
        }
        int idx = static_cast<int>(page_num);
        auto it = impl->placeholder_cache.find(idx);
        if (it != impl->placeholder_cache.end()) return it->second;
        auto bmp = render_placeholder_bmp(static_cast<size_t>(idx));
        impl->placeholder_cache[idx] = bmp;
        return bmp;
    }
    // DjVu 为自包含格式，不读取外部文件（避免任意路径读取）
    return {};
}

std::string DjVuBook::get_string(const std::string& path) {
    if (path.compare(0, 6, "#page=") == 0) {
        std::string num = path.substr(6);
        if (num.empty() || num.size() > 9) return "";
        long long page_num = 0;
        for (char c : num) {
            if (c < '0' || c > '9') return "";
            page_num = page_num * 10 + (c - '0');
        }
        page_num -= 1;
        if (page_num < 0 || page_num >= static_cast<long long>(impl->pages.size())) {
            return "";
        }
        return render_page_html(static_cast<size_t>(page_num));
    }
    return "";
}

std::string DjVuBook::get_book_path() {
    return impl->book_path;
}

std::string DjVuBook::get_current_dir() {
    return impl->current_dir;
}

std::string DjVuBook::get_chapter_name_by_id(int spine_id) {
    if (spine_id >= 0 && spine_id < static_cast<int>(impl->package.toc.size())) {
        return impl->package.toc[spine_id].label;
    }
    return "";
}

std::string DjVuBook::get_title() {
    return impl->title;
}

std::string DjVuBook::get_author() {
    return impl->author;
}

std::string DjVuBook::get_version() {
    return impl->version;
}

std::vector<OCFRef>& DjVuBook::get_spine() {
    return impl->spine;
}

OCFPackage& DjVuBook::get_ocf_package() {
    return impl->package;
}

bool DjVuBook::has_script() {
    return false;
}

bool DjVuBook::has_font() {
    // Djbz 是 JB2 形状字典而非字体
    return false;
}

bool DjVuBook::has_css() {
    return false;
}

void DjVuBook::clear() {
    impl->clear();
}

std::string DjVuBook::resolve_path(std::string base_url, std::string href) {
    if (href.empty()) return base_url;
    if (href[0] == '#') return base_url + href;
    if (href.find("://") != std::string::npos) return href;

    if (href[0] == '/') {
        std::string base_dir = impl->current_dir;
        if (!base_dir.empty() && base_dir.back() != '/') base_dir += '/';
        return base_dir + href.substr(1);
    }

    std::string base_dir = base_url;
    size_t last_slash = base_dir.find_last_of('/');
    if (last_slash != std::string::npos) {
        base_dir = base_dir.substr(0, last_slash + 1);
    }
    else if (!base_dir.empty()) {
        base_dir = impl->current_dir;
    }
    return base_dir + href;
}
