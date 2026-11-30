// mini_dom.cpp — jsproto 内存 DOM 模型实现（树操作 + 选择器引擎）
#include "mini_dom.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>

namespace jsproto {

// ---------------- Node 基础 ----------------

std::string Node::node_name() const {
    if (type == NODE_TEXT) return "#text";
    if (type == NODE_COMMENT) return "#comment";
    if (type == NODE_DOCUMENT) return "#document";
    if (type == NODE_FRAGMENT) return "#fragment";
    std::string out = tag;
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string Node::node_value() const {
    if (type == NODE_TEXT || type == NODE_COMMENT) return text;
    return {};
}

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
    if (is_text() || is_comment()) {
        text = v;
        return;
    }
    children.clear();
    auto t = make_text(v);
    t->parent = this;
    t->owner = owner;
    children.push_back(std::move(t));
}

Node* Node::first_child() const {
    return children.empty() ? nullptr : children.front().get();
}

Node* Node::last_child() const {
    return children.empty() ? nullptr : children.back().get();
}

Node* Node::next_sibling() const {
    if (!parent) return nullptr;
    const auto& sib = parent->children;
    for (size_t i = 0; i < sib.size(); ++i) {
        if (sib[i].get() == this) {
            return i + 1 < sib.size() ? sib[i + 1].get() : nullptr;
        }
    }
    return nullptr;
}

Node* Node::prev_sibling() const {
    if (!parent) return nullptr;
    const auto& sib = parent->children;
    for (size_t i = 0; i < sib.size(); ++i) {
        if (sib[i].get() == this) {
            return i > 0 ? sib[i - 1].get() : nullptr;
        }
    }
    return nullptr;
}

bool Node::has_child_nodes() const { return !children.empty(); }

void Node::attr_set(const std::string& name, const std::string& value) {
    attrs[name] = value;
    if (name == "id") id = value;
    else if (name == "class") set_class_name(value);
}

void Node::attr_remove(const std::string& name) {
    attrs.erase(name);
    if (name == "id") id.clear();
    else if (name == "class") classes.clear();
}

bool Node::attr_has(const std::string& name) const {
    return attrs.find(name) != attrs.end();
}

std::string Node::attr_get(const std::string& name) const {
    auto it = attrs.find(name);
    return it == attrs.end() ? std::string() : it->second;
}

// ---------------- 树构建 helpers ----------------

NodePtr make_document() {
    auto n = std::make_unique<Node>();
    n->type = NODE_DOCUMENT;
    n->tag = "#document";
    n->owner = n.get();
    return n;
}

NodePtr make_element(const std::string& tag, const std::string& ns) {
    auto n = std::make_unique<Node>();
    n->type = NODE_ELEMENT;
    n->tag = tag;
    n->ns = ns;
    return n;
}

NodePtr make_text(const std::string& text) {
    auto n = std::make_unique<Node>();
    n->type = NODE_TEXT;
    n->tag = "#text";
    n->text = text;
    return n;
}

NodePtr make_comment(const std::string& text) {
    auto n = std::make_unique<Node>();
    n->type = NODE_COMMENT;
    n->tag = "#comment";
    n->text = text;
    return n;
}

NodePtr make_fragment() {
    auto n = std::make_unique<Node>();
    n->type = NODE_FRAGMENT;
    n->tag = "#fragment";
    return n;
}

static void backfill_owner(Node* n, Node* owner) {
    n->owner = owner;
    for (auto& c : n->children) backfill_owner(c.get(), owner);
}

Node* append_child(Node* parent, NodePtr child) {
    Node* raw = child.get();
    raw->parent = parent;
    if (!raw->owner) raw->owner = parent->owner ? parent->owner : parent;
    backfill_owner(raw, raw->owner);
    parent->children.push_back(std::move(child));
    return raw;
}

Node* insert_before(Node* parent, NodePtr child, Node* ref) {
    Node* raw = child.get();
    raw->parent = parent;
    if (!raw->owner) raw->owner = parent->owner ? parent->owner : parent;
    backfill_owner(raw, raw->owner);
    if (!ref) {
        parent->children.push_back(std::move(child));
        return raw;
    }
    for (size_t i = 0; i < parent->children.size(); ++i) {
        if (parent->children[i].get() == ref) {
            parent->children.insert(parent->children.begin() + i, std::move(child));
            return raw;
        }
    }
    parent->children.push_back(std::move(child));
    return raw;
}

NodePtr detach_child(Node* parent, Node* child) {
    if (!parent || !child) return nullptr;
    for (auto it = parent->children.begin(); it != parent->children.end(); ++it) {
        if (it->get() == child) {
            NodePtr owned = std::move(*it);
            parent->children.erase(it);
            child->parent = nullptr;
            return owned;
        }
    }
    return nullptr;
}

void remove_subtree(Node* child) {
    if (!child || !child->parent) return;
    detach_child(child->parent, child);
    // unique_ptr 析构即销毁整棵子树
}

NodePtr clone_node(const Node* src, bool deep) {
    NodePtr copy;
    switch (src->type) {
    case NODE_TEXT: copy = make_text(src->text); break;
    case NODE_COMMENT: copy = make_comment(src->text); break;
    case NODE_FRAGMENT: copy = make_fragment(); break;
    case NODE_DOCUMENT: copy = make_document(); break;
    default:
        copy = make_element(src->tag, src->ns);
        copy->id = src->id;
        copy->classes = src->classes;
        copy->attrs = src->attrs;
        copy->style = src->style;
        break;
    }
    copy->text = src->text;
    if (deep) {
        for (const auto& c : src->children) {
            NodePtr cc = clone_node(c.get(), true);
            cc->parent = copy.get();
            copy->children.push_back(std::move(cc));
        }
    }
    return copy;
}

// ---------------- 遍历与选择器 ----------------

static void preorder(Node* n, std::vector<Node*>& out) {
    out.push_back(n);
    for (auto& c : n->children) preorder(c.get(), out);
}

Node* find_by_id(Node* root, const std::string& id) {
    if (!root) return nullptr;
    std::vector<Node*> all;
    preorder(root, all);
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
    for (const auto& a : sel.attrs)
        if (!n->attr_has(a)) return false;
    for (const auto& [a, v] : sel.attr_eq) {
        if (!n->attr_has(a)) return false;
        if (n->attr_get(a) != v) return false;
    }
    if (sel.first_child) {
        Node* p = n->parent;
        if (!p || p->first_child() == nullptr || p->first_child() != n) return false;
    }
    if (sel.last_child) {
        Node* p = n->parent;
        if (!p || p->last_child() != n) return false;
    }
    return true;
}

// 选择器解析：把一段含组合器的链拆成右到左的简单选择器序列。
// 支持后代（空白）与子（>）组合器；每组简单选择器解析 tag/.class/#id/[attr]/:pseudo。
struct Chain {
    std::vector<SimpleSelector> steps; // 文档序：祖先 → 自身
    bool child_combinator = false;    // 末级是否为子组合器（简化：仅记录相邻关系由 pairs 表达）
};

static std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// 解析单个简单选择器（不含组合器）；失败 *okPtr=false 且 out 留空。
bool parse_simple_selector(const std::string& s, SimpleSelector& out, bool* okPtr) {
    bool ok = true;
    out = SimpleSelector{};
    std::string ident;
    auto flush_ident = [&]() {
        if (ident.empty()) return;
        if (ident[0] == '#') out.id = ident.substr(1);
        else if (ident[0] == '.') out.classes.push_back(ident.substr(1));
        else {
            if (!out.tag.empty()) { ok = false; return; }
            out.tag = lower(ident);
        }
        ident.clear();
    };
    size_t i = 0;
    while (i < s.size()) {
        char c = s[i];
        if (c == '#') { flush_ident(); ident += c; ++i; }
        else if (c == '.') { flush_ident(); ident += c; ++i; }
        else if (c == '[') {
            flush_ident();
            size_t e = s.find(']', i);
            if (e == std::string::npos) { ok = false; break; }
            std::string inside = s.substr(i + 1, e - i - 1);
            size_t eq = inside.find('=');
            if (eq == std::string::npos) {
                out.attrs.push_back(lower(inside));
            } else {
                std::string an = lower(inside.substr(0, eq));
                std::string av = inside.substr(eq + 1);
                if (!av.empty() && (av.front() == '"' || av.front() == '\'')) av.erase(0, 1);
                if (!av.empty() && (av.back() == '"' || av.back() == '\'')) av.pop_back();
                out.attr_eq.emplace_back(lower(an), av);
            }
            i = e + 1;
        } else if (c == ':') {
            flush_ident();
            size_t e = i + 1;
            while (e < s.size() &&
                   (std::isalnum(static_cast<unsigned char>(s[e])) || s[e] == '-'))
                ++e;
            std::string pseudo = lower(s.substr(i + 1, e - i - 1));
            if (pseudo == "first-child") out.first_child = true;
            else if (pseudo == "last-child") out.last_child = true;
            else { ok = false; } // 其余伪类暂不识别
            i = e;
        } else {
            ident += c;
            ++i;
        }
    }
    flush_ident();
    if (okPtr) *okPtr = ok;
    return ok;
}

// 解析一条组合链（无逗号）。返回 steps（祖先→自身）；child_flags[i] 表示 steps[i]
// 与前一级之间是否为子组合器（steps[0] 忽略）。
static Chain parse_chain(const std::string& group, bool* ok) {
    Chain chain;
    *ok = true;
    // 按 > 与空白切分 token
    std::vector<std::string> tokens;
    std::string cur;
    bool prev_comb_child = false;
    for (size_t i = 0; i < group.size(); ++i) {
        char c = group[i];
        if (c == '>') {
            if (!cur.empty()) { tokens.push_back(cur); cur.clear(); }
            prev_comb_child = true;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!cur.empty()) { tokens.push_back(cur); cur.clear(); }
            continue;
        }
        cur += c;
    }
    if (!cur.empty()) tokens.push_back(cur);

    for (size_t k = 0; k < tokens.size(); ++k) {
        bool tok_ok = true;
        SimpleSelector sel;
        parse_simple_selector(tokens[k], sel, &tok_ok);
        if (!tok_ok || sel.empty()) { *ok = false; return chain; }
        chain.steps.push_back(sel);
    }
    chain.child_combinator = prev_comb_child;
    return chain;
}

// 在 root 子树内判断节点 n 是否匹配 chain（祖先序列逐步向上匹配）。
static bool chain_matches(const Node* n, const Chain& chain) {
    if (chain.steps.empty()) return false;
    if (!matches(n, chain.steps.back())) return false;
    const Node* cur = n->parent;
    for (int i = static_cast<int>(chain.steps.size()) - 2; i >= 0; --i) {
        bool found = false;
        while (cur) {
            if (matches(cur, chain.steps[i])) { found = true; break; }
            cur = cur->parent;
        }
        if (!found) return false;
        cur = cur->parent;
    }
    return true;
}

std::vector<Node*> select(Node* root, const std::string& selector) {
    std::vector<Chain> chains;
    std::string cur;
    auto commit = [&]() {
        bool ok = true;
        Chain ch = parse_chain(cur, &ok);
        if (ok && !ch.steps.empty()) chains.push_back(std::move(ch));
        cur.clear();
    };
    for (char c : selector) {
        if (c == ',') commit();
        else cur += c;
    }
    commit();
    if (chains.empty()) return {};

    std::vector<Node*> all;
    preorder(root, all);
    if (!all.empty()) all.erase(all.begin()); // querySelectorAll 不含 root 自身

    std::vector<Node*> out;
    std::set<Node*> seen;
    for (Node* n : all) {
        if (seen.count(n)) continue;
        for (const Chain& ch : chains) {
            if (chain_matches(n, ch)) {
                out.push_back(n);
                seen.insert(n);
                break;
            }
        }
    }
    return out;
}

Node* select_one(Node* root, const std::string& selector) {
    auto hits = select(root, selector);
    return hits.empty() ? nullptr : hits.front();
}

} // namespace jsproto
