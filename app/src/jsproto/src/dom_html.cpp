// dom_html.cpp — HTML 片段解析与序列化实现
#include "dom_html.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace jsproto {

namespace {

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

// JS 侧 camelCase → CSS kebab-case（序列化内联样式时用）
std::string css_key(std::string key) {
    std::string out;
    out.reserve(key.size() + 4);
    for (char c : key) {
        if (c >= 'A' && c <= 'Z') {
            out += '-';
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        } else {
            out += c;
        }
    }
    return out;
}

// 返回 '>' 下标，跳过引号内的 '>'
size_t find_tag_end(const std::string& s, size_t from) {
    char quote = 0;
    for (size_t k = from; k < s.size(); ++k) {
        const char c = s[k];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            return k;
        }
    }
    return std::string::npos;
}

size_t find_ci(const std::string& hay, const std::string& needle, size_t from) {
    if (needle.empty()) return from;
    for (size_t k = from; k + needle.size() <= hay.size(); ++k) {
        bool ok = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            const char a = static_cast<char>(std::tolower(
                static_cast<unsigned char>(hay[k + j])));
            const char b = static_cast<char>(
                std::tolower(static_cast<unsigned char>(needle[j])));
            if (a != b) { ok = false; break; }
        }
        if (ok) return k;
    }
    return std::string::npos;
}

struct Attr {
    std::string name;
    std::string value;
};

std::vector<Attr> parse_attrs(const std::string& inside, size_t p) {
    std::vector<Attr> out;
    while (p < inside.size()) {
        while (p < inside.size() &&
               std::isspace(static_cast<unsigned char>(inside[p])))
            ++p;
        if (p >= inside.size()) break;
        size_t ne = p;
        while (ne < inside.size() &&
               !std::isspace(static_cast<unsigned char>(inside[ne])) &&
               inside[ne] != '=')
            ++ne;
        Attr a;
        a.name = lower(inside.substr(p, ne - p));
        p = ne;
        while (p < inside.size() &&
               std::isspace(static_cast<unsigned char>(inside[p])))
            ++p;
        if (p < inside.size() && inside[p] == '=') {
            ++p;
            while (p < inside.size() &&
                   std::isspace(static_cast<unsigned char>(inside[p])))
                ++p;
            if (p < inside.size() && (inside[p] == '"' || inside[p] == '\'')) {
                const char q = inside[p++];
                const size_t vs = p;
                while (p < inside.size() && inside[p] != q) ++p;
                a.value = inside.substr(vs, p - vs);
                if (p < inside.size()) ++p;
            } else {
                const size_t vs = p;
                while (p < inside.size() &&
                       !std::isspace(static_cast<unsigned char>(inside[p])))
                    ++p;
                a.value = inside.substr(vs, p - vs);
            }
        }
        if (!a.name.empty()) out.push_back(std::move(a));
    }
    return out;
}

} // namespace

bool is_void_element(const std::string& tag) {
    static const char* const kVo[] = {
        "area", "base", "br", "col", "embed", "hr", "img", "input",
        "link", "meta", "param", "source", "track", "wbr"
    };
    for (const char* v : kVo)
        if (tag == v) return true;
    return false;
}

std::string escape_text(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default: out += c; break;
        }
    }
    return out;
}

std::string escape_attr(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '"': out += "&quot;"; break;
        case '<': out += "&lt;"; break;
        default: out += c; break;
        }
    }
    return out;
}

NodePtr parse_fragment(const std::string& html) {
    auto root = make_fragment();
    std::vector<Node*> stack{root.get()};
    size_t i = 0;

    auto push_text = [&](const std::string& raw) {
        if (raw.empty()) return;
        append_child(stack.back(), make_text(raw));
    };

    while (i < html.size()) {
        if (html[i] != '<') {
            const size_t j = html.find('<', i);
            const size_t end = (j == std::string::npos) ? html.size() : j;
            push_text(html.substr(i, end - i));
            i = end;
            continue;
        }

        // 注释
        if (html.compare(i, 4, "<!--") == 0) {
            const size_t e = html.find("-->", i + 4);
            const size_t end = (e == std::string::npos) ? html.size() : e + 3;
            std::string body = html.substr(i + 4, end - (i + 4) - 3);
            append_child(stack.back(), make_comment(body));
            i = end;
            continue;
        }
        // DOCTYPE / 处理指令：丢弃（不进树）
        if (i + 1 < html.size() && (html[i + 1] == '!' || html[i + 1] == '?')) {
            const size_t e = html.find('>', i + 2);
            i = (e == std::string::npos) ? html.size() : e + 1;
            continue;
        }
        // 闭合标签
        if (i + 1 < html.size() && html[i + 1] == '/') {
            const size_t e = html.find('>', i + 2);
            if (e == std::string::npos) break;
            const std::string name = lower(trim(html.substr(i + 2, e - i - 2)));
            for (size_t k = stack.size(); k > 1; --k) {
                if (stack[k - 1]->tag == name) {
                    stack.resize(k - 1);
                    break;
                }
            }
            i = e + 1;
            continue;
        }

        const size_t e = find_tag_end(html, i + 1);
        if (e == std::string::npos) {
            push_text(html.substr(i));
            break;
        }
        std::string inside = html.substr(i + 1, e - i - 1);
        bool self_closing = !trim(inside).empty() && trim(inside).back() == '/';
        if (self_closing) {
            const size_t slash = inside.find_last_of('/');
            inside.erase(slash, 1);
        }
        size_t p = 0;
        while (p < inside.size() && std::isspace(static_cast<unsigned char>(inside[p]))) ++p;
        const size_t ns = p;
        while (p < inside.size() && !std::isspace(static_cast<unsigned char>(inside[p])) &&
               inside[p] != '/')
            ++p;
        const std::string tag = lower(inside.substr(ns, p - ns));
        if (tag.empty()) {
            push_text(html.substr(i, e + 1 - i));
            i = e + 1;
            continue;
        }

        // script/style：正文作为文本子节点保留（片段管线不执行脚本）
        if (tag == "script" || tag == "style") {
            if (self_closing) { i = e + 1; continue; }  // 外链自闭合：不吞后续内容
            const size_t close = find_ci(html, "</" + tag, e + 1);
            const size_t body_end = (close == std::string::npos) ? html.size() : close;
            auto el = make_element(tag);
            std::string body = html.substr(e + 1, body_end - (e + 1));
            if (!body.empty()) append_child(el.get(), make_text(body));
            Node* raw = el.get();
            for (const auto& a : parse_attrs(inside, p)) raw->attr_set(a.name, a.value);
            append_child(stack.back(), std::move(el));
            if (close == std::string::npos) { i = html.size(); }
            else {
                const size_t gt = html.find('>', close);
                i = (gt == std::string::npos) ? html.size() : gt + 1;
            }
            continue;
        }

        auto el = make_element(tag);
        Node* raw = el.get();
        for (const auto& a : parse_attrs(inside, p)) raw->attr_set(a.name, a.value);
        append_child(stack.back(), std::move(el));
        if (!self_closing && !is_void_element(tag)) stack.push_back(raw);
        i = e + 1;
    }
    return root;
}

// ---------------- 序列化 ----------------

static std::string style_decl(const Node* n) {
    std::string out;
    for (const auto& kv : n->style) {
        if (kv.second.empty()) continue;
        if (!out.empty()) out += "; ";
        out += css_key(kv.first) + ": " + kv.second;
    }
    return out;
}

static std::string serialize_element(const Node* n) {
    std::string out = "<" + n->tag;
    if (!n->id.empty()) out += " id=\"" + escape_attr(n->id) + "\"";
    const std::string cls = n->class_name();
    if (!cls.empty()) out += " class=\"" + escape_attr(cls) + "\"";
    const std::string stl = style_decl(n);
    if (!stl.empty()) out += " style=\"" + escape_attr(stl) + "\"";
    for (const auto& kv : n->attrs) {
        if (kv.first == "id" || kv.first == "class" || kv.first == "style") continue;
        if (kv.second.empty()) out += " " + kv.first;
        else out += " " + kv.first + "=\"" + escape_attr(kv.second) + "\"";
    }
    out += ">";
    if (is_void_element(n->tag)) return out;
    for (const auto& c : n->children) out += serialize_node(c.get());
    out += "</" + n->tag + ">";
    return out;
}

std::string serialize_node(const Node* n) {
    if (!n) return {};
    if (n->is_text()) return escape_text(n->text);
    if (n->is_comment()) return "<!--" + n->text + "-->";
    if (n->is_document() || n->is_fragment()) {
        std::string out;
        for (const auto& c : n->children) out += serialize_node(c.get());
        return out;
    }
    return serialize_element(n);
}

} // namespace jsproto
