#include "EPUBBook.h"
#include "FontObfuscation.h"
#include "TextUtil.h"
#include "../Core/DebugLog.h"
#include <mutex>
#include <set>
#include <thread>
#include <atomic>
#include <cstdio>
#include <cstdlib>
namespace fs = std::filesystem;

// UTF-8 字节串 → fs::path：经 os_path（Win=CP_UTF8 显式转宽构造，POSIX=窄串直用），
// 避开 Windows fs::path 窄构造的 ANSI(ACP) 解码——否则中文内部路径经
// generic_string() 往返后与 zip 中央目录字节名不一致，read_zip 定位失败（audit B-03）。
static fs::path fs_path_from_u8(const std::string& s) {
    return fs::path(bookutil::os_path(s));
}
// fs::path → UTF-8 字节串：generic_u8string 直取（C++20），不经 ANSI 代码页
static std::string fs_path_to_u8(const fs::path& p) {
    auto u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

// ---- 包内路径拼接（纯字符串，不经 std::filesystem）----
// 不用 fs::path 的原因：MSVC 的 path 对含 ':' 的文件名 extension() 返回空，
// has_extension() 随之误判为目录——多看/Calibre 导出的资源名普遍含 ':' '*' '|'，
// 会让 CSS 内的 @import / @font-face 相对路径解析到错误目录（整张字体表丢失）。
static bool zip_base_is_file(const std::string& base)
{
    if (base.empty() || base.back() == '/') return false;
    const std::size_t pos = base.find_last_of('/');
    const std::string last = (pos == std::string::npos) ? base : base.substr(pos + 1);
    return last.find('.') != std::string::npos;
}

static std::string zip_join_path(const std::string& base, const std::string& url, bool base_is_file)
{
    std::string dir = base;
    if (base_is_file) {
        const std::size_t pos = dir.find_last_of('/');
        dir = (pos == std::string::npos) ? std::string() : dir.substr(0, pos);
    }
    std::string joined;
    if (!url.empty() && url.front() == '/') joined = url;         // 绝对路径：忽略 base
    else if (dir.empty()) joined = url;
    else joined = dir + "/" + url;

    std::vector<std::string> parts;
    std::size_t i = 0;
    while (i <= joined.size()) {
        std::size_t j = joined.find('/', i);
        if (j == std::string::npos) j = joined.size();
        const std::string seg = joined.substr(i, j - i);
        if (seg == "..") { if (!parts.empty()) parts.pop_back(); }
        else if (!seg.empty() && seg != ".") parts.push_back(seg);
        if (j == joined.size()) break;
        i = j + 1;
    }
    std::string out;
    for (const std::string& p : parts) {
        if (!out.empty()) out += '/';
        out += p;
    }
    return out;
}

static bool zip_is_external_url(const std::string& url)
{
    std::string low = url;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return low.compare(0, 7, "http://") == 0 || low.compare(0, 8, "https://") == 0 ||
           low.compare(0, 7, "mailto:") == 0 || low.compare(0, 11, "javascript:") == 0 ||
           low.compare(0, 5, "data:") == 0;
}

// 剥离片段锚点与查询串（zip 定位只认文件路径）。
static void zip_strip_fragment_query(std::string& url)
{
    const std::size_t h = url.find('#');
    if (h != std::string::npos) url = url.substr(0, h);
    const std::size_t q = url.find('?');
    if (q != std::string::npos) url = url.substr(0, q);
}

// LRU 资源缓存互斥锁（审计 B-02）：保护 m_cache / m_lru / m_cache_bytes /
// m_current_html_path。只锁缓存表操作本身；zip 定位与解压等重活全部在锁外完成。
// 多个 EPUBBook 实例并存时共用此锁，仅降低并发度、不影响正确性。
static std::mutex s_lruMtx;
// ---------- 工具 ----------

#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <gumbo.h>

namespace epubfix {
std::string xml_local_name(const char* qualified_name) {
    if (!qualified_name || !*qualified_name) return {};
    const char* colon = std::strrchr(qualified_name, ':');
    return (colon && colon[1]) ? std::string(colon + 1) : std::string(qualified_name);
}
} // namespace epubfix

namespace {
// P0-1：先精确、失败按局部名回退——tinyxml2 的 FirstChildElement("manifest") 等
// 精确匹配不认 opf:/ncx: 前缀，此类书 manifest/spine/navMap 全空（打不开/无目录）。
// 精确名是局部名的特例，混合文档下精确项优先。
tinyxml2::XMLElement* doc_first_child(tinyxml2::XMLDocument& doc, const char* tag) {
    if (auto* e = doc.FirstChildElement(tag)) return e;
    for (auto* e = doc.FirstChildElement(); e; e = e->NextSiblingElement())
        if (epubfix::xml_local_name(e->Name()) == tag) return e;
    return nullptr;
}
tinyxml2::XMLElement* first_child(tinyxml2::XMLElement* parent, const char* tag) {
    if (!parent) return nullptr;
    if (auto* e = parent->FirstChildElement(tag)) return e;
    for (auto* e = parent->FirstChildElement(); e; e = e->NextSiblingElement())
        if (epubfix::xml_local_name(e->Name()) == tag) return e;
    return nullptr;
}
tinyxml2::XMLElement* next_sibling(tinyxml2::XMLElement* from, const char* tag) {
    if (!from) return nullptr;
    if (auto* e = from->NextSiblingElement(tag)) return e;
    for (auto* e = from->NextSiblingElement(); e; e = e->NextSiblingElement())
        if (epubfix::xml_local_name(e->Name()) == tag) return e;
    return nullptr;
}

// 从单个 <meta ...> 标签取属性（属性名大小写不敏感，兼容单/双引号）。
std::string html_meta_attr(const std::string& tag, const char* wanted) {
    const size_t wantLen = std::strlen(wanted);
    for (size_t i = 0; i + 1 < tag.size(); ++i) {
        const unsigned char c0 = static_cast<unsigned char>(tag[i]);
        if (!std::isalpha(c0) && tag[i] != '_' && tag[i] != ':') continue;
        const size_t ns = i;
        while (i < tag.size() &&
               (std::isalnum(static_cast<unsigned char>(tag[i])) ||
                tag[i] == '_' || tag[i] == '-' || tag[i] == ':')) ++i;
        const std::string name = tag.substr(ns, i - ns);
        if (name.size() != wantLen) continue;
        bool eq = true;
        for (size_t k = 0; k < wantLen; ++k) {
            if (std::tolower(static_cast<unsigned char>(name[k])) !=
                std::tolower(static_cast<unsigned char>(wanted[k]))) { eq = false; break; }
        }
        if (!eq) continue;
        size_t j = i;
        while (j < tag.size() && std::isspace(static_cast<unsigned char>(tag[j]))) ++j;
        if (j >= tag.size() || tag[j] != '=') continue;
        ++j;
        while (j < tag.size() && std::isspace(static_cast<unsigned char>(tag[j]))) ++j;
        if (j >= tag.size() || (tag[j] != '"' && tag[j] != '\'')) continue;
        const char q = tag[j++];
        const size_t vs = j;
        while (j < tag.size() && tag[j] != q) ++j;
        return tag.substr(vs, j - vs);
    }
    return {};
}

// P2-b：CRC/解压失败的图片降级为占位图，避免坏图变空白块。
bool is_image_entry(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".gif" ||
           ext == ".webp" || ext == ".bmp" || ext == ".svg" || ext == ".tif" ||
           ext == ".tiff" || ext == ".ico";
}
std::shared_ptr<const std::vector<uint8_t>> broken_image_placeholder() {
    // 16x16 浅灰底 + 深灰交叉叉，合法 PNG（stb_image 嗅探魔数解码，与条目扩展名无关）。
    static const auto ph = [] {
        static const unsigned char png[] = {
            0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,
            0x00,0x00,0x00,0x10,0x00,0x00,0x00,0x10,0x08,0x06,0x00,0x00,0x00,0x1f,0xf3,0xff,
            0x61,0x00,0x00,0x00,0x5a,0x49,0x44,0x41,0x54,0x78,0x9c,0x63,0x88,0x8a,0x8a,0xfa,
            0x0f,0xc2,0x77,0xee,0xdc,0x21,0x09,0xc3,0xf4,0x31,0xc0,0x18,0xa4,0x18,0x82,0xac,
            0x87,0x01,0x5d,0x80,0x14,0xcd,0x20,0x3e,0x03,0x2e,0x09,0x62,0x34,0xa3,0x18,0x40,
            0xc8,0x10,0x5c,0x72,0x0c,0xc4,0x28,0xc4,0x67,0x30,0x86,0x01,0xe8,0x1a,0x08,0x79,
            0x0d,0xab,0x01,0xd8,0x0c,0xc1,0xa5,0x8e,0x36,0x06,0x50,0xe4,0x05,0x8a,0x02,0x91,
            0xa2,0x68,0xa4,0x28,0x21,0x51,0x94,0x94,0x29,0xce,0x4c,0x94,0x66,0x67,0x00,0x30,
            0xf6,0x0d,0x1e,0xaf,0xff,0x96,0x67,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,
            0x42,0x60,0x82
        };
        return std::make_shared<const std::vector<uint8_t>>(png, png + sizeof(png));
    }();
    return ph;
}
} // namespace

namespace HtmlWordCounter {

    // ============================================================
    // 模块 1: 文本提取与清理 (保持不变)
    // ============================================================
    // 迭代式 DFS：恶意 EPUB 可构造数万层嵌套标签，递归遍历会直接爆栈
    // （NCX/Nav 的 64 层钳制不覆盖本路径）。显式栈无深度上限且不丢文本。
    constexpr size_t MAX_TEXT_BYTES = 64ull * 1024 * 1024;
    void extract_text_from_node(GumboNode* node, std::string& output) {
        if (!node) return;
        std::vector<GumboNode*> stack{ node };
        while (!stack.empty()) {
            GumboNode* cur = stack.back();
            stack.pop_back();
            if (!cur) continue;
            if (cur->type == GUMBO_NODE_TEXT) {
                if (cur->v.text.text) output.append(cur->v.text.text);
                if (output.size() > MAX_TEXT_BYTES) return;   // 防超长文本撑爆内存
                continue;
            }
            if (cur->type != GUMBO_NODE_ELEMENT) continue;
            if (cur->v.element.tag == GUMBO_TAG_SCRIPT ||
                cur->v.element.tag == GUMBO_TAG_STYLE) continue;
            GumboVector* children = &cur->v.element.children;
            // 逆序入栈以保持原递归的前序（左→右）文本顺序
            for (unsigned int i = children->length; i > 0; --i)
                stack.push_back(static_cast<GumboNode*>(children->data[i - 1]));
        }
    }

    std::string clean_text(const std::string& raw_text) {
        std::string result;
        result.reserve(raw_text.size());
        bool in_whitespace = false;
        for (char c : raw_text) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                if (!in_whitespace) { result += ' '; in_whitespace = true; }
            }
            else {
                result += c; in_whitespace = false;
            }
        }
        // 去除首尾空格
        if (!result.empty() && result.back() == ' ') result.pop_back();
        if (!result.empty() && result.front() == ' ') result.erase(0, 1);
        return result;
    }

    // ============================================================
    // 模块 2: Unicode 辅助工具 (多语言支持核心)
    // ============================================================

    // 获取 UTF-8 字符的字节长度
    size_t get_utf8_char_len(unsigned char first_byte) {
        if ((first_byte & 0x80) == 0x00) return 1;       // 0xxxxxxx (ASCII)
        if ((first_byte & 0xE0) == 0xC0) return 2;       // 110xxxxx
        if ((first_byte & 0xF0) == 0xE0) return 3;       // 1110xxxx
        if ((first_byte & 0xF8) == 0xF0) return 4;       // 11110xxx
        return 1; // 非法字符按单字节处理
    }

    // 判断一个 UTF-8 字符是否是 "单词字符" (字母或数字)
    // 注意：简单的实现只覆盖 ASCII 字母。为了支持多语言单词（如 Café），理想情况下应使用 ICU 库。
    // 这里为了轻量化，假设 ASCII 范围内的符号为分隔符，汉字等由 CJK 判断处理。
    bool is_word_char(const std::string& text, size_t pos, size_t char_len) {
        unsigned char c = text[pos];
        // ASCII 字母数字
        if (char_len == 1 && std::isalnum(c)) return true;
        return false;
    }

    // 判断是否是 CJK (中日韩) 字符
    // 范围覆盖常用汉字、日文假名、韩文谚文
    bool is_cjk_char(const std::string& text, size_t pos, size_t char_len) {
        if (char_len < 3) return false; // CJK 字符通常是 3 字节 (也有扩展区是 4 字节)

        unsigned char b1 = text[pos];
        unsigned char b2 = text[pos + 1];

        // CJK Unified Ideographs (4E00-9FFF) -> E4 B8 80 - E9 BF BF
        // 这是一个简化判断，覆盖了绝大多数字符
        if (b1 == 0xE4 && b2 >= 0xB8) return true;
        if (b1 >= 0xE5 && b1 <= 0xE9) return true;

        // 日文假名等 (3040-30FF) -> E3 81 80 - E3 8F BF
        if (b1 == 0xE3 && b2 >= 0x81 && b2 <= 0x8F) return true;

        // 韩文 Hangul Syllables (AC00-D7AF) -> EA B0 80 - ED 9E AF
        if (b1 == 0xEA && b2 >= 0xB0) return true;
        if (b1 >= 0xEB && b1 <= 0xED) return true;

        return false;
    }

    // ============================================================
    // 模块 3: 多语言单词计数器
    // 逻辑：
    // 1. 如果是汉字 -> 直接计数 +1 (字=词)
    // 2. 如果是空格/标点 -> 结束当前单词
    // 3. 如果是英文字母 -> 累积，直到遇到分隔符，计数 +1
    // ============================================================
    size_t count_multilingual_words(const std::string& text) {
        if (text.empty()) return 0;

        size_t word_count = 0;
        bool in_word = false; // 标记是否正在处理英文单词

        for (size_t i = 0; i < text.size(); ) {
            unsigned char lead_byte = text[i];
            size_t char_len = get_utf8_char_len(lead_byte);

            if (i + char_len > text.size()) break; // 防止越界

            // 1. 检查 CJK 字符 (每个字算一个词)
            if (is_cjk_char(text, i, char_len)) {
                // 如果之前在统计英文单词，先结算那个单词
                if (in_word) {
                    word_count++;
                    in_word = false;
                }
                word_count++; // 汉字直接计数
            }
            // 2. 检查 ASCII 单词字符 (英文字母/数字)
            else if (char_len == 1 && std::isalnum(lead_byte)) {
                if (!in_word) {
                    in_word = true; // 开始一个新单词
                }
                // 否则继续在单词中，不做操作
            }
            // 3. 分隔符 (空格、标点符号、其他符号)
            else {
                if (in_word) {
                    word_count++;
                    in_word = false;
                }
                // 分隔符本身不计数
            }

            i += char_len;
        }

        // 处理字符串末尾可能残留的英文单词
        if (in_word) {
            word_count++;
        }

        return word_count;
    }

    // ============================================================
    // 主接口
    // ============================================================
    size_t count_words(const std::string& html_content) {
        GumboOutput* output = gumbo_parse(html_content.c_str());
        if (!output || !output->root) return 0;

        std::string raw_text;
        extract_text_from_node(output->root, raw_text);

        std::string clean_str = clean_text(raw_text);

        gumbo_destroy_output(&kGumboDefaultOptions, output);

        return count_multilingual_words(clean_str);
    }

} // namespace HtmlWordCounter


bool EPUBBook::is_xhtml(const std::string& file_path)
{
    auto dot = file_path.rfind('.');
    if (dot == std::string::npos) return false;

    std::string ext = file_path.substr(dot + 1);

    // 1. 小写
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    // 2. 去掉控制字符
    ext.erase(std::remove_if(ext.begin(), ext.end(),
        [](unsigned char c) { return c < 32 || c > 126; }),
        ext.end());

    // 3. 比较
    return ext == "xhtml" || ext == "html";
}

void EPUBBook::parse_ncx_points(tinyxml2::XMLElement* navPoint, int level,
    const std::string& opf_dir,
    std::vector<OCFNavPoint>& out)
{
    if (!navPoint || level >= 64) return;   // 深度上限，防恶意深层嵌套递归栈溢出
    // 目录 href 必须保留 #fragment：同文件内多个条目靠锚点区分（UI 侧
    // parse_link 会用 fragment 定位）；resolve_path 负责路径部分，锚点回贴。
    auto resolve_ref = [&](const std::string& src) -> std::string {
        if (src.empty()) return {};
        const size_t h = src.find('#');
        const std::string path = (h == std::string::npos) ? src : src.substr(0, h);
        const std::string frag = (h == std::string::npos) ? std::string() : src.substr(h);
        std::string r = resolve_path(
            fs_path_to_u8(fs_path_from_u8(m_ocf_pkg.toc_path).parent_path()), path);
        return r + frag;
    };
    // P0-1 扩展：ncx: 前缀元素（navMap/navPoint/navLabel/text/content）按局部名回退。
    for (auto* pt = navPoint; pt; pt = next_sibling(pt, "navPoint"))
    {
        auto* lbl = first_child(pt, "navLabel");
        auto* txt = first_child(lbl, "text");
        auto* con = first_child(pt, "content");

        std::string label = txt ? bookutil::normalize_toc_label(extract_text(txt)) : "";
        const bool emitted = !label.empty();
        if (emitted)
        {
            OCFNavPoint np;
            np.label = std::move(label);
            np.href = con && con->Attribute("src") ? resolve_ref(con->Attribute("src")) : "";
            np.order = level;               // 层级深度
            out.emplace_back(std::move(np));
        }

        // 递归子 <navPoint>；父项因空标题被丢弃时子项提升到父层级，
        // 避免目录出现凭空跳级。
        parse_ncx_points(first_child(pt, "navPoint"), emitted ? level + 1 : level,
                         opf_dir, out);
    }
}

void EPUBBook::parse_nav_list(tinyxml2::XMLElement* ol, int level,
    const std::string& opf_dir,
    std::vector<OCFNavPoint>& out)
{
    if (!ol || level >= 64) return;         // 深度上限，防恶意深层嵌套递归栈溢出
    auto resolve_ref = [&](const std::string& src) -> std::string {
        if (src.empty()) return {};
        const size_t h = src.find('#');
        const std::string path = (h == std::string::npos) ? src : src.substr(0, h);
        const std::string frag = (h == std::string::npos) ? std::string() : src.substr(h);
        std::string r = resolve_path(
            fs_path_to_u8(fs_path_from_u8(m_ocf_pkg.toc_path).parent_path()), path);
        return r + frag;
    };
    // P0-1 扩展：EPUB3 nav 的 html/body/nav/ol/li/a 亦可能有前缀，统一回退。
    for (auto* li = first_child(ol, "li"); li; li = next_sibling(li, "li"))
    {
        auto* a = first_child(li, "a");
        auto* sub = first_child(li, "ol");

        // li 无 <a>（分组标题常用 <span>）时条目本身不可导航，但子 <ol> 必须继续
        // 解析——此前直接 continue 会把整棵子树丢掉。子项提升到当前层级。
        if (!a)
        {
            if (sub)
                parse_nav_list(sub, level, opf_dir, out);
            continue;
        }

        std::string label = bookutil::normalize_toc_label(extract_text(a));
        const bool emitted = !label.empty();
        if (emitted)
        {
            OCFNavPoint np;
            np.label = std::move(label);
            np.href = a->Attribute("href") ? resolve_ref(a->Attribute("href")) : "";
            np.order = level;               // 层级深度
            out.emplace_back(std::move(np));
        }

        // 递归子 <ol>；父项因空标题被丢弃时子项提升到父层级。
        if (sub)
            parse_nav_list(sub, emitted ? level + 1 : level, opf_dir, out);
    }
}

std::string EPUBBook::extract_text(const tinyxml2::XMLElement* a)
{
    if (!a) return "";

    // 1. 拿到 <a> 的完整 XML 字符串
    tinyxml2::XMLPrinter printer;
    a->Accept(&printer);
    std::string xml = printer.CStr();   // "<a ...><span ...>I</span>: The Meadow</a>"

    // 2. 去掉最外层 <a ...> 和 </a>
    size_t gt = xml.find('>');
    if (gt == std::string::npos) return "";
    size_t start = gt + 1;
    size_t end = xml.rfind('<');
    if (end == std::string::npos || end <= start)
        return "";

    // 3. 手写扫描剥掉内层标签（避免每次调用都编译正则，显著提升目录解析速度）
    std::string plain;
    plain.reserve(end - start);
    bool in_tag = false;
    for (size_t i = start; i < end; ++i) {
        char c = xml[i];
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; continue; }
        if (!in_tag) plain += c;
    }

    // 4. 实体回解：XMLPrinter 输出会把文本节点里的 & < > " ' 重新转义为实体
    //    （如 "Polaroid Dust & Scratch" → "Polaroid Dust &amp; Scratch"），
    //    目录标签要的是原文本，这里做一次回解。数字字符引用一并处理；
    //    非法/超长/未知实体原样保留（防畸形输入吞字符）。
    if (plain.find('&') != std::string::npos) {
        std::string out;
        out.reserve(plain.size());
        for (size_t i = 0; i < plain.size(); ) {
            if (plain[i] == '&') {
                const size_t semi = plain.find(';', i);
                const size_t len = (semi == std::string::npos) ? 0 : semi - i - 1;
                if (len >= 2 && len <= 10) {
                    const std::string ent = plain.substr(i + 1, len);
                    bool consumed = false;
                    if (ent == "amp")      { out += '&';  consumed = true; }
                    else if (ent == "lt")  { out += '<';  consumed = true; }
                    else if (ent == "gt")  { out += '>';  consumed = true; }
                    else if (ent == "quot"){ out += '"';  consumed = true; }
                    else if (ent == "apos"){ out += '\''; consumed = true; }
                    else if (ent[0] == '#') {
                        long cp = -1;
                        if (ent.size() > 2 && (ent[1] == 'x' || ent[1] == 'X'))
                            cp = std::strtol(ent.c_str() + 2, nullptr, 16);
                        else
                            cp = std::strtol(ent.c_str() + 1, nullptr, 10);
                        // 拒绝控制字符/代理区/越界码点，UTF-8 编码输出
                        if (cp >= 0x20 && cp < 0x110000 &&
                            !(cp >= 0xD800 && cp <= 0xDFFF)) {
                            if (cp < 0x80) {
                                out += static_cast<char>(cp);
                            } else if (cp < 0x800) {
                                out += static_cast<char>(0xC0 | (cp >> 6));
                                out += static_cast<char>(0x80 | (cp & 0x3F));
                            } else if (cp < 0x10000) {
                                out += static_cast<char>(0xE0 | (cp >> 12));
                                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                                out += static_cast<char>(0x80 | (cp & 0x3F));
                            } else {
                                out += static_cast<char>(0xF0 | (cp >> 18));
                                out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                                out += static_cast<char>(0x80 | (cp & 0x3F));
                            }
                            consumed = true;
                        }
                    }
                    if (consumed) { i = semi + 1; continue; }
                }
            }
            out += plain[i++];
        }
        plain.swap(out);
    }

    return plain;   // "I: The Meadow"
}



EPUBBook::~EPUBBook() {
    mz_zip_reader_end(&zip);
    if (m_zip_file) { std::fclose(m_zip_file); m_zip_file = nullptr; }   // init_cfile 通道：FILE* 归本类管理

    //for (const auto& path : g_tempFontFiles)
    //{
    //    RemoveFontResourceExW(path.c_str(), FR_PRIVATE, 0);
    //    DeleteFileW(path.c_str());
    //}
    //g_tempFontFiles.clear();
}

void EPUBBook::clear()
{
    {
        // 与 read_zip 互斥：worker 可能在解压途中，先等锁再关句柄
        std::lock_guard<std::mutex> lk(m_zipMtx);
        mz_zip_reader_end(&zip);
        if (m_zip_file) { std::fclose(m_zip_file); m_zip_file = nullptr; }   // init_cfile 通道：FILE* 归本类管理
        m_cache.clear();
        m_lru.clear();
        m_cache_bytes = 0;
        m_gate.reset();
        m_total_words = 0;
        m_words_computed = false;
        m_current_html_path = "";
    }
    m_chapter_name_cache.clear();
    m_chapter_cache_built = false;

    m_ocf_pkg = {};
    m_fxlW = 0.0f;
    m_fxlH = 0.0f;
    m_spine_dangling = 0;

    m_current_book_path = "";
    m_error.clear();
    m_errorKind = LoadErrorKind::None;
}

std::string EPUBBook::get_chapter_name_by_id(int spine_id)
{
    build_chapter_name_cache();

    // 从给定 spine_id 开始，依次递减查找最近的目录标签
    for (int id = spine_id; id >= 0; --id)
    {
        if (id >= static_cast<int>(m_ocf_pkg.spine.size()))
            continue;

        const std::string& href = m_ocf_pkg.spine[id].href;
        if (href.empty())
            continue;

        // 去掉锚点后查表（O(1)）
        size_t pos = href.find('#');
        std::string key = (pos != std::string::npos) ? href.substr(0, pos) : href;
        auto it = m_chapter_name_cache.find(key);
        if (it != m_chapter_name_cache.end())
            return it->second;
    }

    // 遍历到 id=0 仍未找到
    return "";
}

void EPUBBook::build_chapter_name_cache() const
{
    if (m_chapter_cache_built) return;
    m_chapter_name_cache.clear();
    for (const auto& nav : m_ocf_pkg.toc)
    {
        size_t pos = nav.href.find('#');
        std::string key = (pos != std::string::npos) ? nav.href.substr(0, pos) : nav.href;
        if (key.empty()) continue;
        // 同一文件保留第一个（最靠前的）标签，与原逻辑一致
        m_chapter_name_cache.emplace(std::move(key), nav.label);
    }
    m_chapter_cache_built = true;
}

std::string EPUBBook::get_title()
{
    auto titIt = m_ocf_pkg.meta.find("dc:title");
    return titIt != m_ocf_pkg.meta.end() ? titIt->second : "";
}

std::string EPUBBook::get_author()
{
    auto titIt = m_ocf_pkg.meta.find("dc:creator");
    return titIt != m_ocf_pkg.meta.end() ? titIt->second : "";
}

std::string EPUBBook::get_version()
{
    return m_ocf_pkg.version;
}

BookFormatInfo EPUBBook::format_info() const
{
    BookFormatInfo info;
    info.format_name = "EPUB";
    // 空态防护：未成功 load / 已 clear 的实例 m_ocf_pkg 为空，继续走下面的特征
    // 判定无意义（且有跨 DLL 误用风险）。直接返回安全空信息，不重解析、不重开 zip。
    if (m_current_book_path.empty() || m_ocf_pkg.rootfile.empty() || m_ocf_pkg.spine.empty())
        return info;
    // OPF @version（parse_opf 已解析）："3.0" -> "v3"，"2.0" -> "v2"。
    if (!m_ocf_pkg.version.empty()) {
        const std::string major = m_ocf_pkg.version.substr(0, m_ocf_pkg.version.find('.'));
        if (!major.empty()) info.format_version = "v" + major;
    }
    // 能力判定取自 OCF 解析结果/manifest，与 has_script/has_font/has_css 同口径。
    if (!m_ocf_pkg.spine.empty()) info.features.push_back(bookfmt::kTextLayer);
    if (is_fxl()) info.features.push_back(bookfmt::kFixedLayout);
    else info.features.push_back(bookfmt::kReflow);
    if (is_rtl_spine()) info.features.push_back(bookfmt::kRtl);
    if (!m_ocf_pkg.toc.empty()) {
        info.features.push_back(bookfmt::kOutline);
        bool deep = false;
        for (const auto& n : m_ocf_pkg.toc) if (n.order > 0) { deep = true; break; }
        if (deep) info.features.push_back(bookfmt::kTocHierarchy);
    }
    if (!m_ocf_pkg.meta.empty()) info.features.push_back(bookfmt::kMetadata);
    if (m_ocf_pkg.meta.count("cover")) info.features.push_back(bookfmt::kCover);
    if (!m_encrypted.empty()) info.features.push_back(bookfmt::kEncryption);
    bool has_js = false, has_css = false, has_font = false, cover_prop = false;
    for (const auto& m : m_ocf_pkg.manifest) {
        if (((m.href).size() >= 3 && (m.href).compare((m.href).size() - 3, 3, ".js") == 0)) has_js = true;
        if (((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".css") == 0)) has_css = true;
        if (((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".ttf") == 0) || ((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".otf") == 0) ||
            ((m.href).size() >= 5 && (m.href).compare((m.href).size() - 5, 5, ".woff") == 0) || ((m.href).size() >= 6 && (m.href).compare((m.href).size() - 6, 6, ".woff2") == 0)) has_font = true;
        if (m.properties.find("cover-image") != std::string::npos) cover_prop = true;
    }
    if (has_js) info.features.push_back(bookfmt::kScript);
    if (has_css) info.features.push_back(bookfmt::kCss);
    if (has_font) info.features.push_back(bookfmt::kFont);
    if (cover_prop) info.features.push_back(bookfmt::kCover);
    info.raw_info["opf_version"] = m_ocf_pkg.version;
    info.raw_info["spine_count"] = std::to_string(m_ocf_pkg.spine.size());
    info.raw_info["manifest_count"] = std::to_string(m_ocf_pkg.manifest.size());
    info.raw_info["toc_count"] = std::to_string(m_ocf_pkg.toc.size());
    info.raw_info["encrypted_entries"] = std::to_string(m_encrypted.size());
    info.raw_info["page_progression"] = m_ocf_pkg.progression.empty()
        ? "ltr" : m_ocf_pkg.progression;
    auto layout = m_ocf_pkg.meta.find("rendition:layout");
    if (layout != m_ocf_pkg.meta.end()) info.raw_info["rendition_layout"] = layout->second;
    return info;
}

std::vector<OCFRef>& EPUBBook::get_spine()
{
    return m_ocf_pkg.spine;
}

OCFPackage& EPUBBook::get_ocf_package()
{
    return m_ocf_pkg;
}

size_t EPUBBook::get_total_words()
{
    // 按需惰性统计（2026-12-01 按需加载改造）：load() 热路径不再逐章解压全书，
    // 首次查询时统计并缓存。热点是 Gumbo 解析（实测 61 章 ~380ms），故分两段：
    //   1) 逐章持 zip 锁抽取正文（zip 访问必须串行，复用 get_string_locked）；
    //      逐章放锁让 UI 章节解压可穿插，避免字数统计长占 zip 锁拖慢翻页；
    //   2) 锁外多线程计数（HtmlWordCounter 无共享状态），结果与串行完全一致。
    // 本函数允许在后台线程与 UI 调用方共享同一 Book 实例并发执行。
    const size_t n = m_ocf_pkg.spine.size();
    {
        std::lock_guard<std::mutex> lk(m_zipMtx);
        if (m_words_computed) return m_total_words;
    }

    std::vector<std::string> chapters(n);
    for (size_t i = 0; i < n; ++i) {
        std::lock_guard<std::mutex> lk(m_zipMtx);
        if (m_words_computed) return m_total_words;   // 并发调用已先完成
        chapters[i] = get_string_locked(m_ocf_pkg.spine[i].href);
    }

    std::vector<size_t> counts(n, 0);
    size_t workers = std::thread::hardware_concurrency();
    workers = std::min<size_t>(std::max<size_t>(workers, 1), 4);
    workers = std::min(workers, n);
    if (workers <= 1) {
        for (size_t i = 0; i < n; ++i)
            counts[i] = HtmlWordCounter::count_words(chapters[i]);
    } else {
        std::atomic<size_t> next{0};
        auto run = [&] {
            for (size_t i = next++; i < n; i = next++)
                counts[i] = HtmlWordCounter::count_words(chapters[i]);
        };
        std::vector<std::thread> pool;
        pool.reserve(workers);
        for (size_t w = 0; w < workers; ++w) pool.emplace_back(run);
        for (auto& t : pool) t.join();
    }

    size_t total = 0;
    for (size_t c : counts) total += c;
    std::lock_guard<std::mutex> lk(m_zipMtx);
    if (!m_words_computed) {
        m_total_words = total;
        m_words_computed = true;
    }
    return m_total_words;
}

// 廉价尺寸：只查 zip 中央目录的未压缩大小，不解压。SVG spine 项按 get_string
// 的包壳口径给极小值（真实正文是 <img> 壳，不是 SVG 源大小）。
std::vector<uint32_t> EPUBBook::get_chapter_text_sizes()
{
    std::lock_guard<std::mutex> lk(m_zipMtx);
    std::vector<uint32_t> out(m_ocf_pkg.spine.size(), 0);
    if (out.empty()) return out;

    std::set<std::string> svg_hrefs;
    for (const auto& item : m_ocf_pkg.manifest) {
        if (item.media_type != "image/svg+xml") continue;
        svg_hrefs.insert(fs_path_to_u8(fs_path_from_u8(item.href).lexically_normal()));
    }

    for (size_t i = 0; i < out.size(); ++i) {
        const std::string norm =
            fs_path_to_u8(fs_path_from_u8(m_ocf_pkg.spine[i].href).lexically_normal());
        if (svg_hrefs.count(norm) > 0) {
            out[i] = 256;
            continue;
        }
        const int fi = mz_zip_reader_locate_file(&zip, norm.c_str(), nullptr, 0);
        mz_zip_archive_file_stat st;
        if (fi < 0 || !mz_zip_reader_file_stat(&zip, fi, &st)) continue;
        // 原始 HTML 字节 → html_to_plain 同域估算（标签约占两成）。
        const uint64_t est = st.m_uncomp_size * 4 / 5;
        out[i] = static_cast<uint32_t>(std::min<uint64_t>(est, 0xFFFFFFFFu));
    }
    return out;
}


bool EPUBBook::has_script()
{
    for (auto& m:m_ocf_pkg.manifest)
    {
        if (((m.href).size() >= 3 && (m.href).compare((m.href).size() - 3, 3, ".js") == 0)) { return true; }
    }
    return false;
}

bool EPUBBook::has_font()
{
    for (auto& m : m_ocf_pkg.manifest)
    {
        if (((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".ttf") == 0) || 
            ((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".otf") == 0) ||
            ((m.href).size() >= 5 && (m.href).compare((m.href).size() - 5, 5, ".woff") == 0) ||
            ((m.href).size() >= 6 && (m.href).compare((m.href).size() - 6, 6, ".woff2") == 0)) { return true; }
    }
    return false;
}

bool EPUBBook::has_css()
{
    for (auto& m : m_ocf_pkg.manifest)
    {
        if (((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".css") == 0)) { return true; }
    }
    return false;
}




std::vector<uint8_t> EPUBBook::get_binary(std::string base_url, std::string url)
{
    if (url.empty()) return {};
    std::string u = url_decode(url);
    if (zip_is_external_url(u)) return {};
    zip_strip_fragment_query(u);
    if (u.empty()) return {};

    // base 既可能是文件也可能是目录（无扩展名文件 / 带点的目录名），两种解释依次尝试。
    const bool as_file = zip_base_is_file(base_url);
    auto data = read_zip(zip_join_path(base_url, u, as_file));
    if (!data && !base_url.empty()) data = read_zip(zip_join_path(base_url, u, !as_file));
    if (!data) return {};
    return *data;
}

// F3 封面提取：OPF meta[name=cover]（EPUB2 惯例）→ EPUB3 properties 含
// cover-image → manifest 内 id/href 名含 cover 的图片，三级回退。
// href 在 parse_opf 已解析为 zip 内绝对路径，直接 read_zip 取原始字节。
std::vector<uint8_t> EPUBBook::get_cover()
{
    std::string cover_href;
    auto cid = m_ocf_pkg.meta.find("cover");
    if (cid != m_ocf_pkg.meta.end() && !cid->second.empty()) {
        for (const auto& it : m_ocf_pkg.manifest)
            if (it.id == cid->second) { cover_href = it.href; break; }
    }
    if (cover_href.empty()) {
        for (const auto& it : m_ocf_pkg.manifest)
            if (it.properties.find("cover-image") != std::string::npos) {
                cover_href = it.href; break;
            }
    }
    if (cover_href.empty()) {
        for (const auto& it : m_ocf_pkg.manifest)
            if (it.media_type.rfind("image/", 0) == 0 &&
                (it.id.find("cover") != std::string::npos ||
                 it.href.find("cover") != std::string::npos)) {
                cover_href = it.href; break;
            }
    }
    if (cover_href.empty()) return {};
    return get_binary("", cover_href);
}

//bool EPUBBook::is_toc_item(int spine_id)
//{
//    if (spine_id < 0 || spine_id >= m_ocf_pkg.spine.size()) { return false; }
//    for (auto& it : m_ocf_pkg.toc)
//    {
//        if (it.href == m_ocf_pkg.spine[spine_id].href)
//        {
//            return true;
//        }
//    }
//    return false;
//}


std::shared_ptr<const std::vector<uint8_t>> EPUBBook::read_zip(std::string file_name) {
    // 与 clear/load 同一把锁；内部无锁版本供已持锁的 load 路径使用
    std::lock_guard<std::mutex> lk(m_zipMtx);
    return read_zip_locked(file_name);
}

// 调用方须已持有 m_zipMtx（miniz 的 locate/extract 有内部可变状态，
// 缓存表同锁保护；load 全程持锁时经本函数避免重入死锁）。
std::shared_ptr<const std::vector<uint8_t>> EPUBBook::read_zip_locked(const std::string& file_name) {
    // 单条目解压上限 128MB，缓存总量上限 96MB（防御恶意构造的 zip 炸弹）
    constexpr size_t MAX_ENTRY_SIZE = 128ull * 1024 * 1024;
    constexpr size_t MAX_CACHE_BYTES = 96ull * 1024 * 1024;

    if (file_name.empty()) return nullptr;

    // LRU 命中：移到队首，返回缓存内指针（零拷贝）。
    // shared_ptr 须持锁拷贝，防止条目被并发淘汰时读到悬垂节点；
    // 返回后锁已释放，shared_ptr 延长数据生命周期，锁外使用安全。
    {
        auto it = m_cache.find(file_name);
        if (it != m_cache.end()) {
            m_lru.splice(m_lru.begin(), m_lru, it->second.lru);
            return it->second.data;
        }
    }

    // 先检查声明的解压尺寸，再决定是否解压
    int file_index = mz_zip_reader_locate_file(
        const_cast<mz_zip_archive*>(&zip), file_name.c_str(), nullptr, 0);
    if (file_index < 0) { return nullptr; }

    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(const_cast<mz_zip_archive*>(&zip),
        static_cast<mz_uint>(file_index), &stat)) {
        return nullptr;
    }
    if (stat.m_uncomp_size > MAX_ENTRY_SIZE) { return nullptr; }

    // F5 跨条目累计闸门（调和口径）：单条目上限 + 累计解压字节/压缩比兜底。
    // 仅在解压取条目路径生效；跳闸后拒绝后续条目解压，但不影响 load() 打开大书，
    // 已入 LRU 缓存的条目仍可命中读取。
    if (!m_gate.allow(static_cast<uint64_t>(stat.m_comp_size),
                      static_cast<uint64_t>(stat.m_uncomp_size))) {
        return nullptr;
    }

    size_t uncomp_size = 0;
    void* p = mz_zip_reader_extract_file_to_heap(
        const_cast<mz_zip_archive*>(&zip),
        file_name.c_str(),
        &uncomp_size, 0);

    if (p && uncomp_size != static_cast<size_t>(stat.m_uncomp_size)) {
        // 声明的解压尺寸与实际输出不一致：拒绝入缓存与累计（防畸形中央目录）。
        mz_free(p);
        p = nullptr;
    }
    if (p) {
        auto mf = std::make_shared<std::vector<uint8_t>>(
            static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + uncomp_size);
        mz_free(p);
        m_gate.commit(static_cast<uint64_t>(stat.m_comp_size),
                     static_cast<uint64_t>(uncomp_size));

        // F1 混淆字体解密：命中加密表且为字体混淆算法时，按规格 XOR 还原
        // （入缓存前解密，缓存内始终是明文）。密钥形态按字体魔数自选：
        // 真实书籍（Adobe InDesign 系）用的是 hex 解码后的 uuid 字节。
        {
            auto encIt = m_encrypted.find(file_name);
            if (encIt != m_encrypted.end() && !m_obf_keys.empty() && !mf->empty()) {
                const std::string& alg = encIt->second;
                const bool is_idpf = alg.find("idpf.org/2008/embedding") != std::string::npos;
                const bool is_adobe = alg.find("ns.adobe.com/pdf/enc#RC") != std::string::npos;
                const size_t N = is_idpf ? 1040 : (is_adobe ? 1024 : 0);
                if (N > 0) {
                    for (const auto& K : m_obf_keys) {
                        if (K.empty()) continue;
                        std::vector<uint8_t> probe(mf->begin(), mf->end());
                        obf::deobfuscate(probe, K, is_idpf);
                        if (obf::looks_font(probe)) {
                            mf->swap(probe);
                            break;
                        }
                    }
                }
            }
        }

        // LRU 淘汰与入表全程持锁；双检避免并发解压同一文件时重复入表、
        // 导致 m_cache_bytes 虚增与 m_lru 迭代器失效
        if (m_cache.find(file_name) == m_cache.end()) {
            // LRU 淘汰：超出总量上限时从队尾（最久未使用）移除
            while (m_cache_bytes + mf->size() > MAX_CACHE_BYTES && !m_lru.empty()) {
                auto vit = m_cache.find(m_lru.back());
                m_cache_bytes -= vit->second.data->size();
                m_cache.erase(vit);
                m_lru.pop_back();
            }
            if (mf->size() <= MAX_CACHE_BYTES) {
                m_cache_bytes += mf->size();
                m_lru.push_front(file_name);
                m_cache.emplace(file_name, CacheEntry{ mf, m_lru.begin() });
            }
        }
        return mf;
    }
    // P2-b：CRC 校验失败/解压失败的图片条目降级为占位图（样本 images/00206.jpeg
    // 坏图），避免图片位空白；非图片条目维持原返回（load 判定不变）。不入缓存、
    // 不计量解压闸门，纯静态字节，零额外开销。
    if (is_image_entry(file_name)) return broken_image_placeholder();
    return nullptr;
}

std::string EPUBBook::get_string(const std::string& path)
{
    std::lock_guard<std::mutex> lk(m_zipMtx);
    return get_string_locked(path);
}

std::string EPUBBook::content_base(const std::string& path)
{
    const std::string norm = fs_path_to_u8(fs_path_from_u8(path).lexically_normal());
    return fs_path_to_u8(fs_path_from_u8(norm).parent_path());
}

ChapterContent EPUBBook::get_content(const std::string& path)
{
    ChapterContent c;
    c.base_dir = content_base(path);
    std::lock_guard<std::mutex> lk(m_zipMtx);
    c.html = get_string_locked(path);
    return c;
}

// 调用方须已持有 m_zipMtx
// 严格 UTF-8 校验（含 overlong/代理区/超 U+10FFFF 拒绝）：识别"声明 utf-8 实为 GBK"
// 的错编码 XHTML（东周列国志类），非法则按 CP936 转码，避免 litehtml 按 UTF-8 解 GBK
// 中文得到替换符/空白。
static bool epub_strict_valid_utf8(const char* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { ++i; continue; }
        int len;
        if ((c & 0xE0) == 0xC0) { len = 2; if (c < 0xC2) return false; }
        else if ((c & 0xF0) == 0xE0) { len = 3; }
        else if ((c & 0xF8) == 0xF0) { len = 4; if (c > 0xF4) return false; }
        else return false;
        if (i + len > n) return false;
        for (int k = 1; k < len; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        if (len == 3) {
            unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            if (c == 0xE0 && b1 < 0xA0) return false;
            if (c == 0xED && b1 >= 0xA0) return false;
        } else if (len == 4) {
            unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            if (c == 0xF0 && b1 < 0x90) return false;
            if (c == 0xF4 && b1 >= 0x90) return false;
        }
        i += len;
    }
    return true;
}

std::string EPUBBook::get_string_locked(const std::string& path)
{
    // 词法归一化（不做 URL 解码，spine href 在解析期已解码）；
    // 宽字符域归一化（audit B-03），避免 fs::path 窄构造按 ANSI 解码损毁中文内部路径
    std::string norm = fs_path_to_u8(fs_path_from_u8(path).lexically_normal());

    // F5：SVG spine 项包壳为 XHTML（img 引用原始资源），复用 lunasvg 图片链路；
    // 不把 SVG 文本当 XHTML 喂给 litehtml（此前渲染为空白）
    for (const auto& item : m_ocf_pkg.manifest) {
        // 先按 media_type 过滤再做路径归一化：原实现对每章遍历整张 manifest 并
        // 为每一项做两次宽字符转换（加载复杂度 O(spine × manifest)），而绝大多数
        // 资源根本不是 SVG。短路后转换次数降为 O(#SVG 项)，行为完全不变。
        if (item.media_type != "image/svg+xml") continue;
        const std::string itemNorm =
            fs_path_to_u8(fs_path_from_u8(item.href).lexically_normal());
        if (itemNorm != norm) continue;
        {
            std::lock_guard<std::mutex> lk(s_lruMtx);
            m_current_html_path = norm;   // 图片相对路径按 SVG 所在目录解析
        }
        // img src 取文件名：current_dir = norm 的父目录，拼接后即回到 norm
        const size_t pos = norm.find_last_of('/');
        const std::string fname = (pos == std::string::npos) ? norm : norm.substr(pos + 1);
        std::string encoded;
        encoded.reserve(fname.size());
        for (char c : fname) {
            if (c == '"') encoded += "%22";
            else encoded += c;
        }
        return "<!DOCTYPE html><html><head></head><body style=\"text-align:center\">"
               "<img src=\"" + encoded + "\"/></body></html>";
    }

    auto mf = read_zip_locked(norm);
    if (!mf || mf->empty()) return {};
    {
        std::lock_guard<std::mutex> lk(s_lruMtx);
        m_current_html_path = norm;
    }
    std::string html(reinterpret_cast<const char*>(mf->data()), mf->size());
    // 错编码兜底：声明 utf-8 但字节非合法 UTF-8（多为 GBK 误标）→ CP936 转 UTF-8。
    if (!epub_strict_valid_utf8(html.data(), html.size())) {
        std::string conv = plat::codepage_to_utf8(936, html.data(), html.size());
        if (!conv.empty()) return conv;
    }
    return html;
}

bool EPUBBook::load(const std::string& epub_path)
{
    // SR_DEBUG=1 时留痕（常驻排障通道，见 DebugLog.h）
    sr_dbg("[EPUB load] enter: " + epub_path);

    clear();                           // 0. 清理上一本书的缓存与解析结果（内部自行加锁）

    // 1. 全程持 zip 锁：初始化、OCF/OPF/TOC 解析、字数统计期间 zip 句柄独占，
    //    避免与 UI/worker 线程的 read_zip 并发（load 内部统一走 *_locked 版本）。
    std::lock_guard<std::mutex> zipLk(m_zipMtx);
    mz_zip_reader_end(&zip);           // 先关闭旧 zip
    if (m_zip_file) { std::fclose(m_zip_file); m_zip_file = nullptr; }
    memset(&zip, 0, sizeof(zip));

    // os_path/fopen_utf8 边界（audit：窄字符文件 API 按 ANSI 解释，中文路径打不开）。
    // vcpkg miniz 无 mz_zip_reader_init_file_w：fopen_utf8 + init_cfile 通道
    // （Win=_wfopen_s 宽路径，POSIX=fopen 字节透传），FILE* 归本类管理，clear/析构时 fclose。
    m_zip_file = bookutil::fopen_utf8(epub_path, "rb");
    long long fsz = -1;
    if (m_zip_file) {
        bookutil::fseek64(m_zip_file, 0, SEEK_END);
        fsz = bookutil::ftell64(m_zip_file);
        bookutil::fseek64(m_zip_file, 0, SEEK_SET);
    }
    if (!m_zip_file || fsz <= 0 ||
        !mz_zip_reader_init_cfile(&zip, m_zip_file,
            static_cast<mz_uint64>(fsz), 0)) {
        if (m_zip_file) { std::fclose(m_zip_file); m_zip_file = nullptr; }   // 打开失败也释放句柄
        const int zerr = mz_zip_get_last_error(&zip);
        m_error = "zip init failed (fsz=" + std::to_string(fsz) +
                  ", miniz_err=" + std::to_string(zerr) + ")";
        m_errorKind = !m_zip_file && fsz < 0 ? LoadErrorKind::NotFound
                                             : LoadErrorKind::Corrupt;
        sr_dbg("[EPUB load] zip init FAILED (fopen fsz=" + std::to_string(fsz) + ")");
        //mz_zip_error err = mz_zip_get_last_error(&zip);
        //std::string err_msg;

        //switch (err) {
        //case MZ_ZIP_NO_ERROR: err_msg = "无错误"; break;
        //case MZ_ZIP_UNDEFINED_ERROR: err_msg = "未定义错误"; break;
        //case MZ_ZIP_TOO_MANY_FILES: err_msg = "文件太多"; break;
        //case MZ_ZIP_FILE_TOO_LARGE: err_msg = "文件太大"; break;
        //case MZ_ZIP_UNSUPPORTED_METHOD: err_msg = "不支持的压缩方法"; break;
        //case MZ_ZIP_UNSUPPORTED_ENCRYPTION: err_msg = "不支持的加密"; break;
        //case MZ_ZIP_UNSUPPORTED_FEATURE: err_msg = "不支持的功能"; break;
        //case MZ_ZIP_FAILED_FINDING_CENTRAL_DIR: err_msg = "找不到中央目录"; break;
        //case MZ_ZIP_NOT_AN_ARCHIVE: err_msg = "不是ZIP文件"; break;
        //case MZ_ZIP_INVALID_HEADER_OR_CORRUPTED: err_msg = "无效头或文件损坏"; break;
        //case MZ_ZIP_UNSUPPORTED_MULTIDISK: err_msg = "不支持多磁盘归档"; break;
        //case MZ_ZIP_DECOMPRESSION_FAILED: err_msg = "解压失败"; break;
        //case MZ_ZIP_COMPRESSION_FAILED: err_msg = "压缩失败"; break;
        //case MZ_ZIP_UNEXPECTED_DECOMPRESSED_SIZE: err_msg = "解压大小不符"; break;
        //case MZ_ZIP_CRC_CHECK_FAILED: err_msg = "CRC校验失败"; break;
        //case MZ_ZIP_UNSUPPORTED_CDIR_SIZE: err_msg = "不支持的中央目录大小"; break;
        //case MZ_ZIP_ALLOC_FAILED: err_msg = "内存分配失败"; break;
        //case MZ_ZIP_FILE_OPEN_FAILED: err_msg = "文件打开失败"; break;
        //case MZ_ZIP_FILE_CREATE_FAILED: err_msg = "文件创建失败"; break;
        //case MZ_ZIP_FILE_WRITE_FAILED: err_msg = "文件写入失败"; break;
        //case MZ_ZIP_FILE_READ_FAILED: err_msg = "文件读取失败"; break;
        //case MZ_ZIP_FILE_CLOSE_FAILED: err_msg = "文件关闭失败"; break;
        //case MZ_ZIP_FILE_SEEK_FAILED: err_msg = "文件寻址失败"; break;
        //case MZ_ZIP_FILE_STAT_FAILED: err_msg = "文件状态获取失败"; break;
        //case MZ_ZIP_INVALID_PARAMETER: err_msg = "无效参数"; break;
        //case MZ_ZIP_INVALID_FILENAME: err_msg = "无效文件名"; break;
        //case MZ_ZIP_BUF_TOO_SMALL: err_msg = "缓冲区太小"; break;
        //case MZ_ZIP_INTERNAL_ERROR: err_msg = "内部错误"; break;
        //case MZ_ZIP_FILE_NOT_FOUND: err_msg = "文件未找到"; break;
        //case MZ_ZIP_ARCHIVE_TOO_LARGE: err_msg = "归档文件太大"; break;
        //case MZ_ZIP_VALIDATION_FAILED: err_msg = "验证失败"; break;
        //case MZ_ZIP_WRITE_CALLBACK_FAILED: err_msg = "写入回调失败"; break;
        //default: err_msg = "未知错误";
        //}

        //std::string txt = "[EPUBBook] zip 打开失败: 错误码 " + std::to_string(err) +
        //    " (" + err_msg + "), 文件: " + epub_path + "\n";
        //OutputDebugStringA(txt.c_str());

        return false;
    }

    // 内部统一 UTF-8 保存（get_book_path 消费方按 CP_UTF8 解码）
    m_current_book_path = epub_path;
    parse_ocf();
    parse_opf();
    parse_encryption();   // F1：混淆字体解密准备（需在 parse_opf 之后取 dc:identifier）
    // 标准 DRM：OPF/container 明文，仅正文条目密文。此前会"成功"打开并把密文
    // 交给排版器（整本乱码/空白）；此处明确拒绝，文案可操作。
    if (m_content_encrypted) {
        m_error = "此 EPUB 含内容加密（DRM，如 Adobe/掌阅），阅读器无法解密打开";
        m_errorKind = LoadErrorKind::Encrypted;
        sr_dbg("[EPUB load] reject: content encryption declared");
        return false;
    }
    parse_toc();
    sr_dbg("[EPUB load] parsed: rootfile='" + m_ocf_pkg.rootfile + "' spine=" +
          std::to_string(m_ocf_pkg.spine.size()));

    // 无法定位 OPF 或 spine 为空的文件不是可阅读的 EPUB
    if (m_ocf_pkg.rootfile.empty() || m_ocf_pkg.spine.empty()) {
        // 根因细分：container.xml 存在但解压出来不是合法 XML → 多为平台加密/
        // 混淆书（实测掌阅 zhangyue-expansion 语料：OPF/图片/container 全是密文）。
        // 给用户可操作的文案，而不是裸 reject 元数据；标准 encryption.xml 声明
        // 的书（DRM/字体混淆）也在 META-INF 下可探测。
        if (m_ocf_pkg.rootfile.empty()) {
            bool container_garbage = false;
            const auto c = read_zip_locked("META-INF/container.xml");
            if (c && !c->empty()) {
                const std::string cxml(c->begin(), c->end());
                tinyxml2::XMLDocument probe;
                container_garbage =
                    (probe.Parse(cxml.c_str(), cxml.size()) != tinyxml2::XML_SUCCESS);
            }
            const auto enc = read_zip_locked("META-INF/encryption.xml");
            const bool enc_declared = (enc != nullptr && !enc->empty());
            if (container_garbage || enc_declared) {
                m_error = "此 EPUB 内容已加密（可能来自掌阅等平台的加密书），"
                          "阅读器无法解密打开";
                m_errorKind = LoadErrorKind::Encrypted;
                sr_dbg("[EPUB load] reject: encrypted/garbled container");
                return false;
            }
        }
        // C-05：spine 条目全部悬空（idref 未命中 manifest）时给出可读的损坏判定，
        // 而不是让上层拿到一本"成功打开但没有可读章节"的书。
        if (!m_ocf_pkg.rootfile.empty() && m_spine_dangling > 0) {
            m_error = "EPUB spine 中有 " + std::to_string(m_spine_dangling) +
                      " 个条目引用不存在的 manifest id（包文档损坏）";
            m_errorKind = LoadErrorKind::Corrupt;
            sr_dbg("[EPUB load] reject: dangling spine idrefs=" +
                   std::to_string(m_spine_dangling));
            return false;
        }
        m_error = "reject: rootfile='" + m_ocf_pkg.rootfile +
                  "' spine=" + std::to_string(m_ocf_pkg.spine.size()) +
                  " manifest=" + std::to_string(m_ocf_pkg.manifest.size());
        m_errorKind = LoadErrorKind::Corrupt;
        sr_dbg("[EPUB load] reject: rootfile/spine empty");
        return false;
    }
    m_error.clear();
    m_errorKind = LoadErrorKind::None;

    // B2：章节名缓存 load 期一次建好，之后只读（避免搜索/UI 并发惰性写）。
    build_chapter_name_cache();

    // 按需加载改造：字数统计移出 load() 打开热路径（原实现在此逐章解压全书，
    // 大书首屏被拖慢）。改为首次 get_total_words() 时惰性增量统计（见该函数）。
    m_total_words = 0;
    m_words_computed = false;

    sr_dbg("[EPUB load] OK spine=" + std::to_string(m_ocf_pkg.spine.size()));
    return true;
}
std::string EPUBBook::get_current_dir()
{
    std::lock_guard<std::mutex> lk(s_lruMtx);
    // 宽字符域取父目录（audit B-03），同 resolve_path
    return fs_path_to_u8(fs_path_from_u8(m_current_html_path).parent_path());
}


//std::string EPUBBook::url_decode(const std::string& in)
//{
//    char out[2048];
//    DWORD len = 2048;
//    if (SUCCEEDED(UrlCanonicalizeA(in.c_str(), out, &len, URL_UNESCAPE)))
//        return std::string(out, len);
//    return in;
//}

std::string EPUBBook::url_decode(const std::string& in) {
    std::string result;
    result.reserve(in.size());

    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            // 快速十六进制转换
            auto hexToChar = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                return -1; // 无效字符
            };

            int high = hexToChar(in[i + 1]);
            int low = hexToChar(in[i + 2]);

            if (high != -1 && low != -1) {
                result += static_cast<char>((high << 4) | low);
                i += 2;
                continue;
            }
        }
        // 注意：EPUB 内部路径中的 '+' 是合法文件名字符，不做表单式解码

        result += in[i];
    }

    return result;
}
std::string EPUBBook::resolve_path(std::string base_url, std::string href)
{
    if (href.empty()) return {};
    std::string url = url_decode(href);

    // 外部协议原样透传，不参与包内路径拼接。
    if (zip_is_external_url(url)) return url;

    zip_strip_fragment_query(url);
    if (url.empty()) return {};

    // base_url 通常是当前章节文档 URL（文件），相对 href 须相对其所在目录解析；
    // 调用方也可能直接传目录基址（如 NCX/nav 所在目录，无扩展名、无尾斜杠），
    // 此时不能取父目录。按"末段是否含 '.'"区分文档文件 vs 目录。
    return zip_join_path(base_url, url, zip_base_is_file(base_url));
}
std::string EPUBBook::get_book_path()
{
    return m_current_book_path;
}

// -------------- 实现（直接粘到 EPUBBook 末尾即可） --------------
void EPUBBook::parse_ocf() {
    m_ocf_pkg = {};  // 清空
    auto container = read_zip_locked("META-INF/container.xml");
    if (!container || container->empty()) return;

    tinyxml2::XMLDocument doc;
    if (doc.Parse((char*)container->data(), container->size()) != tinyxml2::XML_SUCCESS) return;

    // P0-1：container/rootfile 也可能带命名空间前缀，统一走「精确→局部名」回退。
    auto* container_el = doc_first_child(doc, "container");
    auto* rootfiles_el = first_child(container_el, "rootfiles");
    auto* rootfile_el = first_child(rootfiles_el, "rootfile");
    if (!rootfile_el || !rootfile_el->Attribute("full-path")) return;

    m_ocf_pkg.rootfile = rootfile_el->Attribute("full-path");
    m_ocf_pkg.opf_dir = m_ocf_pkg.rootfile.substr(0, m_ocf_pkg.rootfile.find_last_of('/') + 1);

}

// ---------------- F1：EPUB3 混淆字体解密 ----------------
// 规格：META-INF/encryption.xml 声明 <encryptionProperty>；字体混淆两种算法
//   IDPF : http://www.idpf.org/2008/embedding   —— 前 1040 字节，密钥自"最后一个字节"起循环
//   Adobe: http://ns.adobe.com/pdf/enc#RC       —— 前 1024 字节，密钥顺序循环
// 密钥 = publication identifier（package@unique-identifier 指向的 dc:identifier 文本，去空白）
void EPUBBook::parse_encryption() {
    m_encrypted.clear();
    m_obf_keys.clear();
    m_content_encrypted = false;

    auto enc = read_zip_locked("META-INF/encryption.xml");
    if (!enc || enc->empty()) return;

    tinyxml2::XMLDocument doc;
    if (doc.Parse((const char*)enc->data(), enc->size()) != tinyxml2::XML_SUCCESS) {
        sr_dbg("[EPUB enc] XML parse failed");
        return;
    }

    // 命名空间前缀不固定（enc:/encryption:），且规范元素名是驼峰
    // EncryptedData / CipherReference——旧实现按小写 encryptedData 精确比较，
    // 标准 encryption.xml 一条都匹配不到（字体混淆与 DRM 声明全部被静默忽略）。
    // 统一走"局部名 + ASCII 忽略大小写"。
    auto ilower = [](const char* s) {
        std::string out;
        if (!s) return out;
        for (const char* p = s; *p; ++p)
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
        return out;
    };
    std::vector<std::string> enc_content_uris;   // 非字体算法的加密目标（待判是否正文）
    for (auto* ed = doc.RootElement(); ed; ed = ed->NextSiblingElement())
    {
        for (auto* node = ed->FirstChildElement(); node; node = node->NextSiblingElement())
        {
            if (ilower(epubfix::xml_local_name(node->Name()).c_str()) != "encrypteddata")
                continue;

            std::string algorithm, uri;
            // CipherReference 在 <CipherData> 里（规范结构），不是 EncryptedData
            // 的直接子元素；向下递归查找，兼容直接子元素与多层包裹两种写法。
            auto find_desc = [&](auto&& self, tinyxml2::XMLElement* el,
                                 const char* want) -> tinyxml2::XMLElement* {
                for (auto* c = el->FirstChildElement(); c; c = c->NextSiblingElement()) {
                    if (ilower(epubfix::xml_local_name(c->Name()).c_str()) == want) return c;
                    if (auto* r = self(self, c, want)) return r;
                }
                return nullptr;
            };
            for (auto* ch = node->FirstChildElement(); ch; ch = ch->NextSiblingElement()) {
                const std::string cname = ilower(epubfix::xml_local_name(ch->Name()).c_str());
                if (cname == "encryptionmethod")
                    algorithm = ch->Attribute("Algorithm") ? ch->Attribute("Algorithm") : "";
            }
            if (auto* cr = find_desc(find_desc, node, "cipherreference"))
                uri = cr->Attribute("URI") ? cr->Attribute("URI") : "";
            if (!uri.empty() && !algorithm.empty()) {
                m_encrypted[uri] = algorithm;
                // 只认两种字体混淆算法；其它（aes128-ctr 等）是真正的内容加密。
                const bool is_font_obf =
                    algorithm.find("idpf.org/2008/embedding") != std::string::npos ||
                    algorithm.find("ns.adobe.com/pdf/enc#RC") != std::string::npos;
                if (!is_font_obf) enc_content_uris.push_back(uri);
            }
        }
    }
    if (m_encrypted.empty()) return;

    // 仅当被加密的是 spine 正文条目才判定为不可读 DRM：若只加密了图片/附属
    // 资源，正文仍可读，"降级显示"比整本拒绝更合理。
    for (const auto& u : enc_content_uris) {
        for (const auto& sp : m_ocf_pkg.spine) {
            auto same = [](const std::string& a, const std::string& b) {
                if (a == b) return true;
                return a.size() > b.size() &&
                       a.compare(a.size() - b.size(), b.size(), b) == 0 &&
                       a[a.size() - b.size() - 1] == '/';
            };
            if (same(sp.href, u) || same(u, sp.href)) { m_content_encrypted = true; break; }
        }
        if (m_content_encrypted) break;
    }

    // 密钥：package@unique-identifier 指向的 dc:identifier 文本（去空白）。
    // 实测（2026-11-20，语料 6 本 Adobe #RC 全部验证）：真实书籍的密钥是
    // "去 urn:uuid: 前缀 + 去连字符" 后的 **hex 解码字节**；规格字面的 ASCII
    // 直用在这批书上不成立。故生成三种候选形态，read_zip 解密时按字体魔数自选。
    auto opf = read_zip_locked(m_ocf_pkg.rootfile);
    if (!opf || opf->empty()) return;
    tinyxml2::XMLDocument pd;
    if (pd.Parse((const char*)opf->data(), opf->size()) != tinyxml2::XML_SUCCESS) return;
    auto* pkgEl = pd.RootElement();
    const char* uid = pkgEl ? pkgEl->Attribute("unique-identifier") : nullptr;
    if (!uid || !*uid) return;

    // identifier 在 <metadata> 内，不是 <package> 的直接子元素（旧实现从 package
    // 直接子元素里找 dc:identifier，永远找不到 → 密钥候选恒空）。
    auto* metaEl = first_child(pkgEl, "metadata");
    for (auto* el = metaEl ? metaEl->FirstChildElement() : nullptr; el; el = el->NextSiblingElement())
    {
        // dc:identifier 的前缀不固定（dc:/dcterms:/无前缀默认命名空间），按局部名比较。
        if (!el->Name() || epubfix::xml_local_name(el->Name()) != "identifier") continue;
        // 必须按内容比较：tinyxml2 的 Attribute() 返回各自缓冲区指针，指针相等
        // 永远不成立（旧写法 uid != el->Attribute("id") 恒真 → 密钥候选恒空 →
        // 混淆字体一律未解密，正文显示为乱码/方框）。
        if (!el->Attribute("id") || std::strcmp(uid, el->Attribute("id")) != 0) continue;
        const char* txt = el->GetText();
        if (!txt) break;
        // 去除全部空白字符（规范要求）
        std::string ident;
        for (const char* p = txt; *p; ++p) {
            if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
                ident.push_back(*p);
        }
        if (!ident.empty()) m_obf_keys.push_back(ident);
        // 形态 2：去 urn:uuid: 前缀 + 去连字符
        std::string hexs;
        for (char c : ident) {
            const char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (lc != '-') hexs.push_back(lc);
        }
        const std::string uuidPart =
            (hexs.rfind("urn:uuid:", 0) == 0) ? hexs.substr(9) : hexs;
        if (!uuidPart.empty() && uuidPart != ident) m_obf_keys.push_back(uuidPart);
        // 形态 3：hex 解码字节（uuid 需为偶数长度纯 hex）
        if (uuidPart.size() % 2 == 0 &&
            uuidPart.find_first_not_of("0123456789abcdef") == std::string::npos) {
            std::string bin;
            bin.reserve(uuidPart.size() / 2);
            auto hexVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                return -1;
            };
            bool ok = true;
            for (size_t i = 0; i + 1 < uuidPart.size(); i += 2) {
                const int hi = hexVal(uuidPart[i]), lo = hexVal(uuidPart[i + 1]);
                if (hi < 0 || lo < 0) { ok = false; break; }
                bin.push_back(static_cast<char>((hi << 4) | lo));
            }
            if (ok && !bin.empty()) m_obf_keys.push_back(bin);
        }
        break;
    }
    sr_dbg("[EPUB enc] entries=" + std::to_string(m_encrypted.size()) +
           " obf_keys=" + std::to_string(m_obf_keys.size()) +
           " content_drm=" + (m_content_encrypted ? "1" : "0"));
}


// F5：解析 EPUB FXL viewport content（"width=1024, height=768"，分隔符兼容
// 逗号/分号/空白；device-width 等非数值回落 0）。
static void parse_viewport_content(const char* s, float& w, float& h) {
    w = h = 0.0f;
    if (!s) return;
    std::string low = s;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto grab = [&](const char* key) -> float {
        size_t p = low.find(key);
        if (p == std::string::npos) return 0.0f;
        p += std::strlen(key);
        while (p < low.size() && (low[p] == ' ' || low[p] == '\t' || low[p] == '=')) ++p;
        if (p >= low.size()) return 0.0f;
        char* end = nullptr;
        const double v = std::strtod(low.c_str() + p, &end);
        if (end == low.c_str() + p) return 0.0f;  // 非数值（device-width 等）
        return static_cast<float>(v);
    };
    w = grab("width");
    h = grab("height");
}

void EPUBBook::parse_opf() {
    auto opf = read_zip_locked(m_ocf_pkg.rootfile);
    if (!opf || opf->empty()) return;
    std::string xml(opf->begin(), opf->end());

    tinyxml2::XMLDocument doc;
    if (doc.Parse(xml.c_str(), xml.size()) != tinyxml2::XML_SUCCESS) return;

    // 获取EPUB版本号
    auto* pkg = doc.RootElement();
    if (pkg) {
        m_ocf_pkg.version = pkg->Attribute("version") ? pkg->Attribute("version") : "";
    }

    // P0-1：opf:package 的子元素带前缀时精确匹配全失败 → 按局部名回退。
    auto* man = first_child(pkg, "manifest");

    for (auto* it = first_child(man, "item"); it; it = next_sibling(it, "item"))
    {
        OCFItem item;
        item.id = it->Attribute("id") ? it->Attribute("id") : "";
        item.href = it->Attribute("href") ? it->Attribute("href") : "";
        item.media_type = it->Attribute("media-type") ? it->Attribute("media-type") : "";
        item.properties = it->Attribute("properties") ? it->Attribute("properties") : "";


        // 只在 href 非空时拼绝对路径
        if (!item.href.empty())
            item.href = resolve_path(m_ocf_pkg.opf_dir, item.href);

        m_ocf_pkg.manifest.emplace_back(std::move(item));
    }

    // spine（F2：page-progression-direction；F4：linear="no" 不进阅读主链）
    auto* spine = first_child(pkg, "spine");
    m_ocf_pkg.progression =
        (spine && spine->Attribute("page-progression-direction"))
            ? spine->Attribute("page-progression-direction") : "";
    // 先把 manifest 做成 id -> href 的映射
    std::unordered_map<std::string, std::string> id2href;
    for (const auto& m : m_ocf_pkg.manifest)
        id2href[m.id] = m.href;

    // 再解析 spine
    m_spine_dangling = 0;
    for (auto* it = first_child(spine, "itemref"); it; it = next_sibling(it, "itemref")) {

        OCFRef ref;
        ref.idref = it->Attribute("idref") ? it->Attribute("idref") : "";
        ref.linear = it->Attribute("linear") ? it->Attribute("linear") : "yes";
        if (ref.linear == "no") continue;   // 辅助内容（脚注池等）不进阅读顺序
        // C-05：idref 必须真实命中 manifest。旧实现用 operator[]，未命中得到空
        // href 仍入 spine，损坏/畸形书会"成功打开"成 N 个空白章。
        const auto hit = id2href.find(ref.idref);
        if (hit == id2href.end() || hit->second.empty()) {
            ++m_spine_dangling;
            continue;
        }
        ref.href = hit->second;
        m_ocf_pkg.spine.emplace_back(std::move(ref));
    }
    if (m_spine_dangling > 0)
        sr_dbg("[EPUB parse_opf] skipped dangling spine idrefs=" +
               std::to_string(m_spine_dangling) +
               " kept=" + std::to_string(m_ocf_pkg.spine.size()));
    // meta
    auto* meta = first_child(pkg, "metadata");
    for (auto* it = meta ? meta->FirstChildElement() : nullptr;
        it; it = it->NextSiblingElement()) {
        m_ocf_pkg.meta[it->Name()] = it->GetText() ? it->GetText() : "";
        // F3：OPF 封面惯例 <meta name="cover" content="manifest idref"/>（EPUB2
        // 无 properties 声明时的主要来源）。原实现只存元素文本，name/content 丢失。
        // P0-1：opf:meta 亦有前缀，按局部名识别（dc:xxx 仍按全名存，get_title 依赖）。
        if (epubfix::xml_local_name(it->Name()) == "meta") {
            const char* nm = it->Attribute("name");
            const char* ct = it->Attribute("content");
            if (nm && ct && strcmp(nm, "cover") == 0)
                m_ocf_pkg.meta["cover"] = ct;
            // F6：EPUB3 包级固定版式声明 <meta property="rendition:layout">pre-paginated</meta>
            const char* prop = it->Attribute("property");
            if (prop && strcmp(prop, "rendition:layout") == 0 && it->GetText())
                m_ocf_pkg.meta["rendition:layout"] = it->GetText();
            // F5：FXL 原始版面尺寸 <meta name="viewport" content="width=W, height=H"/>。
            const char* vname = it->Attribute("name");
            const char* vcontent = it->Attribute("content");
            if (vname && vcontent && strcmp(vname, "viewport") == 0) {
                float vw = 0.0f, vh = 0.0f;
                parse_viewport_content(vcontent, vw, vh);
                if (vw > 0.0f && vh > 0.0f) { m_fxlW = vw; m_fxlH = vh; }
            }
        }
    }
    // P1：OPF 无 viewport 但声明 pre-paginated 时，回退首章 XHTML head。
    parse_fxl_viewport_fallback();
}


// P1（docs/epub-load-diagnosis-2026-12-03.md §3）：部分 FXL 书（如
// 「版面研究所② 心動版面學」）把 viewport 写在每章 XHTML head 而非 OPF metadata，
// 原实现 get_fxl_page_size() 返回 false → 整本按流式排版且每章只有 SVG/图片 → 全空白。
// OPF 未取到尺寸时从首个含 viewport 的正文章 head 回退解析。load() 全程持
// m_zipMtx，故走 read_zip_locked，不调用会再加锁的 get_string。
void EPUBBook::parse_fxl_viewport_fallback() {
    if ((m_fxlW > 0.0f && m_fxlH > 0.0f) || !is_fxl()) return;
    size_t checked = 0;
    for (const auto& sp : m_ocf_pkg.spine) {
        if (sp.href.empty() || ++checked > 5) break;   // 最多探前 5 章，避免拖慢开书
        auto chapter = read_zip_locked(sp.href);
        if (!chapter || chapter->empty()) continue;
        std::string xhtml(chapter->begin(), chapter->end());
        std::string low = xhtml;   // 大小写不敏感定位 <meta / </head>；索引与原串对齐
        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const size_t headEnd = low.find("</head>");
        if (headEnd == std::string::npos) continue;
        const std::string head = xhtml.substr(0, headEnd);
        low.resize(headEnd);
        for (size_t p = 0; (p = low.find("<meta", p)) != std::string::npos; ) {
            const size_t gt = low.find('>', p);
            if (gt == std::string::npos) break;
            const std::string tag = head.substr(p, gt - p + 1);
            const std::string name = html_meta_attr(tag, "name");
            const std::string content = html_meta_attr(tag, "content");
            if (!content.empty()) {
                std::string lname = name;
                for (char& c : lname) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (lname == "viewport") {
                    float w = 0.0f, h = 0.0f;
                    parse_viewport_content(content.c_str(), w, h);
                    if (w > 0.0f && h > 0.0f) { m_fxlW = w; m_fxlH = h; return; }
                }
            }
            p = gt + 1;
        }
    }
}


// epub:type 属性是空格分隔的 token 列表，规范允许 "toc" 与其它类型并列。
static bool epub_type_has_token(const char* attr, const char* token)
{
    if (!attr || !token) return false;
    std::string s(attr);
    size_t i = 0;
    while (i < s.size())
    {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        size_t j = i;
        while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
        if (j > i && s.compare(i, j - i, token) == 0) return true;
        i = j;
    }
    return false;
}

// 在子树中按局部名收集元素（nav 常被包在 body > div > nav 而非 body 直接子节点）。
static void collect_descendants(tinyxml2::XMLElement* parent, const char* tag,
                                int depth, std::vector<tinyxml2::XMLElement*>& out)
{
    if (!parent || depth > 8 || out.size() >= 64) return;
    for (auto* e = parent->FirstChildElement(); e && out.size() < 64; e = e->NextSiblingElement())
    {
        if (epubfix::xml_local_name(e->Name()) == tag) { out.push_back(e); continue; }
        collect_descendants(e, tag, depth + 1, out);
    }
}

static tinyxml2::XMLElement* find_first_descendant(tinyxml2::XMLElement* parent,
                                                   const char* tag, int depth = 0)
{
    if (!parent || depth > 8) return nullptr;
    for (auto* e = parent->FirstChildElement(); e; e = e->NextSiblingElement())
    {
        if (epubfix::xml_local_name(e->Name()) == tag) return e;
        if (auto* r = find_first_descendant(e, tag, depth + 1)) return r;
    }
    return nullptr;
}

void EPUBBook::parse_toc()
{
    std::string nav_path, ncx_path;
    for (const auto& it : m_ocf_pkg.manifest)
    {
        const bool is_nav = it.properties.find("nav") != std::string::npos;
        const bool is_ncx = it.media_type == "application/x-dtbncx+xml" ||
                            it.id.find("ncx") != std::string::npos;
        if (is_nav && nav_path.empty()) nav_path = it.href;
        if (is_ncx && ncx_path.empty()) ncx_path = it.href;
    }
    if (nav_path.empty() && ncx_path.empty())
    {
        for (const auto& it : m_ocf_pkg.manifest)
            if (it.id.find("toc") != std::string::npos) { nav_path = it.href; break; }
        if (nav_path.empty()) return;
    }

    m_ocf_pkg.toc.clear();

    // 单个目录文件解析；成功（非空）返回 true。目录基址随文件切换，
    // 供 resolve_path 相对解析。allow_any_nav=false 时只接受 epub:type=toc 的
    // nav（landmarks/page-list 不是目录，混入会造成“多出来的条目”）。
    auto parse_path = [&](const std::string& path, bool allow_any_nav) -> bool
    {
        if (path.empty()) return false;
        m_ocf_pkg.toc_path = path;
        auto toc = read_zip_locked(path);
        if (!toc || toc->empty()) return false;

        tinyxml2::XMLDocument doc;
        if (doc.Parse((char*)toc->data(), toc->size()) != tinyxml2::XML_SUCCESS) return false;

        std::vector<OCFNavPoint> out;
        const std::string opf_dir = m_ocf_pkg.opf_dir;

        if (is_xhtml(path))
        {
            auto* body = first_child(doc_first_child(doc, "html"), "body");
            if (!body) return false;

            // nav 常包在 body > div > nav（而非 body 直接子节点），须按子树收集；
            // 只找直接子节点会漏掉整份目录（曾导致 4 本 EPUB3 错退到 NCX）。
            std::vector<tinyxml2::XMLElement*> navs;
            collect_descendants(body, "nav", 0, navs);

            auto first_ol_of = [&](tinyxml2::XMLElement* nav) -> tinyxml2::XMLElement* {
                auto* ol = first_child(nav, "ol");
                return ol ? ol : find_first_descendant(nav, "ol");
            };

            // 优先 epub:type 含 toc 的 nav（token 匹配，允许与其它类型并列）
            for (auto* nav : navs)
            {
                if (epub_type_has_token(nav->Attribute("epub:type"), "toc"))
                {
                    parse_nav_list(first_ol_of(nav), 0, opf_dir, out);
                    break;
                }
            }
            // 最后兜底才允许无标注 nav（通常是 landmarks），避免压过 NCX。
            if (out.empty() && allow_any_nav && !navs.empty())
                parse_nav_list(first_ol_of(navs.front()), 0, opf_dir, out);
        }
        else // NCX
        {
            auto* navMap = first_child(doc.RootElement(), "navMap");
            if (!navMap) navMap = find_first_descendant(doc.RootElement(), "navMap");
            if (navMap)
                parse_ncx_points(first_child(navMap, "navPoint"), 0, opf_dir, out);
        }

        if (out.empty()) return false;
        m_ocf_pkg.toc = std::move(out);
        return true;
    };

    // 顺序：EPUB3 nav(toc) → NCX → 无标注 nav 兜底（部分书 nav 只有 landmarks，
    // 若直接当目录会多出封面/版权等非章节条目）。成功后解析期归一化 spine/fragment。
    const auto finish = [&]() {
        booktoc::resolve_targets(m_ocf_pkg.toc, m_ocf_pkg.spine);
    };
    if (parse_path(nav_path, false)) { finish(); return; }
    if (nav_path != ncx_path && parse_path(ncx_path, false)) { finish(); return; }
    if (parse_path(nav_path, true)) finish();
}
