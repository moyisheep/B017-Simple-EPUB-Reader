// JsChapter.cpp — 章节 JS 执行与 DOM 回写
//
// 复用 jsproto 已验证的 JsEngine / JsBindings / mini-DOM（同一 quickjs-ng 沙箱）。
// 主项目侧只新增这一层适配：
//   1) 快速判定是否有 <script>，无脚本时原样返回（绝大多数章节零开销、零渲染差异）；
//   2) 有脚本时把 HTML 解析成 mini-DOM，保留原始标签片段以便序列化保真；
//   3) 逐段 eval（初始脚本 2s / 回调 500ms 看门狗、64MB 内存墙）；
//   4) 泵一轮到期定时器，让 setTimeout(0) 生效；
//   5) 把 JS 对 textContent/className/style.* 的修改重建进 HTML，交给 litehtml。
// 沙箱不注册文件/网络/进程绑定；脚本错误不致命，阅读器继续渲染。
#include "JsChapter.h"

#include "js_engine.h"
#include "js_bindings.h"
#include "mini_dom.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace srjs {
namespace {

using jsproto::Node;
using jsproto::NodePtr;

struct ElemInfo {
    std::string tag;
    std::vector<std::string> attr_frags;   // 原始属性片段（含前导空格），保真用
    bool self_closing = false;
    std::string raw_close;                 // 实际闭合标签，缺省 "</tag>"
};

struct Parsed {
    NodePtr root;
    std::vector<std::string> scripts;
    std::map<Node*, ElemInfo> infos;
    std::map<Node*, std::string> raw_text;
};

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool is_void_element(const std::string& tag) {
    static const char* const kVo[] = {
        "area", "base", "br", "col", "embed", "hr", "img", "input",
        "link", "meta", "param", "source", "track", "wbr"
    };
    for (const char* v : kVo) if (tag == v) return true;
    return false;
}

// 返回 '>' 下标，跳过引号内的 '>'
size_t find_tag_end(const std::string& s, size_t from) {
    char quote = 0;
    for (size_t k = from; k < s.size(); ++k) {
        const char c = s[k];
        if (quote) { if (c == quote) quote = 0; }
        else if (c == '"' || c == '\'') quote = c;
        else if (c == '>') return k;
    }
    return std::string::npos;
}

size_t find_ci(const std::string& hay, const std::string& needle, size_t from) {
    if (needle.empty()) return from;
    for (size_t k = from; k + needle.size() <= hay.size(); ++k) {
        bool ok = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(hay[k + j])));
            const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(needle[j])));
            if (a != b) { ok = false; break; }
        }
        if (ok) return k;
    }
    return std::string::npos;
}

bool has_script_tag(const std::string& html) {
    return find_ci(html, "<script", 0) != std::string::npos;
}

void parse_style(const std::string& value, std::map<std::string, std::string>& out) {
    size_t pos = 0;
    while (pos < value.size()) {
        const size_t semi = value.find(';', pos);
        const size_t end = (semi == std::string::npos) ? value.size() : semi;
        const std::string decl = trim(value.substr(pos, end - pos));
        const size_t colon = decl.find(':');
        if (colon != std::string::npos) {
            const std::string key = trim(decl.substr(0, colon));
            const std::string val = trim(decl.substr(colon + 1));
            if (!key.empty()) out[key] = val;
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
}

// JS 侧用 camelCase（style.fontSize），CSS 需要 kebab-case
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

std::string escape_attr(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '"': out += "&quot;"; break;
        case '<': out += "&lt;"; break;
        default:  out += c; break;
        }
    }
    return out;
}

std::string escape_text(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default:  out += c; break;
        }
    }
    return out;
}

std::string attr_name_of_frag(const std::string& frag) {
    const size_t b = frag.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    size_t e = b;
    while (e < frag.size() && !std::isspace(static_cast<unsigned char>(frag[e])) &&
           frag[e] != '=' && frag[e] != '/') ++e;
    return lower(frag.substr(b, e - b));
}

void append_raw_text(Node* parent, const std::string& raw,
                     std::map<Node*, std::string>& raw_text) {
    if (raw.empty()) return;
    auto n = jsproto::create_text(raw);
    raw_text[n.get()] = raw;
    jsproto::append(parent, std::move(n));
}

// 解析属性片段：返回 (name, value, has_value)
struct Attr { std::string name, value, frag; };
std::vector<Attr> parse_attrs(const std::string& inside, size_t p) {
    std::vector<Attr> out;
    while (p < inside.size()) {
        while (p < inside.size() && std::isspace(static_cast<unsigned char>(inside[p]))) ++p;
        if (p >= inside.size()) break;
        const size_t start = p;
        size_t ne = p;
        while (ne < inside.size() && !std::isspace(static_cast<unsigned char>(inside[ne])) &&
               inside[ne] != '=') ++ne;
        Attr a;
        a.name = lower(inside.substr(p, ne - p));
        p = ne;
        while (p < inside.size() && std::isspace(static_cast<unsigned char>(inside[p]))) ++p;
        if (p < inside.size() && inside[p] == '=') {
            ++p;
            while (p < inside.size() && std::isspace(static_cast<unsigned char>(inside[p]))) ++p;
            if (p < inside.size() && (inside[p] == '"' || inside[p] == '\'')) {
                const char q = inside[p++];
                const size_t vs = p;
                while (p < inside.size() && inside[p] != q) ++p;
                a.value = inside.substr(vs, p - vs);
                if (p < inside.size()) ++p;
            } else {
                const size_t vs = p;
                while (p < inside.size() && !std::isspace(static_cast<unsigned char>(inside[p]))) ++p;
                a.value = inside.substr(vs, p - vs);
            }
        }
        a.frag = " " + inside.substr(start, p - start);
        if (!a.name.empty()) out.push_back(std::move(a));
    }
    return out;
}

Parsed parse_html(const std::string& html) {
    Parsed pd;
    pd.root = std::make_unique<Node>();
    pd.root->tag = "#document";

    std::vector<Node*> stack{pd.root.get()};
    size_t i = 0;
    while (i < html.size()) {
        if (html[i] != '<') {
            const size_t j = html.find('<', i);
            const size_t end = (j == std::string::npos) ? html.size() : j;
            append_raw_text(stack.back(), html.substr(i, end - i), pd.raw_text);
            i = end;
            continue;
        }

        // 注释 / DOCTYPE / 处理指令：原样作为文本保留
        if (html.compare(i, 4, "<!--") == 0) {
            const size_t e = html.find("-->", i + 4);
            const size_t end = (e == std::string::npos) ? html.size() : e + 3;
            append_raw_text(stack.back(), html.substr(i, end - i), pd.raw_text);
            i = end;
            continue;
        }
        if (i + 1 < html.size() && (html[i + 1] == '!' || html[i + 1] == '?')) {
            const size_t e = html.find('>', i + 2);
            const size_t end = (e == std::string::npos) ? html.size() : e + 1;
            append_raw_text(stack.back(), html.substr(i, end - i), pd.raw_text);
            i = end;
            continue;
        }

        // 闭合标签
        if (i + 1 < html.size() && html[i + 1] == '/') {
            const size_t e = html.find('>', i + 2);
            if (e == std::string::npos) {
                append_raw_text(stack.back(), html.substr(i), pd.raw_text);
                break;
            }
            const std::string name = lower(trim(html.substr(i + 2, e - i - 2)));
            const std::string raw_close = html.substr(i, e + 1 - i);
            for (size_t k = stack.size(); k > 1; --k) {
                if (stack[k - 1]->tag == name) {
                    pd.infos[stack[k - 1]].raw_close = raw_close;
                    stack.resize(k - 1);
                    break;
                }
            }
            i = e + 1;
            continue;
        }

        const size_t e = find_tag_end(html, i + 1);
        if (e == std::string::npos) {
            append_raw_text(stack.back(), html.substr(i), pd.raw_text);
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
               inside[p] != '/') ++p;
        const std::string tag = lower(inside.substr(ns, p - ns));
        if (tag.empty()) {
            append_raw_text(stack.back(), html.substr(i, e + 1 - i), pd.raw_text);
            i = e + 1;
            continue;
        }

        // <script>：收集代码，不进 DOM（执行后从输出 HTML 中移除）
        if (tag == "script") {
            if (self_closing) { i = e + 1; continue; }  // 外链自闭合：由 preprocess_js 内联，跳过
            const size_t close = find_ci(html, "</script", e + 1);
            const size_t body_end = (close == std::string::npos) ? html.size() : close;
            pd.scripts.push_back(html.substr(e + 1, body_end - (e + 1)));
            if (close == std::string::npos) { i = html.size(); }
            else {
                const size_t gt = html.find('>', close);
                i = (gt == std::string::npos) ? html.size() : gt + 1;
            }
            continue;
        }

        std::vector<Attr> attrs = parse_attrs(inside, p);
        auto node = jsproto::create_element(tag);
        Node* raw = node.get();
        ElemInfo info;
        info.tag = tag;
        info.self_closing = self_closing;
        info.raw_close = "</" + tag + ">";
        for (const auto& a : attrs) {
            info.attr_frags.push_back(a.frag);
            if (a.name == "id") raw->id = a.value;
            else if (a.name == "class") raw->set_class_name(a.value);
            else if (a.name == "style") parse_style(a.value, raw->style);
            else raw->attrs[a.name] = a.value;
        }
        pd.infos[raw] = std::move(info);
        jsproto::append(stack.back(), std::move(node));
        if (!self_closing && !is_void_element(tag)) stack.push_back(raw);
        i = e + 1;
    }
    return pd;
}

std::string style_decl(const std::map<std::string, std::string>& style) {
    std::string out;
    for (const auto& kv : style) {
        if (kv.second.empty()) continue;
        if (!out.empty()) out += "; ";
        out += css_key(kv.first) + ": " + kv.second;
    }
    return out;
}

std::string rebuild_open(const Node* n, const ElemInfo& info) {
    std::string out = "<" + n->tag;
    bool done_id = false, done_class = false, done_style = false;
    const std::string cls = n->class_name();
    const std::string stl = style_decl(n->style);
    for (const auto& frag : info.attr_frags) {
        const std::string name = attr_name_of_frag(frag);
        if (name == "id") {
            done_id = true;
            if (!n->id.empty()) out += " id=\"" + escape_attr(n->id) + "\"";
        } else if (name == "class") {
            done_class = true;
            if (!cls.empty()) out += " class=\"" + escape_attr(cls) + "\"";
        } else if (name == "style") {
            done_style = true;
            if (!stl.empty()) out += " style=\"" + escape_attr(stl) + "\"";
        } else {
            out += frag;   // 未触碰的属性原样保留
        }
    }
    if (!done_id && !n->id.empty()) out += " id=\"" + escape_attr(n->id) + "\"";
    if (!done_class && !cls.empty()) out += " class=\"" + escape_attr(cls) + "\"";
    if (!done_style && !stl.empty()) out += " style=\"" + escape_attr(stl) + "\"";
    out += info.self_closing ? "/>" : ">";
    return out;
}

std::string serialize(const Parsed& pd, const Node* n) {
    if (n->is_text()) {
        auto it = pd.raw_text.find(const_cast<Node*>(n));
        if (it != pd.raw_text.end() && it->second == n->text) return n->text;
        return escape_text(n->text);
    }
    if (n->tag == "#document") {
        std::string out;
        for (const auto& c : n->children) out += serialize(pd, c.get());
        return out;
    }
    auto it = pd.infos.find(const_cast<Node*>(n));
    if (it == pd.infos.end()) return {};
    const ElemInfo& info = it->second;
    std::string out = rebuild_open(n, info);
    if (info.self_closing || is_void_element(n->tag)) return out;
    for (const auto& c : n->children) out += serialize(pd, c.get());
    out += info.raw_close;
    return out;
}

} // namespace

ChapterResult run_chapter_scripts(const std::string& html, bool enable) {
    ChapterResult r;
    r.html = html;
    if (!enable || !has_script_tag(html)) return r;   // 无脚本：零解析、零渲染差异

    Parsed pd = parse_html(html);
    if (pd.scripts.empty()) return r;
    r.script_count = pd.scripts.size();

    jsproto::JsEngine engine;
    if (!engine.init()) {
        r.error = engine.last_error();
        r.html = serialize(pd, pd.root.get());   // 仍移除脚本文本，避免当正文显示
        return r;
    }

    jsproto::JsBindings bindings(engine);
    if (!bindings.register_all(engine.ctx(), pd.root.get())) {
        r.error = engine.last_error();
        r.html = serialize(pd, pd.root.get());
        return r;
    }

    r.executed = true;
    for (std::size_t k = 0; k < pd.scripts.size(); ++k) {
        if (!engine.eval(pd.scripts[k], "<script>")) {
            r.error = engine.last_error();
            break;   // 后续脚本不再执行，但继续渲染已生效的 DOM 修改
        }
    }

    // 泵一轮到期定时器：让 setTimeout(fn, 0) / setInterval 的首批回调生效。
    // 长延时回调随引擎销毁而丢弃（后续批次收敛到 VirtualDoc worker 的 cv 超时）。
    for (int round = 0; round < 8 && bindings.pending_timers() > 0; ++round) {
        if (bindings.pump_timers() == 0) break;
    }

    r.console_lines = engine.console_log.size();
    if (r.error.empty() && !engine.last_error().empty()) r.error = engine.last_error();
    r.html = serialize(pd, pd.root.get());
    r.changed = (r.html != html);
    return r;
}

} // namespace srjs
