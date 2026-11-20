// mini_dom.cpp — jsproto mini-DOM 实现
#include "mini_dom.h"

#include <cctype>
#include <set>
#include <sstream>

namespace jsproto {

// ---------------- Node ----------------

std::string Node::class_name() const {
    std::string out;
    for (size_t i = 0; i < classes.size(); ++i) {
        if (i) out += ' ';
        out += classes[i];
    }
    return out;
}

void Node::set_class_name(const std::string& v) {
    classes.clear();
    std::istringstream iss(v);
    std::string w;
    while (iss >> w) classes.push_back(w);
}

static void concat_text(const Node* n, std::string& out) {
    if (n->is_text()) {
        out += n->text;
        return;
    }
    for (const auto& c : n->children) concat_text(c.get(), out);
}

std::string Node::text_content() const {
    std::string out;
    concat_text(this, out);
    return out;
}

void Node::set_text_content(const std::string& v) {
    if (is_text()) {
        text = v;
        return;
    }
    children.clear();
    auto t = create_text(v);
    t->parent = this;
    children.push_back(std::move(t));
}

// ---------------- 树构建 helpers ----------------

NodePtr create_element(const std::string& tag, const std::string& id,
                       const std::vector<std::string>& classes) {
    auto n = std::make_unique<Node>();
    n->tag = tag;
    n->id = id;
    n->classes = classes;
    return n;
}

NodePtr create_text(const std::string& text) {
    auto n = std::make_unique<Node>();
    n->tag = "#text";
    n->text = text;
    return n;
}

Node* append(Node* parent, NodePtr child) {
    Node* raw = child.get();
    raw->parent = parent;
    parent->children.push_back(std::move(child));
    return raw;
}

Node* append_element(Node* parent, NodePtr elem, const std::string& text) {
    Node* raw = append(parent, std::move(elem));
    if (!text.empty()) append(raw, create_text(text));
    return raw;
}

// ---------------- 遍历与选择器 ----------------

static void preorder(Node* n, std::vector<Node*>& out) {
    out.push_back(n);
    for (auto& c : n->children) preorder(c.get(), out);
}

Node* find_by_id(Node* root, const std::string& id) {
    std::vector<Node*> all;
    preorder(root, all); // 含 root：文档根可能带 id（querySelector 语义含自身树）
    for (Node* n : all)
        if (n->id == id) return n;
    return nullptr;
}

static bool class_has(const Node* n, const std::string& cls) {
    for (const auto& c : n->classes)
        if (c == cls) return true;
    return false;
}

bool matches(const Node* n, const SimpleSelector& sel) {
    if (sel.empty()) return false;
    if (!sel.tag.empty() && sel.tag != "*" && n->tag != sel.tag) return false;
    if (!sel.id.empty() && n->id != sel.id) return false;
    for (const auto& cls : sel.classes)
        if (!class_has(n, cls)) return false;
    return true;
}

SimpleSelector parse_simple_selector(const std::string& s, bool* ok) {
    if (ok) *ok = true;
    SimpleSelector sel;
    std::string ident;
    auto flush = [&]() {
        if (ident.empty()) return;
        if (ident[0] == '#') {
            sel.id = ident.substr(1);
        } else if (ident[0] == '.') {
            sel.classes.push_back(ident.substr(1));
        } else {
            if (!sel.tag.empty()) { if (ok) *ok = false; } // 两个 tag 非法
            sel.tag = ident;
        }
        ident.clear();
    };
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) { // 组内空白 = 组合器，本原型不支持
            if (!ident.empty()) flush();
            if (!sel.empty()) { if (ok) *ok = false; return sel; }
            continue;
        }
        if (c == '#' || c == '.') flush();
        ident += c;
    }
    if (!ident.empty()) flush();
    return sel;
}

std::vector<Node*> select(Node* root, const std::string& selector) {
    // 逗号分组；组空（如 ",,"）直接忽略，整体无有效组返回空
    std::vector<SimpleSelector> sels;
    std::string cur;
    auto commit = [&]() {
        bool ok = true;
        SimpleSelector s = parse_simple_selector(cur, &ok);
        if (ok && !s.empty()) sels.push_back(s);
        cur.clear();
    };
    for (char c : selector) {
        if (c == ',') commit();
        else cur += c;
    }
    commit();
    if (sels.empty()) return {};

    std::vector<Node*> all;
    preorder(root, all);
    if (!all.empty()) all.erase(all.begin()); // querySelectorAll 不含 root 自身

    std::vector<Node*> out;
    std::set<Node*> seen;
    for (Node* n : all) {
        if (seen.count(n)) continue;
        for (const auto& sel : sels) {
            if (matches(n, sel)) {
                out.push_back(n);
                seen.insert(n);
                break;
            }
        }
    }
    return out;
}

} // namespace jsproto
