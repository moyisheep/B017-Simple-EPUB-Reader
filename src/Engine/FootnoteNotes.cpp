// FootnoteNotes.cpp — 见 FootnoteNotes.h。
#include "FootnoteNotes.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace footnote {
namespace {

char lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string lower_ascii_copy(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) out.push_back(lower_ascii(c));
    return out;
}

std::vector<std::string> split_tokens(const char* value) {
    std::vector<std::string> out;
    if (!value) return out;
    std::string cur;
    for (const char* p = value; *p; ++p) {
        const char c = *p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') {
            if (!cur.empty()) { out.push_back(std::move(cur)); cur.clear(); }
        } else {
            cur.push_back(lower_ascii(c));
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

std::string tag_name(const litehtml::element::ptr& el) {
    if (!el) return {};
    const char* t = el->get_tagName();
    if (!t || !*t) return {};
    return lower_ascii_copy(t);
}

void append_text_escaped(std::string& out, const std::string& s) {
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default:  out.push_back(c);
        }
    }
}

void append_attr_escaped(std::string& out, const char* s) {
    for (const char* p = s; p && *p; ++p) {
        switch (*p) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default:  out.push_back(*p);
        }
    }
}

bool is_void_tag(const std::string& tag) {
    return tag == "br" || tag == "hr" || tag == "img" || tag == "wbr" || tag == "col" ||
           tag == "input" || tag == "meta" || tag == "link" || tag == "area" ||
           tag == "base" || tag == "embed" || tag == "source" || tag == "track";
}

void serialize_children(const litehtml::element::ptr& el, std::string& out);

void serialize_node(const litehtml::element::ptr& el, std::string& out) {
    if (!el) return;
    if (el->is_text()) {
        std::string text;
        el->get_text(text);
        append_text_escaped(out, text);
        return;
    }
    if (el->is_comment()) return;
    const char* tagC = el->get_tagName();
    if (!tagC || !*tagC) return;
    std::string tag;
    tag.reserve(8);
    for (const char* p = tagC; *p; ++p) tag.push_back(lower_ascii(*p));
    if (tag == "script" || tag == "style" || tag == "head" || tag == "title") return;

    out += '<';
    out += tag;
    static const char* const kAttrs[] = {
        "id", "class", "href", "src", "alt", "title", "role", "epub:type", "lang", "dir"
    };
    for (const char* a : kAttrs) {
        const char* v = el->get_attr(a);
        if (v && *v) {
            out += ' ';
            out += a;
            out += "=\"";
            append_attr_escaped(out, v);
            out += '"';
        }
    }
    out += '>';
    if (is_void_tag(tag)) return;
    serialize_children(el, out);
    out += "</";
    out += tag;
    out += '>';
}

void serialize_children(const litehtml::element::ptr& el, std::string& out) {
    for (const auto& child : el->children()) serialize_node(child, out);
}

litehtml::element::ptr find_in(const litehtml::element::ptr& el, const std::string& id) {
    if (!el) return nullptr;
    const char* v = el->get_attr("id");
    if (v && id == v) return el;
    for (const auto& child : el->children()) {
        if (auto hit = find_in(child, id)) return hit;
    }
    return nullptr;
}

bool subtree_contains(const litehtml::element::ptr& root, const litehtml::element::ptr& needle) {
    if (!root || !needle) return false;
    if (root == needle) return true;
    for (const auto& child : root->children()) {
        if (subtree_contains(child, needle)) return true;
    }
    return false;
}

// ---- UTF-8（只做解码 + 编码，匹配时按码点归一） ----

std::uint32_t next_codepoint(const std::string& s, std::size_t& i) {
    if (i >= s.size()) return 0;
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) { ++i; return c; }
    int extra = 0;
    std::uint32_t cp = 0;
    if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07; }
    else { ++i; return 0xFFFD; }
    if (i + static_cast<std::size_t>(extra) >= s.size()) { i = s.size(); return 0xFFFD; }
    for (int k = 1; k <= extra; ++k) {
        const unsigned char cc = static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]);
        if ((cc & 0xC0) != 0x80) { i += static_cast<std::size_t>(k); return 0xFFFD; }
        cp = (cp << 6) | (cc & 0x3F);
    }
    i += static_cast<std::size_t>(extra) + 1;
    return cp;
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

bool is_space_byte(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

std::string trim_spaces(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && is_space_byte(s[b])) ++b;
    while (e > b && is_space_byte(s[e - 1])) --e;
    return s.substr(b, e - b);
}

bool is_wrapping_codepoint(std::uint32_t cp) {
    return cp == '[' || cp == ']' || cp == '(' || cp == ')' || cp == '<' || cp == '>' ||
           cp == 0xFF08 || cp == 0xFF09 || cp == 0x3010 || cp == 0x3011 ||
           cp == 0xFF3B || cp == 0xFF3D || cp == 0x3008 || cp == 0x3009 ||
           cp == 0xFF5B || cp == 0xFF5D;
}

// 上标/全角/Circled 数字 → 十进制 ASCII 串；不是则空。
std::string digit_codepoint(std::uint32_t cp) {
    if (cp >= '0' && cp <= '9') return std::string(1, static_cast<char>(cp));
    if (cp >= 0xFF10 && cp <= 0xFF19) return std::string(1, static_cast<char>('0' + (cp - 0xFF10)));
    if (cp == 0x00B9) return "1";
    if (cp == 0x00B2) return "2";
    if (cp == 0x00B3) return "3";
    if (cp >= 0x2070 && cp <= 0x2079) return std::string(1, static_cast<char>('0' + (cp - 0x2070)));
    if (cp >= 0x2460 && cp <= 0x2473) return std::to_string(cp - 0x2460 + 1);   // ①..⑳
    if (cp >= 0x2474 && cp <= 0x2487) return std::to_string(cp - 0x2474 + 1);   // ⑴..⒇
    return {};
}

const char* const kRoman[] = {"i", "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix", "x"};

bool note_markup_on(const litehtml::element::ptr& el) {
    if (!el) return false;
    if (attr_has_token(el->get_attr("epub:type"), "footnote") ||
        attr_has_token(el->get_attr("epub:type"), "endnote") ||
        attr_has_token(el->get_attr("epub:type"), "rearnote")) return true;
    if (attr_has_token(el->get_attr("role"), "doc-footnote") ||
        attr_has_token(el->get_attr("role"), "doc-endnote")) return true;
    for (const auto& t : split_tokens(el->get_attr("class"))) {
        if (t.find("footnote") != std::string::npos ||
            t.find("endnote") != std::string::npos ||
            t.find("rearnote") != std::string::npos) return true;
    }
    return false;
}

// 引用侧标记可落在锚点自身或它的近祖先上（<sup epub:type="noteref"><a …>）。
bool noteref_on(const litehtml::element::ptr& el, int depth) {
    if (!el || depth < 0) return false;
    if (is_noteref(el)) return true;
    return noteref_on(el->parent(), depth - 1);
}

} // namespace

bool attr_has_token(const char* value, const char* token) {
    if (!value || !token || !*token) return false;
    std::string want;
    for (const char* p = token; *p; ++p) want.push_back(lower_ascii(*p));
    for (const auto& t : split_tokens(value)) {
        if (t == want) return true;
    }
    return false;
}

bool is_noteref(const litehtml::element::ptr& el) {
    if (!el) return false;
    return attr_has_token(el->get_attr("epub:type"), "noteref") ||
           attr_has_token(el->get_attr("role"), "doc-noteref") ||
           attr_has_token(el->get_attr("class"), "noteref") ||
           attr_has_token(el->get_attr("class"), "footnote-ref");
}

bool is_note_target(const litehtml::element::ptr& el) {
    // 目标自身或近祖先带注释标记（多条注释常在 <aside><ol><li id="m1"> 这种结构里）。
    int depth = 0;
    for (litehtml::element::ptr cur = el; cur && depth < 4; cur = cur->parent(), ++depth) {
        const std::string tag = tag_name(cur);
        if (tag == "body" || tag == "html") break;
        if (note_markup_on(cur)) return true;
    }
    return false;
}

std::string same_doc_fragment(const std::string& href) {
    if (href.size() < 2 || href[0] != '#') return {};
    return href.substr(1);
}

litehtml::element::ptr find_by_id(litehtml::document* doc, const std::string& id) {
    if (!doc || id.empty()) return nullptr;
    return find_in(doc->root(), id);
}

std::string element_text(const litehtml::element::ptr& el) {
    std::string raw;
    std::function<void(const litehtml::element::ptr&)> walk =
        [&](const litehtml::element::ptr& node) {
            if (!node) return;
            if (node->is_text()) {
                std::string t;
                node->get_text(t);
                raw += t;
                return;
            }
            if (node->is_comment()) return;
            const std::string tag = tag_name(node);
            if (tag == "script" || tag == "style") return;
            for (const auto& child : node->children()) walk(child);
        };
    walk(el);

    std::string out;
    bool pending_space = false;
    for (char c : raw) {
        if (is_space_byte(c)) {
            pending_space = !out.empty();
            continue;
        }
        if (pending_space) { out.push_back(' '); pending_space = false; }
        out.push_back(c);
    }
    return out;
}

std::string reference_marker(const litehtml::element::ptr& el) {
    if (!el) return {};
    std::string text = trim_spaces(element_text(el));
    // 纯图片引用（<a><img class="note"/></a>）：退到 alt 文本。
    if (text.empty()) {
        std::function<std::string(const litehtml::element::ptr&)> find_alt =
            [&](const litehtml::element::ptr& node) -> std::string {
                if (!node) return {};
                const char* alt = node->get_attr("alt");
                if (alt && *alt) return alt;
                for (const auto& child : node->children())
                    if (auto a = find_alt(child); !a.empty()) return a;
                return {};
            };
        text = trim_spaces(find_alt(el));
    }
    if (text.empty() || text.size() > 24) return {};

    std::string digits;
    std::string roman;
    std::string symbol;
    std::size_t i = 0;
    while (i < text.size()) {
        const std::uint32_t cp = next_codepoint(text, i);
        if (cp == 0xFFFD || is_space_byte(static_cast<char>(cp & 0x7F)) || cp == ' ') continue;
        if (is_wrapping_codepoint(cp) || cp == '.' || cp == 0x3002) continue;
        if (const std::string d = digit_codepoint(cp); !d.empty()) { digits += d; continue; }
        if (cp < 0x80) {
            const char lc = lower_ascii(static_cast<char>(cp));
            if (lc >= 'a' && lc <= 'z') { roman.push_back(lc); continue; }
            if (lc == '*' || lc == '+' || lc == '#' || lc == '^' || lc == '~') { symbol.push_back(lc); continue; }
        }
        if (cp == 0x2020 || cp == 0x2021 || cp == 0x00A7 || cp == 0x00B6 || cp == 0x2217) {
            append_utf8(symbol, cp);
            continue;
        }
        return {};   // 含非标记字符 → 不是标记
    }
    if (!digits.empty() && roman.empty() && symbol.empty() && digits.size() <= 4) return digits;
    if (!symbol.empty() && digits.empty() && roman.empty() && symbol.size() <= 8) return symbol;
    if (!roman.empty() && digits.empty() && symbol.empty() && roman.size() <= 3) {
        for (const char* r : kRoman) {
            if (roman == r) return roman;
        }
    }
    return {};
}

bool target_starts_with_marker(const std::string& target_text, const std::string& marker) {
    if (marker.empty()) return false;
    // 目标常以「1」「[1]」「①」开头，后接空白/顿号/点号或直接正文。
    std::string head = trim_spaces(target_text.substr(0, std::min<std::size_t>(target_text.size(), 32)));
    std::size_t i = 0;
    std::string got;
    while (i < head.size()) {
        const std::uint32_t cp = next_codepoint(head, i);
        if (is_wrapping_codepoint(cp)) continue;
        if (const std::string d = digit_codepoint(cp); !d.empty()) { got += d; continue; }
        if (cp < 0x80) {
            const char lc = lower_ascii(static_cast<char>(cp));
            if ((lc >= 'a' && lc <= 'z') || lc == '*' || lc == '+' || lc == '#') { got.push_back(lc); continue; }
            break;
        }
        break;
    }
    return !got.empty() && got == marker;
}

bool is_superscript(const litehtml::element::ptr& el) {
    int depth = 0;
    for (litehtml::element::ptr cur = el; cur && depth < 4; cur = cur->parent(), ++depth) {
        if (tag_name(cur) == "sup") return true;
        if (cur->css().get_vertical_align() == litehtml::va_super) return true;
    }
    // 序号也可能写在锚点**里面**（<a href="#note1"><sup>1</sup></a>，EPUB2 常见写法），
    // 只看祖先会漏判，这里补一层子树检查。
    std::function<bool(const litehtml::element::ptr&, int)> in_subtree =
        [&](const litehtml::element::ptr& node, int left) -> bool {
            if (!node || left < 0) return false;
            if (!node->is_text()) {
                if (tag_name(node) == "sup") return true;
                if (node->css().get_vertical_align() == litehtml::va_super) return true;
            }
            for (const auto& child : node->children())
                if (in_subtree(child, left - 1)) return true;
            return false;
        };
    if (in_subtree(el, 2)) return true;
    // 没有 <sup>/vertical-align 时看字号：明显小于父元素（上标通常 0.6~0.8 倍）。
    if (el) {
        if (auto par = el->parent()) {
            const float own = static_cast<float>(el->css().get_font_size().value());
            const float up = static_cast<float>(par->css().get_font_size().value());
            if (own > 0.0f && up > 0.0f && own < up * 0.9f) return true;
        }
    }
    return false;
}

bool is_note_fragment(const std::string& id) {
    if (id.empty() || id.size() > 40) return false;
    const std::string lower = lower_ascii_copy(id);
    // 末尾连续数字，前面是注释前缀（允许 - _ . 分隔）。
    std::size_t end = lower.size();
    while (end > 0 && lower[end - 1] >= '0' && lower[end - 1] <= '9') --end;
    if (end == lower.size() || end == 0) return false;
    std::string prefix = lower.substr(0, end);
    while (!prefix.empty() && (prefix.back() == '-' || prefix.back() == '_' || prefix.back() == '.'))
        prefix.pop_back();
    return prefix == "fn" || prefix == "footnote" || prefix == "note" || prefix == "n" ||
           prefix == "endnote" || prefix == "rearnote";
}

Decision classify(litehtml::document* doc, const litehtml::element::ptr& el,
                  const std::string& href) {
    Decision out;
    if (!doc || !el) return out;
    const std::string id = same_doc_fragment(href);
    if (id.empty()) return out;

    litehtml::element::ptr target = find_by_id(doc, id);
    if (!target) return out;                                  // 目标缺失 → 回落导航
    if (subtree_contains(target, el) || subtree_contains(el, target)) return out;

    const std::string text = element_text(target);
    if (text.empty() || text.size() > kMaxNoteChars * 4) return out;   // UTF-8 字节上限

    const std::string marker = reference_marker(el);
    const bool target_note_like =
        is_note_target(target) || (!marker.empty() && target_starts_with_marker(text, marker));
    if (!target_note_like) return out;                        // 目标不像注释正文 → 不接管

    if (noteref_on(el, 2)) {
        out.handled = true;
        out.target_id = id;
        return out;
    }

    // 弱路径（EPUB2 / 单 HTML 无 epub:type）：锚点形态 + 短标记 + 上标，三重证据齐备才接管。
    if (!is_note_fragment(id)) return out;
    if (marker.empty()) return out;
    if (!is_superscript(el)) return out;

    out.handled = true;
    out.target_id = id;
    return out;
}

std::string note_html_by_id(litehtml::document* doc, const std::string& id) {
    auto el = find_by_id(doc, id);
    if (!el) return {};
    std::string html;
    serialize_node(el, html);
    return html;
}

} // namespace footnote
