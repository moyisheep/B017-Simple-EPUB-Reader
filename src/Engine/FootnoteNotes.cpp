// FootnoteNotes.cpp — 见 FootnoteNotes.h。
#include "FootnoteNotes.h"

#include <cctype>
#include <string>
#include <vector>

namespace footnote {
namespace {

char lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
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

std::string same_doc_fragment(const std::string& href) {
    if (href.size() < 2 || href[0] != '#') return {};
    return href.substr(1);
}

litehtml::element::ptr find_by_id(litehtml::document* doc, const std::string& id) {
    if (!doc || id.empty()) return nullptr;
    return find_in(doc->root(), id);
}

std::string note_html_by_id(litehtml::document* doc, const std::string& id) {
    auto el = find_by_id(doc, id);
    if (!el) return {};
    std::string html;
    serialize_node(el, html);
    return html;
}

} // namespace footnote
