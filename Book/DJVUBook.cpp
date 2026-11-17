#include "DJVUBook.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <cstdlib>
#include <stdexcept>
#include <algorithm>
#include <cstring>
#include <cctype>
#include <miniz/miniz.h>

// ==================== 内部数据结构 ====================

// 共享组件（FORM:DJVI，通常为 Djbz 形状字典）——需与 DJVUBook.h 中的前向声明一致
struct DjVuComponent {
    std::string id, name;
    int type = 0;                 // DIRM 类型：0 include / 1 page / 2 thumbs / 3 shared anno
    uint64_t form_off = 0;        // FORM 头绝对偏移
    uint64_t data_off = 0;        // FORM 数据区偏移
    uint64_t data_size = 0;       // FORM 数据区大小
    mutable std::shared_ptr<djc::JB2Content> dict;
    mutable bool tried = false;
};

namespace {

    constexpr size_t DJVU_MAX_FILE_SIZE = 256ull * 1024 * 1024;  // 文件上限 256MB
    constexpr size_t DJVU_MAX_INFLATE = 64ull * 1024 * 1024;     // 解压上限 64MB
    constexpr int DJVU_MAX_DEPTH = 8;                            // IFF 嵌套深度上限
    constexpr size_t DJVU_MAX_PAGES = 20000;                     // 页数上限
    constexpr int DJVU_RENDER_MAX_DIM = 16384;                   // 渲染最大边长
    constexpr uint64_t DJVU_RENDER_MAX_PIXELS = 40ull * 1024 * 1024;
    constexpr int DJVU_PNG_MAX_DIM = 1600;                       // 输出 PNG 最大边长

    // 页面图像缓存（LRU）
    constexpr size_t IMG_CACHE_MAX_BYTES = 96ull * 1024 * 1024;
    constexpr size_t IMG_CACHE_MAX_COUNT = 6;

    struct ChunkRef {
        uint64_t off = 0;
        uint32_t len = 0;
    };

    struct DjVuPage {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t dpi = 300;
        int version_byte = 18;        // INFO 版本（<=18 时 JB2 启用旧版兼容）
        std::string text;             // 提取出的 UTF-8 文本
        bool has_image = false;       // 是否含图像层
        bool has_text_layer = false;
        // 图像相关块（文件内偏移，按出现顺序）
        std::vector<ChunkRef> sjbz, djbz, smmr;
        std::vector<ChunkRef> bg44, fg44, bgjp, fgjp, fgbz;
        std::vector<std::string> incl_ids;   // INCL 共享组件引用

        bool has_image_chunks() const {
            return !sjbz.empty() || !smmr.empty() || !bg44.empty() ||
                   !fg44.empty() || !bgjp.empty() || !fgjp.empty() ||
                   !fgbz.empty() || !djbz.empty();
        }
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
    std::string version = "DJVU/2.0";

    std::vector<uint8_t> file_data;
    std::vector<DjVuPage> pages;
    std::vector<DjVuComponent> components;   // 共享组件（FORM:DJVI）
    std::vector<uint8_t> dirm_raw;           // DIRM 原始数据（如有）
    std::string dirm_default_id;             // 唯一共享组件时的 id

    // 页面图像缓存（PNG 或占位 BMP）
    struct PageImageEntry {
        std::vector<uint8_t> data;
        bool png = false;
    };
    std::map<int, PageImageEntry> img_cache;
    std::vector<int> img_order;              // 旧 → 新
    size_t img_bytes = 0;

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
        version = "DJVU/2.0";
        file_data.clear();
        pages.clear();
        components.clear();
        dirm_raw.clear();
        dirm_default_id.clear();
        img_cache.clear();
        img_order.clear();
        img_bytes = 0;
    }

    void cache_touch(int idx, std::vector<uint8_t> data, bool png) {
        auto it = img_cache.find(idx);
        if (it != img_cache.end()) {
            img_bytes -= it->second.data.size();
            it->second.data = std::move(data);
            it->second.png = png;
            img_bytes += it->second.data.size();
            // 移到最新
            auto oi = std::find(img_order.begin(), img_order.end(), idx);
            if (oi != img_order.end()) img_order.erase(oi);
            img_order.push_back(idx);
        } else {
            img_bytes += data.size();
            img_cache.emplace(idx, PageImageEntry{ std::move(data), png });
            img_order.push_back(idx);
        }
        while ((img_bytes > IMG_CACHE_MAX_BYTES && img_cache.size() > 1) ||
               (img_cache.size() > IMG_CACHE_MAX_COUNT)) {
            if (img_order.size() <= 1) break;
            int victim = img_order.front();
            img_order.erase(img_order.begin());
            auto vit = img_cache.find(victim);
            if (vit == img_cache.end()) continue;
            img_bytes -= vit->second.data.size();
            img_cache.erase(vit);
        }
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
    apply_dirm_ids();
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

    impl->version = (form_type == "DJVM") ? "DJVM/2.0" : "DJVU/2.0";

    if (form_type == "DJVU") {
        return parse_page_form(data_off, data_size, 0);
    }
    return walk_form(data_off, data_size, form_type, 0);
}

// 遍历 DJVM 顶层：FORM:DJVU → 页面；FORM:DJVI → 共享组件；DIRM → 文档目录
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
                    // 共享组件（通常含 Djbz 形状字典）
                    DjVuComponent comp;
                    comp.form_off = pos;
                    comp.data_off = sub_off;
                    comp.data_size = sub_size;
                    impl->components.push_back(std::move(comp));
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
        else if (id == "DIRM") {
            if (in_bounds(data_off, chunk_size)) {
                impl->dirm_raw.assign(impl->file_data.data() + data_off,
                                      impl->file_data.data() + data_off + chunk_size);
            }
        }
        // INFO/NAVM 等顶层块在页面/文档层面另行处理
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
        else if (id == "Sjbz") {
            page.has_image = true;
            page.sjbz.push_back({ data_off, chunk_size });
        }
        else if (id == "Smmr") {
            page.has_image = true;
            page.smmr.push_back({ data_off, chunk_size });
        }
        else if (id == "Djbz") {
            page.has_image = true;
            page.djbz.push_back({ data_off, chunk_size });
        }
        else if (id == "BG44" || id == "BG2K") {
            page.has_image = true;
            page.bg44.push_back({ data_off, chunk_size });
        }
        else if (id == "FG44" || id == "FG2K") {
            page.has_image = true;
            page.fg44.push_back({ data_off, chunk_size });
        }
        else if (id == "BGjp") {
            page.has_image = true;
            page.bgjp.push_back({ data_off, chunk_size });
        }
        else if (id == "FGjp") {
            page.has_image = true;
            page.fgjp.push_back({ data_off, chunk_size });
        }
        else if (id == "FGbz") {
            page.has_image = true;
            page.fgbz.push_back({ data_off, chunk_size });
        }
        else if (id == "INCL") {
            std::string ref = read_str(data_off, chunk_size);
            // 去除结尾 NUL 与空白
            while (!ref.empty() && (ref.back() == '\0' || ref.back() == ' ')) ref.pop_back();
            if (!ref.empty()) page.incl_ids.push_back(ref);
        }
        else if (id == "FORM") {
            // 页内嵌套 FORM（少见），忽略内容
        }
        // 其他块（TH44 等）忽略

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
    page.version_byte = impl->file_data[off + 6];
    // off+7: flags
}

// DIRM：文档目录（bundled 文档记录各组件的 id/name/类型/偏移）
// 依据 DIRM 为共享组件分配 id/name
// 匹配策略：bundled 文档按 FORM 偏移精确匹配；余者按顺序对齐；无 DIRM 时跳过。
void DjVuBook::apply_dirm_ids() {
    const std::vector<uint8_t>& raw = impl->dirm_raw;
    if (raw.size() < 3) return;
    try {
        size_t pos = 0;
        unsigned ver = raw[pos++];
        bool bundled = (ver & 0x80) != 0;
        ver &= 0x7f;
        if (ver > 1) return;   // 未知目录版本
        unsigned files = (unsigned(raw[pos]) << 8) | raw[pos + 1];
        pos += 2;
        std::vector<uint32_t> offs(files, 0);
        if (bundled) {
            for (unsigned i = 0; i < files; ++i) {
                if (pos + 4 > raw.size()) throw djc::DjVuCodecError{ "bad DIRM offsets" };
                offs[i] = (uint32_t(raw[pos]) << 24) | (uint32_t(raw[pos + 1]) << 16) |
                          (uint32_t(raw[pos + 2]) << 8) | raw[pos + 3];
                pos += 4;
                if (ver == 0) pos += 3;   // 旧版内联 size24
            }
        }
        // 余下内容经 BZZ：sizes（ver>0）、flags、名称块
        std::vector<uint8_t> dec = djc::bzz_decode(raw.data() + pos, raw.size() - pos);
        size_t dp = 0;
        std::vector<unsigned> sizes(files, 0);
        std::vector<unsigned> flags(files, 0);
        if (ver > 0) {
            for (unsigned i = 0; i < files; ++i) {
                if (dp + 3 > dec.size()) throw djc::DjVuCodecError{ "bad DIRM sizes" };
                sizes[i] = (unsigned(dec[dp]) << 16) | (unsigned(dec[dp+1]) << 8) | dec[dp+2];
                dp += 3;
            }
        }
        for (unsigned i = 0; i < files; ++i) {
            if (dp + 1 > dec.size()) throw djc::DjVuCodecError{ "bad DIRM flags" };
            flags[i] = dec[dp++];
        }
        if (ver == 0) {
            for (unsigned i = 0; i < files; ++i) {
                unsigned f0 = flags[i];
                unsigned f1 = (f0 & 0x1) ? 1u : 0u;   // IS_PAGE_0 → PAGE
                if (f0 & 0x2) f1 |= 0x80;             // HAS_NAME_0
                if (f0 & 0x4) f1 |= 0x40;             // HAS_TITLE_0
                flags[i] = f1;
            }
        }
        // 名称块：\0 分隔的 id[/name[/title]]
        std::vector<std::string> ids(files), names(files);
        auto read_cstr = [&](std::string& dst) {
            size_t e = dp;
            while (e < dec.size() && dec[e] != 0) ++e;
            dst.assign(reinterpret_cast<const char*>(dec.data()) + dp, e - dp);
            dp = e < dec.size() ? e + 1 : dec.size();
        };
        for (unsigned i = 0; i < files; ++i) {
            read_cstr(ids[i]);
            if (flags[i] & 0x80) read_cstr(names[i]);
            else names[i] = ids[i];
            if (flags[i] & 0x40) {   // title：读取后丢弃
                std::string t;
                read_cstr(t);
            }
        }
        // 类型 0(INCLUDE)/3(SHARED_ANNO) 视为共享组件条目
        std::vector<size_t> entry_of_component;   // 与 components 对齐
        entry_of_component.assign(impl->components.size(), SIZE_MAX);
        std::vector<bool> entry_used;
        std::vector<size_t> entries;              // 共享组件类条目索引
        for (unsigned i = 0; i < files; ++i) {
            unsigned type = flags[i] & 0x3f;
            if (type == 0 || type == 3) entries.push_back(i);
        }
        if (djc::djv_debug_enabled()) {
            fprintf(stderr, "DIRM: files=%zu components=%zu entries=%zu\n",
                    (size_t)files, impl->components.size(), entries.size());
            for (unsigned i = 0; i < files && i < 12; ++i)
                fprintf(stderr, "  entry[%u]: flags=0x%02x off=%u id='%s'\n",
                        i, flags[i], offs[i], ids[i].c_str());
            for (size_t ci = 0; ci < impl->components.size() && ci < 5; ++ci)
                fprintf(stderr, "  comp[%zu]: form_off=%llu\n",
                        ci, (unsigned long long)impl->components[ci].form_off);
        }
        entry_used.assign(entries.size(), false);
        // 1) 偏移精确匹配
        if (bundled) {
            for (size_t ci = 0; ci < impl->components.size(); ++ci) {
                for (size_t ei = 0; ei < entries.size(); ++ei) {
                    if (entry_used[ei]) continue;
                    if (offs[entries[ei]] != 0 &&
                        offs[entries[ei]] == impl->components[ci].form_off) {
                        entry_of_component[ci] = entries[ei];
                        entry_used[ei] = true;
                        break;
                    }
                }
            }
        }
        // 2) 顺序对齐剩余项
        size_t ei = 0;
        for (size_t ci = 0; ci < impl->components.size(); ++ci) {
            if (entry_of_component[ci] != SIZE_MAX) continue;
            while (ei < entries.size() && entry_used[ei]) ++ei;
            if (ei >= entries.size()) break;
            entry_of_component[ci] = entries[ei];
            entry_used[ei] = true;
        }
        for (size_t ci = 0; ci < impl->components.size(); ++ci) {
            if (entry_of_component[ci] == SIZE_MAX) continue;
            unsigned e = unsigned(entry_of_component[ci]);   // 直接是文件索引
            impl->components[ci].id = ids[e];
            impl->components[ci].name = names[e];
            impl->components[ci].type = int(flags[e] & 0x3f);
        }
    } catch (...) {
        fprintf(stderr, "DIRM parse error\n");
    }
    //if (getenv("DJVU_DEBUG")) {
    //    fprintf(stderr, "components: %zu\n", impl->components.size());
    //    for (auto& c : impl->components)
    //        fprintf(stderr, "  comp id=%s name=%s form_off=%llu\n",
    //                c.id.c_str(), c.name.c_str(), (unsigned long long)c.form_off);
    //}
}

// ==================== 文本/注释/元数据 ====================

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

// ==================== 共享字典解析 ====================

std::shared_ptr<djc::JB2Content> DjVuBook::resolve_shared_dict(size_t page_index) const {
    const DjVuPage& page = impl->pages[page_index];
    // 1) 页面内 Djbz 优先
    if (!page.djbz.empty()) {
        try {
            auto dict = std::make_shared<djc::JB2Content>();
            const ChunkRef& c = page.djbz[0];
            if (in_bounds(c.off, c.len)) {
                djc::jb2_decode_dict(impl->file_data.data() + c.off, c.len, *dict);
                return dict;
            }
        } catch (...) {
            return nullptr;
        }
        return nullptr;
    }
    // 2) INCL 引用的共享组件
    //if (getenv("DJVU_DEBUG")) {
    //    fprintf(stderr, "page %zu incl refs: %zu, comps: %zu\n",
    //            page_index + 1, page.incl_ids.size(), impl->components.size());
    //    for (auto& ref : page.incl_ids)
    //        fprintf(stderr, "  ref=%s\n", ref.c_str());
    //}
    for (const std::string& ref : page.incl_ids) {
        for (auto& comp : impl->components) {
            if (djc::djv_debug_enabled())
                fprintf(stderr, "  incl ref='%s' vs comp id='%s' name='%s'\n",
                        ref.c_str(), comp.id.c_str(), comp.name.c_str());
            if (comp.id != ref && comp.name != ref) continue;
            if (!comp.tried) {
                comp.tried = true;
                try {
                    auto dict = std::make_shared<djc::JB2Content>();
                    decode_component_dict(comp, *dict);
                    comp.dict = dict;
                } catch (...) {
                    comp.dict.reset();
                }
            }
            return comp.dict;
        }
    }
    // 3) 容错：全文档仅一个组件且页面确实引用了它
    if (impl->components.size() == 1) {
        auto& comp = impl->components[0];
        if (!comp.tried) {
            comp.tried = true;
            try {
                auto dict = std::make_shared<djc::JB2Content>();
                decode_component_dict(comp, *dict);
                comp.dict = dict;
            } catch (...) {
                comp.dict.reset();
            }
        }
        return comp.dict;
    }
    return nullptr;
}

// 遍历组件 FORM 数据区，解码其中的 Djbz
void DjVuBook::decode_component_dict(const DjVuComponent& comp,
                                     djc::JB2Content& dict) const {
    uint64_t end = comp.data_off + comp.data_size;
    uint64_t pos = comp.data_off;
    while (pos + 8 <= end) {
        std::string id = read_str(pos, 4);
        uint32_t chunk_size = read_be32(pos + 4);
        uint64_t data_off = pos + 8;
        if (data_off + chunk_size > end) break;
        if (id == "Djbz" && in_bounds(data_off, chunk_size)) {
            djc::jb2_decode_dict(impl->file_data.data() + data_off, chunk_size, dict);
            return;
        }
        pos = data_off + chunk_size;
        if (chunk_size & 1) ++pos;
    }
    throw djc::DjVuCodecError{ "component has no Djbz" };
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
         << "<style>body{margin:1em auto;max-width:48em;}"
         << ".djvu-pageinfo{color:#888;font-size:0.85em;margin-bottom:0.6em;}"
         << ".djvu-note{color:#999;font-size:0.85em;margin-top:0.8em;}"
         << "img.djvu-page{max-width:100%;height:auto;}"
         << "img.djvu-placeholder{max-width:100%;height:auto;border:1px solid #ddd;}"
         << "</style></head><body>";
    html << "<div class=\"djvu-pageinfo\">DjVu · Page " << (page_index + 1)
         << " · " << page.width << "×" << page.height
         << " · " << page.dpi << " dpi</div>";

    if (page.has_image_chunks()) {
        // 扫描页：整页图像（get_binary 内部解码失败时回退占位图）
        html << "<img class=\"djvu-page\" src=\"#page=" << (page_index + 1)
             << "\" alt=\"DjVu page " << (page_index + 1) << "\">";
        if (!page.text.empty()) {
            html << "<div class=\"djvu-note\">此页含可提取文本层"
                    "（已用于目录与书签预览）。</div>";
        }
    }
    else if (!page.text.empty()) {
        // 纯文本页：按空行分段，行内换行保留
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
    }
    else {
        html << "<img class=\"djvu-placeholder\" src=\"#page=" << (page_index + 1)
             << "\" alt=\"DjVu page " << (page_index + 1) << "\">";
        html << "<div class=\"djvu-note\">此页不含可解码的图像数据。</div>";
    }
    html << "</body></html>";
    return html.str();
}

// 解码并合成页面 → PNG 字节（行序与缩放由 DjVuCodec 处理）
std::vector<uint8_t> DjVuBook::render_page_png(size_t page_index) const {
    const DjVuPage& page = impl->pages[page_index];
    int w = int(page.width), h = int(page.height);
    if (w <= 0 || h <= 0 || w > DJVU_RENDER_MAX_DIM || h > DJVU_RENDER_MAX_DIM ||
        uint64_t(w) * h > DJVU_RENDER_MAX_PIXELS)
        throw djc::DjVuCodecError{ "page size out of range" };

    auto chunk = [&](const ChunkRef& c) -> std::pair<const uint8_t*, size_t> {
        if (!in_bounds(c.off, c.len)) throw djc::DjVuCodecError{ "chunk out of range" };
        return { impl->file_data.data() + c.off, c.len };
    };

    djc::PageLayers layers;
    layers.width = w;
    layers.height = h;

    // ---- 共享字典 + JB2 二值层 ----
    std::shared_ptr<djc::JB2Content> shared = resolve_shared_dict(page_index);
    std::unique_ptr<djc::JB2Content> jb2;
    if (!page.sjbz.empty()) {
        auto [p, n] = chunk(page.sjbz[0]);
        jb2 = std::make_unique<djc::JB2Content>();
        djc::jb2_decode_image(p, n, *jb2, shared.get(), page.version_byte <= 18);
        layers.jb2 = jb2.get();
    }

    // ---- Smmr（G4）掩码 ----
    std::vector<uint8_t> mmr;
    if (!page.smmr.empty()) {
        int mw = 0, mh = 0;
        auto [p, n] = chunk(page.smmr[0]);
        djc::mmr_decode(p, n, mw, mh, mmr);
        if (mw == w && mh == h) layers.mmr_mask = &mmr;
    }

    // ---- 背景 ----
    if (!page.bg44.empty()) {
        djc::IW44Decoder dec(true);
        for (const ChunkRef& c : page.bg44) {
            auto [p, n] = chunk(c);
            dec.decode_chunk(p, n);
        }
        dec.render(layers.bg, layers.bg_w, layers.bg_h);
        // 背景分辨率可低于页面（IW44 降采样存储），compose_page 会按比例采样
        if (layers.bg_w <= 0 || layers.bg_h <= 0) layers.bg.clear();
    } else if (!page.bgjp.empty()) {
        auto [p, n] = chunk(page.bgjp[0]);
        layers.bg = djc::jpeg_decode_rgb(p, n, layers.bg_w, layers.bg_h);
        if (layers.bg_w <= 0 || layers.bg_h <= 0) layers.bg.clear();
    }

    // ---- 前景：FGbz（调色板）优先，其次 FG44 / FGjp ----
    if (!page.fgbz.empty() && layers.jb2) {
        auto [p, n] = chunk(page.fgbz[0]);
        if (n >= 3 && (p[0] & 0x7f) == 0) {
            unsigned pal_n = (unsigned(p[1]) << 8) | p[2];
            size_t pal_off = 3;
            if (pal_n > 0 && size_t(3) * pal_n + pal_off <= n) {
                layers.palette.assign(p + pal_off, p + pal_off + size_t(3) * pal_n);
                if (p[0] & 0x80) {
                    size_t ds_off = pal_off + size_t(3) * pal_n;
                    if (ds_off + 3 <= n) {
                        uint64_t datasize = (uint64_t(p[ds_off]) << 16) |
                            (uint64_t(p[ds_off+1]) << 8) | p[ds_off+2];
                        if (datasize > 0 && datasize <= layers.jb2->blits.size() &&
                            datasize * 2 <= djc::DJVU_CODEC_MAX_OUTPUT) {
                            std::vector<uint8_t> zz = djc::bzz_decode(
                                p + ds_off + 3, n - ds_off - 3);
                            if (zz.size() >= datasize * 2) {
                                layers.colordata.resize(datasize);
                                for (uint64_t i = 0; i < datasize; ++i) {
                                    layers.colordata[i] =
                                        int((zz[i*2] << 8) | zz[i*2+1]);
                                    if (layers.colordata[i] >= int(pal_n))
                                        layers.colordata[i] = -1;
                                }
                            }
                        }
                    }
                }
            }
        }
    } else if (!page.fg44.empty()) {
        djc::IW44Decoder dec(true);
        for (const ChunkRef& c : page.fg44) {
            auto [p, n] = chunk(c);
            dec.decode_chunk(p, n);
        }
        dec.render(layers.fg, layers.fg_w, layers.fg_h);
        // 前景分辨率可与页面不同，compose_page 会按比例采样
        if (layers.fg_w <= 0 || layers.fg_h <= 0) {
            layers.fg.clear();
        }
    } else if (!page.fgjp.empty()) {
        auto [p, n] = chunk(page.fgjp[0]);
        layers.fg = djc::jpeg_decode_rgb(p, n, layers.fg_w, layers.fg_h);
        if (layers.fg_w <= 0 || layers.fg_h <= 0) {
            layers.fg.clear();
        }
    }

    // ---- 合成 + PNG ----
    std::vector<uint8_t> rgba = djc::compose_page(layers);
    return djc::rgba_to_png(rgba, w, h, DJVU_PNG_MAX_DIM);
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

        // 缓存命中
        auto it = impl->img_cache.find(idx);
        if (it != impl->img_cache.end()) {
            // 刷新 LRU 顺序
            auto oi = std::find(impl->img_order.begin(), impl->img_order.end(), idx);
            if (oi != impl->img_order.end()) {
                impl->img_order.erase(oi);
                impl->img_order.push_back(idx);
            }
            return it->second.data;
        }

        // 解码整页图像；任何失败回退为占位图
        std::vector<uint8_t> result;
        bool is_png = false;
        const DjVuPage& page = impl->pages[idx];
        if (page.has_image_chunks()) {
            try {
                result = render_page_png(static_cast<size_t>(idx));
                is_png = true;
            } catch (const std::exception& e) {
                fprintf(stderr, "DjVu: page %d decode failed: %s\n", idx + 1, e.what());
                result.clear();
            } catch (...) {
                fprintf(stderr, "DjVu: page %d decode failed (unknown)\n", idx + 1);
                result.clear();
            }
        }
        if (result.empty()) {
            result = render_placeholder_bmp(static_cast<size_t>(idx));
            is_png = false;
        }
        impl->cache_touch(idx, std::move(result), is_png);
        return impl->img_cache[idx].data;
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
