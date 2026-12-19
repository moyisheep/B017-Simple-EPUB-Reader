// JsBrowser.cpp — 见 JsBrowser.h。
#include "JsBrowser.h"

#include "../Platform/DebugLog.h"

#include <quickjs.h>

#include <litehtml/document.h>
#include <litehtml/document_container.h>
#include <litehtml/element.h>
#include <litehtml/el_text.h>
#include <litehtml/html_tag.h>

#include "gumbo.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace srjs2 {
namespace {

using Clock = std::chrono::steady_clock;
using litehtml::element;
using ptr = litehtml::element::ptr;

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string js_string(JSContext* ctx, JSValueConst v) {
    const char* s = JS_ToCString(ctx, v);
    std::string out = s ? s : std::string();
    if (s) JS_FreeCString(ctx, s);
    return out;
}

int64_t js_int(JSContext* ctx, JSValueConst v) {
    int64_t n = 0;
    JS_ToInt64(ctx, &n, v);
    return n;
}

void esc_text(std::string& out, const std::string& s) {
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default: out.push_back(c);
        }
    }
}

void esc_attr(std::string& out, const std::string& s) {
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(c);
        }
    }
}

bool is_void_tag(const std::string& t) {
    return t == "br" || t == "img" || t == "hr" || t == "meta" || t == "link" ||
           t == "input" || t == "area" || t == "base" || t == "col" || t == "embed" ||
           t == "source" || t == "track" || t == "wbr";
}

struct Engine;
// <style> 原文按文档顺序回填（el_style 树内取不到 CSS 文本，见 serialize_node）。
// 仅在 UI 线程序列化重建时使用；worker 不序列化，无跨线程共享。
const std::vector<std::string>* style_src = nullptr;
size_t style_idx = 0;
std::vector<std::string> extract_style_blocks(const std::string& html);

void serialize_node(const ptr& el, std::string& out, int depth);

void serialize_children(const ptr& el, std::string& out, int depth) {
    if (!el) return;
    for (const auto& c : el->children()) serialize_node(c, out, depth + 1);
}

void serialize_node(const ptr& el, std::string& out, int depth) {
    if (!el || depth > 256) return;
    if (el->is_text()) {
        std::string t;
        el->get_text(t);
        esc_text(out, t);
        return;
    }
    if (el->is_comment()) return;
    const char* tagC = el->get_tagName();
    if (!tagC || !*tagC) return;
    const std::string tag = lower(tagC);
    if (tag == "script") return;   // 已执行，不进入重建文档
    if (tag == "style") {
        // el_style 把文本存在私有 m_children（children() 恒空、get_text 基类空实现），
        // litehtml 树内取不到 CSS 文本；从原始 HTML 按序回填第 N 个 <style> 块原文，
        // 既保内容又不做 HTML 转义（esc_text 会转义 `>`，破坏子选择器）。
        if (style_src && style_idx < style_src->size()) {
            out += "<style>";
            out += (*style_src)[style_idx];
            out += "</style>";
        } else {
            out += "<style></style>";
        }
        ++style_idx;
        return;
    }
    out += '<';
    out += tag;
    if (auto* ht = dynamic_cast<litehtml::html_tag*>(el.get())) {
        for (const auto& kv : ht->attrs()) {
            out += ' ';
            out += kv.first;
            out += "=\"";
            esc_attr(out, kv.second);
            out += '"';
        }
    }
    out += '>';
    if (is_void_tag(tag)) return;
    serialize_children(el, out, depth);
    out += "</";
    out += tag;
    out += '>';
}

// ---- 脚本提取（保持文档顺序） ----
struct ScriptSrc {
    std::string code;
    std::string name;
    std::string href;
    bool external = false;
    bool module = false;
};

size_t find_ci(const std::string& hay, const std::string& needle, size_t from) {
    if (needle.empty()) return std::string::npos;
    const std::string ln = lower(needle);
    for (size_t i = from; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (size_t k = 0; k < needle.size(); ++k) {
            if (std::tolower(static_cast<unsigned char>(hay[i + k])) !=
                static_cast<unsigned char>(ln[k])) { ok = false; break; }
        }
        if (ok) return i;
    }
    return std::string::npos;
}

std::map<std::string, std::string> parse_tag_attrs(const std::string& s, size_t begin, size_t end) {
    std::map<std::string, std::string> out;
    size_t i = begin;
    while (i < end) {
        while (i < end && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= end) break;
        size_t ns = i;
        while (i < end && s[i] != '=' && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        std::string name = lower(s.substr(ns, i - ns));
        while (i < end && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        std::string val;
        if (i < end && s[i] == '=') {
            ++i;
            while (i < end && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            if (i < end && (s[i] == '"' || s[i] == '\'')) {
                const char q = s[i++];
                const size_t vs = i;
                while (i < end && s[i] != q) ++i;
                val = s.substr(vs, i - vs);
                if (i < end) ++i;
            } else {
                const size_t vs = i;
                while (i < end && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
                val = s.substr(vs, i - vs);
            }
        }
        if (!name.empty()) out[name] = val;
    }
    return out;
}

std::vector<ScriptSrc> collect_scripts(const std::string& html) {
    std::vector<ScriptSrc> out;
    size_t from = 0;
    while (true) {
        const size_t o = find_ci(html, "<script", from);
        if (o == std::string::npos) break;
        // 找开标签 '>'（引号内不截断）
        size_t k = o + 7;
        char quote = 0;
        for (; k < html.size(); ++k) {
            const char c = html[k];
            if (quote) { if (c == quote) quote = 0; }
            else if (c == '"' || c == '\'') quote = c;
            else if (c == '>') break;
        }
        if (k >= html.size()) break;
        const auto attrs = parse_tag_attrs(html, o + 7, k);
        const size_t open_end = k + 1;
        const size_t close = find_ci(html, "</script>", open_end);
        const size_t body_end = (close == std::string::npos) ? html.size() : close;

        std::string type = lower(attrs.count("type") ? attrs.at("type") : std::string());
        const bool module = type.find("module") != std::string::npos;
        const bool js_type = type.empty() || module ||
            type.find("javascript") != std::string::npos || type.find("ecmascript") != std::string::npos;
        if (js_type) {
            ScriptSrc src;
            src.module = module;
            if (attrs.count("src") && !attrs.at("src").empty()) {
                src.external = true;
                src.href = attrs.at("src");
                src.name = src.href;
            } else {
                src.code = html.substr(open_end, body_end - open_end);
                src.name = "inline";
            }
            out.push_back(std::move(src));
        }
        from = (close == std::string::npos) ? html.size() : close + 9;
    }
    return out;
}

std::vector<std::string> extract_style_blocks(const std::string& html) {
    std::vector<std::string> out;
    size_t from = 0;
    while (true) {
        const size_t o = find_ci(html, "<style", from);
        if (o == std::string::npos) break;
        const size_t k = html.find('>', o + 6);
        if (k == std::string::npos) break;
        const size_t close = find_ci(html, "</style>", k + 1);
        const size_t body_end = (close == std::string::npos) ? html.size() : close;
        out.push_back(html.substr(k + 1, body_end - k - 1));
        from = (close == std::string::npos) ? html.size() : close + 8;
    }
    return out;
}

// ---- 引擎状态 ----
struct Engine {
    litehtml::document* doc = nullptr;
    JSRuntime* rt = nullptr;
    JSContext* ctx = nullptr;
    JSValue global = JS_UNDEFINED;
    std::string source_html;
    RunOptions opts;
    RunResult* result = nullptr;
    bool dirty = false;
    bool suppress = false;             // 初始脚本阶段屏蔽 DOM 写（仅注册监听器）
    std::atomic<bool> in_use{false};   // 事件派发中：禁止跨线程析构
    Clock::time_point deadline = Clock::time_point::max();
    Clock::time_point hard_deadline = Clock::time_point::max();  // 整轮执行总截止
    int module_loads = 0;

    std::map<int64_t, ptr> els;
    int64_t next_handle = 1;
    std::unordered_map<const element*, int64_t> rev;

    struct Timer {
        JSValue fn = JS_UNDEFINED;
        Clock::time_point due;
        int64_t interval_ms = 0;
        bool cancelled = false;   // 回调内 clearInterval(self) 也要生效
    };
    std::vector<Timer> timers;

    std::unordered_map<const element*, std::map<std::string, std::string>> styles;
    int inline_seq = 0;   // 内联 module 脚本的合成模块名序号
    // J5：本轮 DOM 写触碰的子树根（append/insert/innerHTML/textContent 的父元素）。
    // reflow 时对这些子树做 finalize 序样式初始化；全树级联刷新另行统一做。
    std::vector<ptr> touched;

    int64_t reg(const ptr& el) {
        if (!el) return -1;
        const auto it = rev.find(el.get());
        if (it != rev.end()) return it->second;
        if (static_cast<int>(els.size()) >= opts.max_nodes) return -1;
        const int64_t h = next_handle++;
        els[h] = el;
        rev[el.get()] = h;
        return h;
    }
    ptr by_handle(int64_t h) const {
        const auto it = els.find(h);
        return it == els.end() ? nullptr : it->second;
    }
    void begin_hard_budget(int ms) {
        hard_deadline = Clock::now() + std::chrono::milliseconds(ms);
    }
    void clear_hard_budget() { hard_deadline = Clock::time_point::max(); }
    void set_deadline(int ms) {
        const auto d = Clock::now() + std::chrono::milliseconds(ms);
        deadline = d < hard_deadline ? d : hard_deadline;
    }
    void clear_deadline() { deadline = Clock::time_point::max(); }
    void touch(const ptr& el) {
        dirty = true;
        if (el) touched.push_back(el);
    }
};

Engine& eng(JSContext* ctx) { return *static_cast<Engine*>(JS_GetContextOpaque(ctx)); }

int interrupt_cb(JSRuntime*, void* opaque) {
    auto* e = static_cast<Engine*>(opaque);
    return Clock::now() > e->deadline ? 1 : 0;
}

// ---- ES module 本地 import ----
// 模块名统一为 "sr:/<路径>"，路径相对章节目录（与 RunOptions::resolver 的 href 口径一致）；
// import 说明符按导入方模块 URL 解析（./ ../ 与 /），再交给宿主 resolver 取源码。
std::string normalize_module_path(const std::string& path) {
    std::vector<std::string> segs;
    size_t i = 0;
    while (true) {
        const size_t j = path.find('/', i);
        const std::string seg =
            path.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (seg == "..") {
            if (!segs.empty()) segs.pop_back();
        } else if (!seg.empty() && seg != ".") {
            segs.push_back(seg);
        }
        if (j == std::string::npos) break;
        i = j + 1;
    }
    std::string out;
    for (const auto& s : segs) {
        out += '/';
        out += s;
    }
    return out.empty() ? std::string("/") : out;
}

std::string module_name_of(const std::string& path) {
    return "sr:" + normalize_module_path(path);
}

char* module_normalize_cb(JSContext* ctx, const char* base_name, const char* module_name,
                          void*) {
    std::string spec = module_name ? module_name : "";
    const size_t cut = spec.find_first_of("?#");
    if (cut != std::string::npos) spec.erase(cut);
    std::string path;
    if (spec.rfind("sr:", 0) == 0) {
        path = spec.substr(3);
    } else if (!spec.empty() && spec[0] == '/') {
        path = spec;
    } else {
        std::string base = base_name ? base_name : "sr:/";
        if (base.rfind("sr:", 0) == 0) base = base.substr(3);
        const size_t slash = base.find_last_of('/');
        const std::string dir = (slash == std::string::npos) ? std::string() : base.substr(0, slash + 1);
        path = dir + spec;
    }
    const std::string name = module_name_of(path);
    char* out = static_cast<char*>(js_malloc(ctx, name.size() + 1));
    if (!out) return nullptr;
    std::memcpy(out, name.c_str(), name.size() + 1);
    return out;
}

JSModuleDef* module_loader_cb(JSContext* ctx, const char* module_name, void* opaque) {
    auto* e = static_cast<Engine*>(opaque);
    std::string name = module_name ? module_name : "";
    if (name.rfind("sr:", 0) != 0) {
        JS_ThrowReferenceError(ctx, "unsupported module scheme '%s'", name.c_str());
        return nullptr;
    }
    std::string path = name.substr(3);
    while (!path.empty() && path.front() == '/') path.erase(0, 1);
    std::string code;
    if (!path.empty() && e && ++e->module_loads > 64) {
        JS_ThrowInternalError(ctx, "module import limit exceeded");
        return nullptr;
    }
    if (path.empty() || !e || !e->opts.resolver || !e->opts.resolver(path, code) ||
        code.empty()) {
        JS_ThrowReferenceError(ctx, "could not load module '%s'", path.c_str());
        return nullptr;
    }
    // COMPILE_ONLY 返回 JS_TAG_MODULE 值（引用计数 2：创建 1 + 返回 dup 1）。
    // FreeValue 后剩 1，由 ctx->loaded_modules 列表持有，随上下文销毁统一回收；
    // 依赖模块在 js_resolve_module 内按名查找复用，不会重复编译。
    JSValue fv = JS_Eval(ctx, code.data(), code.size(), name.c_str(),
                         JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(fv)) return nullptr;
    auto* m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(fv));
    JS_FreeValue(ctx, fv);   // 释放编译句柄，模块本体留在 loaded_modules
    return m;
}

void take_exception(Engine& e) {
    if (!JS_HasException(e.ctx)) return;
    JSContext* ctx = e.ctx;
    JSValue exc = JS_GetException(ctx);
    std::string msg;
    if (JS_IsError(ctx, exc)) {
        JSValue m = JS_GetPropertyStr(ctx, exc, "message");
        msg = js_string(ctx, m);
        JS_FreeValue(ctx, m);
        JSValue st = JS_GetPropertyStr(ctx, exc, "stack");
        const std::string stack = js_string(ctx, st);
        JS_FreeValue(ctx, st);
        if (!stack.empty()) msg += "\n" + stack;
    } else {
        msg = js_string(ctx, exc);
    }
    JS_FreeValue(ctx, exc);
    if (e.result && e.result->error.empty())
        e.result->error = msg.empty() ? "<js exception>" : msg;
}

void drain_jobs(Engine& e, int max_jobs = 4096) {
    JSContext* pctx = nullptr;
    while (max_jobs-- > 0 && JS_IsJobPending(JS_GetRuntime(e.ctx))) {
        if (Clock::now() >= e.hard_deadline) break;
        e.set_deadline(e.opts.callback_budget_ms);
        if (JS_ExecutePendingJob(JS_GetRuntime(e.ctx), &pctx) <= 0) {
            take_exception(e);
            e.clear_deadline();
            break;
        }
        e.clear_deadline();
    }
}

// ---- 样式（inline style 合并；序列化回 style 属性） ----
std::map<std::string, std::string>& style_of(Engine& e, element* el) {
    auto it = e.styles.find(el);
    if (it != e.styles.end()) return it->second;
    auto& m = e.styles[el];
    if (auto* ht = dynamic_cast<litehtml::html_tag*>(el)) {
        const char* s = ht->get_attr("style");
        std::string txt = s ? s : "";
        size_t pos = 0;
        while (pos < txt.size()) {
            const size_t semi = txt.find(';', pos);
            const std::string item = txt.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
            const size_t colon = item.find(':');
            if (colon != std::string::npos) {
                std::string name = lower(item.substr(0, colon));
                std::string val = item.substr(colon + 1);
                while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) name.erase(name.begin());
                while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.pop_back();
                while (!val.empty() && std::isspace(static_cast<unsigned char>(val.front()))) val.erase(val.begin());
                while (!val.empty() && std::isspace(static_cast<unsigned char>(val.back()))) val.pop_back();
                if (!name.empty()) m[name] = val;
            }
            if (semi == std::string::npos) break;
            pos = semi + 1;
        }
    }
    return m;
}

void apply_style(Engine& e, element* el, const std::map<std::string, std::string>& m) {
    auto* ht = dynamic_cast<litehtml::html_tag*>(el);
    if (!ht) return;
    std::string joined;
    for (const auto& kv : m) {
        if (!joined.empty()) joined += ';';
        joined += kv.first;
        joined += ':';
        joined += kv.second;
    }
    ht->set_attr("style", joined.c_str());
    e.dirty = true;   // 属性级变更：全树 refresh 即可，无需子树初始化
}

// ---- 原生函数 ----
JSValue js_by_id(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    if (argc < 1 || !e.doc) return JS_NewInt64(ctx, -1);
    const std::string id = js_string(ctx, argv[0]);
    std::vector<ptr> stack{e.doc->root()};
    while (!stack.empty()) {
        ptr el = stack.back();
        stack.pop_back();
        if (!el) continue;
        if (!el->is_text() && !el->is_comment()) {
            const char* v = el->get_attr("id");
            if (v && id == v) return JS_NewInt64(ctx, e.reg(el));
        }
        for (const auto& c : el->children()) stack.push_back(c);
    }
    return JS_NewInt64(ctx, -1);
}

JSValue js_query(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    if (argc < 2 || !e.doc) return JS_UNDEFINED;
    const int64_t root_h = js_int(ctx, argv[0]);
    const std::string sel = js_string(ctx, argv[1]);
    const bool all = argc > 2 ? (JS_ToBool(ctx, argv[2]) == 1) : false;
    // 句柄 0 = Document（prelude 里 DOC.__h=0）：与 -1 同走文档根。
    // 此前 0 走 by_handle 查不到 → document.querySelector 恒 null（module 冒烟 PENDING 根因）。
    ptr root = root_h <= 0 ? e.doc->root() : e.by_handle(root_h);
    if (!root || sel.empty()) return all ? JS_NewArray(ctx) : JS_NewInt64(ctx, -1);
    litehtml::elements_list hits;
    try {
        hits = root->select_all(sel);
    } catch (...) {
        return all ? JS_NewArray(ctx) : JS_NewInt64(ctx, -1);
    }
    if (!all) {
        return JS_NewInt64(ctx, hits.empty() ? -1 : e.reg(hits.front()));
    }
    JSValue arr = JS_NewArray(ctx);
    uint32_t i = 0;
    for (const auto& h : hits) {
        JS_SetPropertyUint32(ctx, arr, i++, JS_NewInt64(ctx, e.reg(h)));
    }
    return arr;
}

JSValue js_tag(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el) return JS_UNDEFINED;
    const char* t = el->get_tagName();
    return JS_NewString(ctx, t ? lower(t).c_str() : "");
}

JSValue js_attr(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 2) return JS_UNDEFINED;
    const std::string name = lower(js_string(ctx, argv[1]));
    const char* v = el->get_attr(name.c_str());
    return v ? JS_NewString(ctx, v) : JS_UNDEFINED;
}

// 脚本 / innerHTML 不可写入内部命令面（sr://）或脚本 URL。
bool is_forbidden_script_url(const std::string& v) {
    size_t i = 0;
    while (i < v.size() && static_cast<unsigned char>(v[i]) <= ' ') ++i;
    const std::string s = lower(v.substr(i));
    return s.rfind("sr://", 0) == 0 || s.rfind("javascript:", 0) == 0 ||
           s.rfind("vbscript:", 0) == 0 || s.rfind("data:text/html", 0) == 0;
}

JSValue js_set_attr(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 3) return JS_UNDEFINED;
    const std::string name = lower(js_string(ctx, argv[1]));
    const std::string val = js_string(ctx, argv[2]);
    if (e.suppress) return JS_UNDEFINED;
    if ((name == "href" || name == "xlink:href" || name == "src" ||
         name == "action" || name == "formaction") && is_forbidden_script_url(val))
        return JS_UNDEFINED;
    el->set_attr(name.c_str(), val.c_str());
    e.touch(el);
    return JS_UNDEFINED;
}

JSValue js_has_attr(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 2) return JS_FALSE;
    const std::string name = lower(js_string(ctx, argv[1]));
    return JS_NewBool(ctx, el->get_attr(name.c_str()) != nullptr);
}

JSValue js_remove_attr(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 2) return JS_UNDEFINED;
    const std::string name = lower(js_string(ctx, argv[1]));
    if (e.suppress) return JS_UNDEFINED;
    el->remove_attr(name.c_str());
    e.touch(el);
    return JS_UNDEFINED;
}

JSValue js_text(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el) return JS_UNDEFINED;
    std::string t;
    el->get_text(t);
    return JS_NewStringLen(ctx, t.data(), t.size());
}

JSValue js_set_text(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 2) return JS_UNDEFINED;
    const std::string text = js_string(ctx, argv[1]);
    if (e.suppress) return JS_UNDEFINED;
    auto doc = el->get_document();
    if (!doc || el->is_text()) { e.dirty = true; return JS_UNDEFINED; }
    el->clearRecursive();
    auto tn = std::make_shared<litehtml::el_text>(text.c_str(), doc);
    el->appendChild(tn);
    e.touch(el);
    return JS_UNDEFINED;
}

JSValue js_inner_html(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el) return JS_UNDEFINED;
    std::string out;
    serialize_children(el, out, 0);
    return JS_NewStringLen(ctx, out.data(), out.size());
}

// ---- innerHTML 片段：gumbo 解析 → litehtml 元素树 ----
void collect_frag(const Engine& e, const GumboNode* n, std::vector<ptr>& out);

ptr build_frag_element(const Engine& e, const GumboNode* n) {
    if (!n || n->type != GUMBO_NODE_ELEMENT || !e.doc) return nullptr;
    const GumboElement* gel = &n->v.element;
    if (gel->tag == GUMBO_TAG_SCRIPT) return nullptr;   // innerHTML 插入的脚本不执行
    std::string tag = gumbo_normalized_tagname(gel->tag);
    if (tag.empty()) {
        std::string orig;
        for (unsigned i = 0; i < gel->original_tag.length; ++i)
            orig.push_back(gel->original_tag.data[i]);
        tag = lower(orig);
    }
    if (tag.empty()) return nullptr;
    litehtml::string_map attrs;
    for (unsigned i = 0; i < gel->attributes.length; ++i) {
        auto* a = static_cast<GumboAttribute*>(gel->attributes.data[i]);
        if (a && a->name) {
            std::string name = lower(a->name);
            const std::string val = a->value ? a->value : "";
            if ((name == "href" || name == "xlink:href" || name == "src" ||
                 name == "action" || name == "formaction") && is_forbidden_script_url(val))
                continue;
            attrs[name] = val;
        }
    }
    auto el = e.doc->create_element(tag.c_str(), attrs);
    if (!el) return nullptr;
    std::vector<ptr> kids;
    for (unsigned i = 0; i < gel->children.length; ++i)
        collect_frag(e, static_cast<const GumboNode*>(gel->children.data[i]), kids);
    for (auto& k : kids) if (k) el->appendChild(k);
    return el;
}

void collect_frag(const Engine& e, const GumboNode* n, std::vector<ptr>& out) {
    if (!n || !n->type) return;
    if (n->type == GUMBO_NODE_ELEMENT) {
        auto el = build_frag_element(e, n);
        if (el) out.push_back(std::move(el));
        return;
    }
    if (n->type == GUMBO_NODE_TEXT || n->type == GUMBO_NODE_WHITESPACE ||
        n->type == GUMBO_NODE_CDATA) {
        const char* text = n->v.text.text;
        if (text && *text) {
            auto doc = e.doc && e.doc->root() ? e.doc->root()->get_document() : nullptr;
            if (doc) out.push_back(std::make_shared<litehtml::el_text>(text, doc));
        }
    }
    // GUMBO_NODE_COMMENT 丢弃
}

// RAII wrapper for GumboOutput to ensure proper cleanup
struct GumboOutputGuard {
    GumboOutput* output = nullptr;
    explicit GumboOutputGuard(GumboOutput* o = nullptr) : output(o) {}
    ~GumboOutputGuard() { if (output) gumbo_destroy_output(&kGumboDefaultOptions, output); }
    GumboOutputGuard(const GumboOutputGuard&) = delete;
    GumboOutputGuard& operator=(const GumboOutputGuard&) = delete;
    GumboOutputGuard(GumboOutputGuard&& other) noexcept : output(other.output) { other.output = nullptr; }
    GumboOutputGuard& operator=(GumboOutputGuard&& other) noexcept {
        if (this != &other) {
            if (output) gumbo_destroy_output(&kGumboDefaultOptions, output);
            output = other.output;
            other.output = nullptr;
        }
        return *this;
    }
};

std::vector<ptr> parse_fragment(const Engine& e, const std::string& frag) {
    std::vector<ptr> out;
    if (!e.doc || frag.empty()) return out;
    const std::string wrapped =
        "<html><body><div id=\"__sr_frag_root\">" + frag + "</div></body></html>";
    GumboOutput* g = gumbo_parse(wrapped.c_str());
    GumboOutputGuard guard{g};
    if (!g) return out;
    std::vector<const GumboNode*> stack;
    if (g->root) stack.push_back(g->root);   // gumbo: root = <html> 元素
    const GumboNode* host = nullptr;
    while (!stack.empty()) {
        const GumboNode* n = stack.back();
        stack.pop_back();
        if (!n || n->type != GUMBO_NODE_ELEMENT) continue;
        const GumboElement* gel = &n->v.element;
        for (unsigned i = 0; i < gel->attributes.length; ++i) {
            auto* a = static_cast<GumboAttribute*>(gel->attributes.data[i]);
            if (a && a->name && std::string(a->name) == "id" && a->value &&
                std::string(a->value) == "__sr_frag_root") {
                host = n;
                break;
            }
        }
        if (host) break;
        for (unsigned i = 0; i < gel->children.length; ++i)
            stack.push_back(static_cast<GumboNode*>(gel->children.data[i]));
    }
    if (host) {
        const GumboElement* hg = &host->v.element;
        for (unsigned i = 0; i < hg->children.length; ++i)
            collect_frag(e, static_cast<const GumboNode*>(hg->children.data[i]), out);
    }
    return out;
}

JSValue js_set_inner_html(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 2) return JS_FALSE;
    if (e.suppress) return JS_TRUE;
    const std::string frag = js_string(ctx, argv[1]);
    if (frag.size() > (256u << 10)) return JS_FALSE;
    auto nodes = parse_fragment(e, frag);
    el->clearRecursive();
    for (auto& n : nodes) if (n) el->appendChild(n);
    e.touch(el);
    return JS_TRUE;
}

// DOM 单父语义 + 祖先环校验：litehtml 的 appendChild 只 push_back，既不从原父摘除，
// 也不拦「把祖先挂到自己子孙下」，后者会让 shared_ptr 子树成环并让递归渲染爆栈。
static bool sr_dom_can_adopt(const litehtml::element::ptr& parent,
                             const litehtml::element::ptr& child) {
    if (!parent || !child || parent == child) return false;
    for (litehtml::element::ptr a = parent; a; a = a->parent())
        if (a == child) return false;
    return true;
}

JSValue js_insert_before(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr parent = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    ptr child = argc > 1 ? e.by_handle(js_int(ctx, argv[1])) : nullptr;
    if (!parent || !child) return JS_FALSE;
    if (e.suppress) return JS_TRUE;
    const int64_t ref_h = argc > 2 ? js_int(ctx, argv[2]) : -1;
    ptr ref = ref_h > 0 ? e.by_handle(ref_h) : nullptr;
    if (!sr_dom_can_adopt(parent, child)) return JS_NewBool(ctx, false);
    if (auto oldp = child->parent()) oldp->removeChild(child);
    const bool ok = parent->insertBefore(child, ref);
    if (ok) { e.touch(parent); e.touched.push_back(child); }
    return JS_NewBool(ctx, ok);
}

JSValue js_append(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr parent = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    ptr child = argc > 1 ? e.by_handle(js_int(ctx, argv[1])) : nullptr;
    if (!parent || !child) return JS_FALSE;
    if (e.suppress) return JS_TRUE;
    if (!sr_dom_can_adopt(parent, child)) return JS_NewBool(ctx, false);
    if (auto oldp = child->parent()) oldp->removeChild(child);   // 移动节点：先摘旧父
    const bool ok = parent->appendChild(child);
    if (ok) { e.touch(parent); e.touched.push_back(child); }
    return JS_NewBool(ctx, ok);
}

JSValue js_remove_child(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr parent = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    ptr child = argc > 1 ? e.by_handle(js_int(ctx, argv[1])) : nullptr;
    if (!parent || !child) return JS_FALSE;
    if (e.suppress) return JS_TRUE;
    const bool ok = parent->removeChild(child);
    if (ok) e.touch(parent);
    return JS_NewBool(ctx, ok);
}

JSValue js_remove_self(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el) return JS_FALSE;
    auto parent = el->parent();
    if (!parent) return JS_FALSE;
    if (e.suppress) return JS_TRUE;
    const bool ok = parent->removeChild(el);
    if (ok) e.touch(parent);
    return JS_NewBool(ctx, ok);
}

JSValue js_create(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    if (!e.doc || argc < 1) return JS_NewInt64(ctx, -1);
    const std::string tag = lower(js_string(ctx, argv[0]));
    litehtml::string_map attrs;
    auto el = e.doc->create_element(tag.c_str(), attrs);
    return JS_NewInt64(ctx, el ? e.reg(el) : -1);
}

JSValue js_create_text(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    if (!e.doc || argc < 1) return JS_NewInt64(ctx, -1);
    auto doc = e.doc->root() ? e.doc->root()->get_document() : nullptr;
    if (!doc) return JS_NewInt64(ctx, -1);
    const std::string text = js_string(ctx, argv[0]);
    auto el = std::make_shared<litehtml::el_text>(text.c_str(), doc);
    return JS_NewInt64(ctx, e.reg(el));
}

JSValue js_parent(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el) return JS_NewInt64(ctx, -1);
    auto p = el->parent();
    return JS_NewInt64(ctx, p ? e.reg(p) : -1);
}

JSValue js_children(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    const bool only_elements = argc > 1 ? (JS_ToBool(ctx, argv[1]) == 1) : true;
    JSValue arr = JS_NewArray(ctx);
    if (!el) return arr;
    uint32_t i = 0;
    for (const auto& c : el->children()) {
        if (!c) continue;
        if (only_elements && (c->is_text() || c->is_comment())) continue;
        JS_SetPropertyUint32(ctx, arr, i++, JS_NewInt64(ctx, e.reg(c)));
    }
    return arr;
}

JSValue js_suppress_on(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    return JS_NewBool(ctx, eng(ctx).suppress);
}

JSValue js_rect(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    JSValue arr = JS_NewArray(ctx);
    if (!el) {
        for (uint32_t i = 0; i < 4; ++i) JS_SetPropertyUint32(ctx, arr, i, JS_NewInt64(ctx, 0));
        return arr;
    }
    const litehtml::position p = el->get_placement();
    JS_SetPropertyUint32(ctx, arr, 0, JS_NewInt64(ctx, static_cast<int64_t>(static_cast<int>(p.x))));
    JS_SetPropertyUint32(ctx, arr, 1, JS_NewInt64(ctx, static_cast<int64_t>(static_cast<int>(p.y))));
    JS_SetPropertyUint32(ctx, arr, 2, JS_NewInt64(ctx, static_cast<int64_t>(static_cast<int>(p.width))));
    JS_SetPropertyUint32(ctx, arr, 3, JS_NewInt64(ctx, static_cast<int64_t>(static_cast<int>(p.height))));
    return arr;
}

JSValue js_style_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 2) return JS_UNDEFINED;
    const std::string name = lower(js_string(ctx, argv[1]));
    auto& m = style_of(e, el.get());
    const auto it = m.find(name);
    return it == m.end() ? JS_UNDEFINED : JS_NewString(ctx, it->second.c_str());
}

JSValue js_style_set(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 3) return JS_UNDEFINED;
    const std::string name = lower(js_string(ctx, argv[1]));
    const std::string val = js_string(ctx, argv[2]);
    if (e.suppress) return JS_UNDEFINED;
    auto& m = style_of(e, el.get());
    if (val.empty()) m.erase(name);
    else m[name] = val;
    apply_style(e, el.get(), m);
    return JS_UNDEFINED;
}

JSValue js_style_remove(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    ptr el = argc > 0 ? e.by_handle(js_int(ctx, argv[0])) : nullptr;
    if (!el || argc < 2) return JS_UNDEFINED;
    const std::string name = lower(js_string(ctx, argv[1]));
    if (e.suppress) return JS_UNDEFINED;
    auto& m = style_of(e, el.get());
    m.erase(name);
    apply_style(e, el.get(), m);
    return JS_UNDEFINED;
}

JSValue js_timer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_NewInt64(ctx, 0);
    int active = 0;
    for (const auto& t : e.timers) if (!JS_IsUndefined(t.fn)) ++active;
    if (active >= e.opts.max_timers) return JS_NewInt64(ctx, 0);
    const int64_t ms = argc > 1 ? std::max<int64_t>(0, js_int(ctx, argv[1])) : 0;
    const bool repeat = argc > 2 ? (JS_ToBool(ctx, argv[2]) == 1) : false;
    Engine::Timer t;
    t.fn = JS_DupValue(ctx, argv[0]);
    t.due = Clock::now() + std::chrono::milliseconds(ms);
    t.interval_ms = repeat ? ms : 0;
    e.timers.push_back(t);
    return JS_NewInt64(ctx, static_cast<int64_t>(e.timers.size()));
}

JSValue js_timer_clear(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    const int64_t id = argc > 0 ? js_int(ctx, argv[0]) : 0;
    if (id >= 1 && id <= static_cast<int64_t>(e.timers.size())) {
        auto& t = e.timers[static_cast<size_t>(id - 1)];
        // 正在执行的回调里 clearInterval(self) 时槽位已被摘成 undefined，
        // 只靠 fn 判断会漏掉取消，定时器会被重新挂回并永不停止。
        t.cancelled = true;
        if (!JS_IsUndefined(t.fn)) {
            JS_FreeValue(ctx, t.fn);
            t.fn = JS_UNDEFINED;
        }
    }
    return JS_UNDEFINED;
}

JSValue js_console(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Engine& e = eng(ctx);
    if (e.result) ++e.result->console_lines;
    (void)argc; (void)argv;
    return JS_UNDEFINED;
}

JSValue js_dirty(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    eng(ctx).dirty = true;
    return JS_UNDEFINED;
}

static const char* kPrelude = R"JS(
(function(g){
'use strict';
const H = new Map();
const EV = new Map();
const OBSERVERS = [];
const SR = g.__sr;  // Host namespace object
function dsKey(p){ return 'data-' + String(p).replace(/[A-Z]/g, m => '-' + m.toLowerCase()); }
function moTypeOk(o, kind){ return (kind === 'childList') ? !!o.opt.childList
  : (kind === 'attributes') ? !!o.opt.attributes
  : (kind === 'characterData') ? !!o.opt.characterData : false; }
function moMatch(o, h){
  if (o.target === h) return true;
  if (o.target === 0) return true;
  if (!o.opt.subtree) return false;
  let p = h;
  while (p > 0) { if (p === o.target) return true; p = SR.parent(p); }
  return false;
}
function mo(kind, h, extra){
  if (!OBSERVERS.length || SR.suppress_on()) return;
  for (const o of OBSERVERS.slice()) {
    if (o.target === null) continue;
    if (!moTypeOk(o, kind) || !moMatch(o, h)) continue;
    if (kind === 'attributes' && o.opt.attributeFilter && extra && extra.attributeName &&
        !o.opt.attributeFilter.includes(extra.attributeName)) continue;
    const rec = { type: kind, target: wrap(h) };
    if (kind === 'attributes') rec.attributeName = extra && extra.attributeName;
    if (kind === 'childList') {
      rec.addedNodes = ((extra && extra.added) || []).map(wrap);
      rec.removedNodes = ((extra && extra.removed) || []).map(wrap);
    }
    o.recs.push(rec);
  }
}
function mkEvent(t, h){ return { type:t, target:null, currentTarget:null, defaultPrevented:false, __stop:false,
  preventDefault(){ this.defaultPrevented = true; }, stopPropagation(){ this.__stop = true; } }; }
function fire(h, ev){
  const m = EV.get(h);
  if (m && ev.type) {
    const l = m.get(ev.type);
    if (l) for (const fn of l.slice()) { try { fn.call(ev.currentTarget, ev); } catch (e) { try { console.error(e); } catch (_) {} } }
  }
  return !ev.defaultPrevented;
}
class ClassList {
  constructor(el){ this.el = el; }
  _list(){ const c = this.el.className || ''; return c.split(/\s+/).filter(Boolean); }
  _set(a){ this.el.className = a.join(' '); }
  add(...cs){ const a = this._list(); for (const c of cs) if (c && !a.includes(c)) a.push(c); this._set(a); }
  remove(...cs){ const s = new Set(cs); this._set(this._list().filter(c => !s.has(c))); }
  toggle(c, force){ const has = this.contains(c); const want = (force === undefined) ? !has : !!force; if (want) this.add(c); else this.remove(c); return want; }
  contains(c){ return this._list().includes(c); }
  get length(){ return this._list().length; }
  item(i){ return this._list()[i] || null; }
}
function kebab(s){ return String(s).replace(/[A-Z]/g, m => '-' + m.toLowerCase()); }
function styleProxy(el){
  const t = {
    setProperty(n, v){ SR.style_set(el.__h, kebab(n), String(v)); },
    removeProperty(n){ SR.style_remove(el.__h, kebab(n)); },
    getPropertyValue(n){ const v = SR.style_get(el.__h, kebab(n)); return v === undefined ? '' : v; }
  };
  return new Proxy(t, {
    get(o, p){ if (p in o) return o[p]; if (typeof p !== 'string') return undefined;
      if (p === 'cssText') return ''; const v = SR.style_get(el.__h, kebab(p)); return v === undefined ? '' : v; },
    set(o, p, v){ if (typeof p === 'string') { SR.style_set(el.__h, kebab(p), String(v)); mo('attributes', el.__h, { attributeName: 'style' }); return true; } return false; }
  });
}
function datasetProxy(el){
  return new Proxy({}, {
    get(t, p){ if (typeof p !== 'string') return undefined;
      const v = SR.attr(el.__h, dsKey(p)); return v === undefined ? undefined : v; },
    set(t, p, v){ if (typeof p !== 'string') return false; const k = dsKey(p);
      if (v === undefined || v === null) SR.remove_attr(el.__h, k);
      else SR.set_attr(el.__h, k, String(v));
      mo('attributes', el.__h, { attributeName: k }); return true; },
    deleteProperty(t, p){ if (typeof p !== 'string') return false; const k = dsKey(p);
      SR.remove_attr(el.__h, k); mo('attributes', el.__h, { attributeName: k }); return true; },
    has(t, p){ return typeof p === 'string' && SR.has_attr(el.__h, dsKey(p)); }
  });
}
class Element {
  constructor(h){ this.__h = h; }
  get nodeType(){ return 1; }
  get tagName(){ return (SR.tag(this.__h) || '').toUpperCase(); }
  get nodeName(){ return this.tagName; }
  get id(){ return SR.attr(this.__h, 'id') || ''; }
  set id(v){ SR.set_attr(this.__h, 'id', String(v)); mo('attributes', this.__h, { attributeName: 'id' }); }
  get className(){ return SR.attr(this.__h, 'class') || ''; }
  set className(v){ SR.set_attr(this.__h, 'class', String(v)); mo('attributes', this.__h, { attributeName: 'class' }); }
  get classList(){ return new ClassList(this); }
  get dataset(){ if (!this.__dataset) this.__dataset = datasetProxy(this); return this.__dataset; }
  getAttribute(n){ const v = SR.attr(this.__h, String(n)); return v === undefined ? null : v; }
  setAttribute(n, v){ SR.set_attr(this.__h, String(n), String(v)); mo('attributes', this.__h, { attributeName: String(n).toLowerCase() }); }
  removeAttribute(n){ SR.remove_attr(this.__h, String(n)); mo('attributes', this.__h, { attributeName: String(n).toLowerCase() }); }
  hasAttribute(n){ return SR.has_attr(this.__h, String(n)); }
  get textContent(){ return SR.text(this.__h) || ''; }
  set textContent(v){ SR.set_text(this.__h, String(v)); mo('childList', this.__h, {}); }
  get innerText(){ return this.textContent; }
  set innerText(v){ this.textContent = v; }
  get innerHTML(){ return SR.inner_html(this.__h) || ''; }
  set innerHTML(v){ if (!SR.set_inner_html(this.__h, String(v))) { console.warn('innerHTML set unsupported'); } mo('childList', this.__h, {}); }
  get style(){ if (!this.__style) this.__style = styleProxy(this); return this.__style; }
  appendChild(c){ if (c && c.__h) { SR.append(this.__h, c.__h); mo('childList', this.__h, { added: [c.__h] }); return c; } return null; }
  insertBefore(c, ref){ if (c && c.__h) { if (!SR.insert_before(this.__h, c.__h, (ref && ref.__h) ? ref.__h : -1)) SR.append(this.__h, c.__h); mo('childList', this.__h, { added: [c.__h] }); return c; } return null; }
  removeChild(c){ if (c && c.__h) { SR.remove_child(this.__h, c.__h); mo('childList', this.__h, { removed: [c.__h] }); return c; } return null; }
  append(...cs){ for (const c of cs) this.appendChild(c); }
  remove(){ SR.remove_self(this.__h); mo('childList', this.__h, { removed: [this.__h] }); }
  get parentNode(){ const h = SR.parent(this.__h); return h > 0 ? wrap(h) : null; }
  get parentElement(){ return this.parentNode; }
  get childNodes(){ return SR.children(this.__h, false).map(wrap); }
  get children(){ return SR.children(this.__h, true).map(wrap); }
  get firstChild(){ const a = SR.children(this.__h, false); return a.length ? wrap(a[0]) : null; }
  get firstElementChild(){ const a = SR.children(this.__h, true); return a.length ? wrap(a[0]) : null; }
  get lastChild(){ const a = SR.children(this.__h, false); return a.length ? wrap(a[a.length-1]) : null; }
  querySelector(s){ const h = SR.query(this.__h, String(s), false); return h > 0 ? wrap(h) : null; }
  querySelectorAll(s){ return SR.query(this.__h, String(s), true).map(wrap); }
  getElementsByTagName(t){ return SR.query(this.__h, String(t), true).map(wrap); }
  getElementsByClassName(c){ const sel = '.' + String(c).trim().split(/\s+/).join('.'); return this.querySelectorAll(sel); }
  addEventListener(t, fn){ if (typeof fn !== 'function') return; let m = EV.get(this.__h); if (!m) { m = new Map(); EV.set(this.__h, m); } let l = m.get(String(t)); if (!l) { l = []; m.set(String(t), l); } if (!l.includes(fn)) l.push(fn); }
  removeEventListener(t, fn){ const m = EV.get(this.__h); if (!m) return; const l = m.get(String(t)); if (!l) return; const i = l.indexOf(fn); if (i >= 0) l.splice(i, 1); }
  dispatchEvent(ev){ if (!ev || !ev.type) return true; if (!ev.target) ev.target = this; ev.currentTarget = this; return fire(this.__h, ev); }
  click(){ this.dispatchEvent(mkEvent('click', this.__h)); }
  getBoundingClientRect(){ const r = SR.rect(this.__h);
    return { x:r[0], y:r[1], left:r[0], top:r[1], width:r[2], height:r[3],
             right:r[0]+r[2], bottom:r[1]+r[3] }; }
  get offsetWidth(){ return SR.rect(this.__h)[2]; }
  get offsetHeight(){ return SR.rect(this.__h)[3]; }
  get clientWidth(){ return SR.rect(this.__h)[2]; }
  get clientHeight(){ return SR.rect(this.__h)[3]; }
  contains(o){ let h = o && o.__h; while (h > 0) { if (h === this.__h) return true; h = SR.parent(h); } return false; }
  scrollIntoView(){}
  focus(){}
  blur(){}
}
let DOC = null;
function wrap(h){ if (h === 0) return DOC; if (!(h > 0)) return null; let e = H.get(h); if (!e) { e = new Element(h); H.set(h, e); } return e; }
class Document extends Element {
  constructor(){ super(0); }
  get nodeType(){ return 9; }
  get documentElement(){ return wrap(SR.query(-1, 'html', false)); }
  get head(){ const h = SR.query(-1, 'head', false); return h > 0 ? wrap(h) : null; }
  get body(){ const h = SR.query(-1, 'body', false); return h > 0 ? wrap(h) : null; }
  getElementById(id){ const h = SR.by_id(String(id)); return h > 0 ? wrap(h) : null; }
  createElement(t){ const h = SR.create(String(t)); return h > 0 ? wrap(h) : null; }
  createTextNode(t){ const h = SR.create_text(String(t)); return h > 0 ? wrap(h) : null; }
  createComment(){ return null; }
  createDocumentFragment(){ return null; }
  get readyState(){ return 'complete'; }
  get title(){ return ''; }
  set title(v){ }
}
DOC = new Document();
g.document = DOC;
g.window = g; g.self = g;
// 视口尺寸：排版容器口径由宿主设置；此处给文档版心近似（脚本响应式判定用）。
g.innerWidth = 600; g.innerHeight = 800;
g.devicePixelRatio = 1;
g.navigator = { userAgent: 'SimpleReader', language: 'zh-CN', platform: 'win32' };
g.location = { href: '', protocol: 'file:', host: '', pathname: '' };
g.console = {
  log(...a){ SR.console('log', a.map(fmt).join(' ')); },
  info(...a){ SR.console('info', a.map(fmt).join(' ')); },
  warn(...a){ SR.console('warn', a.map(fmt).join(' ')); },
  error(...a){ SR.console('error', a.map(fmt).join(' ')); }
};
function fmt(v){ try { return typeof v === 'string' ? v : JSON.stringify(v); } catch (e) { return String(v); } }
g.setTimeout = function(fn, ms){ return typeof fn === 'function' ? SR.timer(fn, ms | 0, false) : 0; };
g.setInterval = function(fn, ms){ return typeof fn === 'function' ? SR.timer(fn, ms | 0, true) : 0; };
g.clearTimeout = g.clearInterval = function(id){ SR.timer_clear(id | 0); };
g.requestAnimationFrame = function(fn){ return g.setTimeout(function(){ fn(0); }, 16); };
g.cancelAnimationFrame = function(id){ g.clearTimeout(id); };
g.getComputedStyle = function(el){ return el && el.style ? el.style : { getPropertyValue(){ return ''; } }; };
g.addEventListener = function(t, fn){ DOC.addEventListener(t, fn); };
g.removeEventListener = function(t, fn){ DOC.removeEventListener(t, fn); };
g.dispatchEvent = function(ev){ return DOC.dispatchEvent(ev); };
try { g.localStorage = { getItem(){ return null; }, setItem(){}, removeItem(){}, clear(){} }; } catch (e) {}
class MutationObserver {
  constructor(cb){ this.__cb = cb; this.target = null; this.opt = {}; this.recs = []; }
  observe(target, opt){ this.target = (target && typeof target.__h === 'number') ? target.__h : 0;
    this.opt = opt || {}; if (!OBSERVERS.includes(this)) OBSERVERS.push(this); }
  disconnect(){ this.target = null; const i = OBSERVERS.indexOf(this);
    if (i >= 0) OBSERVERS.splice(i, 1); this.recs = []; }
  takeRecords(){ const r = this.recs; this.recs = []; return r; }
}
g.MutationObserver = MutationObserver;
// 浏览器全局构造器面：书内脚本常做 `X.prototype.foo = ...` 扩展或 instanceof 判定，
// 缺失会 ReferenceError 中断整段脚本（语料实测：Feedback Control 的 HTMLElement.prototype.wrap）。
g.Element = Element;
g.HTMLElement = Element;
g.HTMLDivElement = Element; g.HTMLSpanElement = Element; g.HTMLParagraphElement = Element;
g.HTMLAnchorElement = Element; g.HTMLImageElement = Element; g.HTMLTableElement = Element;
g.HTMLInputElement = Element; g.HTMLButtonElement = Element; g.HTMLSelectElement = Element;
g.HTMLTextAreaElement = Element; g.HTMLFormElement = Element; g.HTMLLIElement = Element;
g.HTMLUListElement = Element; g.HTMLOListElement = Element; g.HTMLHeadingElement = Element;
g.Document = Document;
g.Node = Element;
g.Event = class Event { constructor(t, o){ this.type = String(t); o = o || {};
  this.bubbles = !!o.bubbles; this.cancelable = !!o.cancelable; this.defaultPrevented = false; }
  preventDefault(){ this.defaultPrevented = true; } stopPropagation(){} };
g.CustomEvent = class CustomEvent extends g.Event { constructor(t, o){ super(t, o); this.detail = (o || {}).detail; } };
// Internal functions exposed on __sr namespace for host calls
SR.flush_mo = function(){
  for (const o of OBSERVERS.slice()) {
    if (!o.recs.length) continue;
    const recs = o.recs; o.recs = [];
    try { o.__cb.call(o, recs, o); } catch (e) { try { console.error(e); } catch (_) {} }
  }
};
SR.wrap = wrap;
SR.has = function(h, type){ const m = EV.get(h); const l = m && m.get(type); return !!(l && l.length); };
SR.fire_doc = function(type){ const ev = mkEvent(type, 0); ev.target = DOC; ev.currentTarget = DOC; return fire(0, ev); };
SR.dispatch = function(h, type){
  let prevented = false; let cur = h;
  while (cur > 0) {
    const ev = mkEvent(type, cur); ev.target = wrap(h); ev.currentTarget = wrap(cur);
    if (!fire(cur, ev)) prevented = true;
    if (ev.__stop) break;
    cur = SR.parent(cur);
  }
  return !prevented;
};
})(globalThis);
)JS";

void register_native(JSContext* ctx, JSValue global, const char* name, JSCFunction* fn, int argc) {
    JS_SetPropertyStr(ctx, global, name, JS_NewCFunction(ctx, fn, name, argc));
}

void register_natives_in_namespace(JSContext* ctx, JSValue global, const char* ns) {
    JSValue ns_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, global, ns, ns_obj);
}

void flush_mo(Engine& e);   // 定义于定时器泵之后

bool run_script(Engine& e, const ScriptSrc& script) {
    std::string code = script.code;
    std::string name = script.name;
    if (script.external) {
        code.clear();
        if (!e.opts.resolver || !e.opts.resolver(script.href, code) || code.empty())
            return false;
    }
    if (code.empty()) return false;
    if (script.module) {
        // 模块名决定 import 相对解析的基准；内联模块基准为章节目录（"/"）。
        name = script.external
                   ? module_name_of(script.href)
                   : "sr:/__inline" + std::to_string(++e.inline_seq) + ".js";
    }
    e.set_deadline(e.opts.script_budget_ms);
    const int flags = script.module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL;
    JSValue v = JS_Eval(e.ctx, code.data(), code.size(), name.c_str(), flags);
    e.clear_deadline();
    // quickjs-ng v0.10.1：module 求值返回 promise（含 TLA 的模块为 pending），
    // 同步异常已转成 rejected promise，JS_HasException 抓不到；这里显式收割。
    if (script.module && !JS_IsException(v) && JS_IsObject(v)) {
        const JSPromiseStateEnum ps = JS_PromiseState(e.ctx, v);
        if (ps == JS_PROMISE_REJECTED && e.result && e.result->error.empty()) {
            JSValue reason = JS_PromiseResult(e.ctx, v);
            const std::string msg = js_string(e.ctx, reason);
            JS_FreeValue(e.ctx, reason);
            e.result->error = msg.empty() ? "<module rejected>" : msg;
        }
        // pending（TLA）交给 drain_jobs 的微任务泵继续推进。
    }
    const bool exc = JS_HasException(e.ctx);
    if (exc) take_exception(e);
    JS_FreeValue(e.ctx, v);
    drain_jobs(e);
    if (e.result) ++e.result->scripts;
    flush_mo(e);
    return true;
}

void flush_mo(Engine& e) {
    if (!e.ctx || JS_IsUndefined(e.global)) return;
    JSValue sr = JS_GetPropertyStr(e.ctx, e.global, "__sr");
    if (!JS_IsObject(sr)) { JS_FreeValue(e.ctx, sr); return; }
    JSValue fn = JS_GetPropertyStr(e.ctx, sr, "flush_mo");
    JS_FreeValue(e.ctx, sr);
    if (JS_IsFunction(e.ctx, fn)) {
        e.set_deadline(e.opts.callback_budget_ms);
        JSValue r = JS_Call(e.ctx, fn, JS_UNDEFINED, 0, nullptr);
        if (JS_HasException(e.ctx)) take_exception(e);
        JS_FreeValue(e.ctx, r);
        e.clear_deadline();
        drain_jobs(e);
    }
    JS_FreeValue(e.ctx, fn);
}

bool pump_one_timer(Engine& e) {
    if (Clock::now() >= e.hard_deadline) return false;
    const auto now = Clock::now();
    std::size_t idx = e.timers.size();
    for (std::size_t i = 0; i < e.timers.size(); ++i) {
        if (JS_IsUndefined(e.timers[i].fn)) continue;
        if (e.timers[i].due <= now) { idx = i; break; }
    }
    if (idx >= e.timers.size()) return false;
    Engine::Timer t = e.timers[idx];
    e.timers[idx].fn = JS_UNDEFINED;   // 防重入：先摘除
    e.set_deadline(e.opts.callback_budget_ms);
    JSValue ret = JS_Call(e.ctx, t.fn, JS_UNDEFINED, 0, nullptr);
    if (JS_HasException(e.ctx)) take_exception(e);
    JS_FreeValue(e.ctx, ret);
    e.clear_deadline();
    if (t.interval_ms > 0 && !e.timers[idx].cancelled) {
        t.due = Clock::now() + std::chrono::milliseconds(t.interval_ms);
        e.timers[idx] = t;
    } else {
        JS_FreeValue(e.ctx, t.fn);
        e.timers[idx].fn = JS_UNDEFINED;
    }
    drain_jobs(e);
    flush_mo(e);
    return true;
}

} // namespace

std::string serialize_document(litehtml::document* doc) {
    if (!doc || !doc->root()) return {};
    std::string out;
    serialize_node(doc->root(), out, 0);
    return out;
}

// 带原始 HTML 的序列化：<style> 文本按序原文回填（树内取不到，见 serialize_node）。
std::string serialize_document(litehtml::document* doc, const std::string& src_html) {
    if (!doc || !doc->root()) return {};
    const auto blocks = extract_style_blocks(src_html);
    style_src = &blocks;
    style_idx = 0;
    std::string out;
    serialize_node(doc->root(), out, 0);
    style_src = nullptr;
    return out;
}

RunResult run_on_document(litehtml::document* doc, const std::string& html,
                          const RunOptions& opts) {
    RunResult result;
    if (!doc || !doc->root()) return result;
    auto scripts = collect_scripts(html);
    if (scripts.empty()) return result;
    if (static_cast<int>(scripts.size()) > opts.max_scripts) {
        scripts.resize(static_cast<size_t>(std::max(0, opts.max_scripts)));
        result.error = "script limit exceeded";
    }

    Engine e;
    e.doc = doc;
    e.opts = opts;
    e.suppress = opts.suppress_mutations;
    e.result = &result;

    JSRuntime* rt = JS_NewRuntime();
    if (!rt) {
        result.error = "JS_NewRuntime failed";
        return result;
    }
    JS_SetMemoryLimit(rt, opts.mem_limit);
    JS_SetMaxStackSize(rt, opts.stack_limit);
    JS_SetInterruptHandler(rt, interrupt_cb, &e);
    // <script type="module"> 的本地 import：说明符按导入方模块路径解析后经 resolver 取源码。
    JS_SetModuleLoaderFunc(rt, module_normalize_cb, module_loader_cb, &e);
    e.ctx = JS_NewContext(rt);
    if (!e.ctx) {
        JS_FreeRuntime(rt);
        result.error = "JS_NewContext failed";
        return result;
    }
    JS_SetContextOpaque(e.ctx, &e);
    result.ran = true;

    JSValue global = JS_GetGlobalObject(e.ctx);
    JSValue sr = JS_NewObject(e.ctx);
    JS_SetPropertyStr(e.ctx, global, "__sr", sr);
    register_native(e.ctx, sr, "by_id", js_by_id, 1);
    register_native(e.ctx, sr, "query", js_query, 3);
    register_native(e.ctx, sr, "tag", js_tag, 1);
    register_native(e.ctx, sr, "attr", js_attr, 2);
    register_native(e.ctx, sr, "set_attr", js_set_attr, 3);
    register_native(e.ctx, sr, "has_attr", js_has_attr, 2);
    register_native(e.ctx, sr, "remove_attr", js_remove_attr, 2);
    register_native(e.ctx, sr, "text", js_text, 1);
    register_native(e.ctx, sr, "set_text", js_set_text, 2);
    register_native(e.ctx, sr, "inner_html", js_inner_html, 1);
    register_native(e.ctx, sr, "set_inner_html", js_set_inner_html, 2);
    register_native(e.ctx, sr, "insert_before", js_insert_before, 3);
    register_native(e.ctx, sr, "append", js_append, 2);
    register_native(e.ctx, sr, "remove_child", js_remove_child, 2);
    register_native(e.ctx, sr, "remove_self", js_remove_self, 1);
    register_native(e.ctx, sr, "create", js_create, 1);
    register_native(e.ctx, sr, "create_text", js_create_text, 1);
    register_native(e.ctx, sr, "parent", js_parent, 1);
    register_native(e.ctx, sr, "children", js_children, 2);
    register_native(e.ctx, sr, "rect", js_rect, 1);
    register_native(e.ctx, sr, "suppress_on", js_suppress_on, 0);
    register_native(e.ctx, sr, "style_get", js_style_get, 2);
    register_native(e.ctx, sr, "style_set", js_style_set, 3);
    register_native(e.ctx, sr, "style_remove", js_style_remove, 2);
    register_native(e.ctx, sr, "timer", js_timer, 3);
    register_native(e.ctx, sr, "timer_clear", js_timer_clear, 1);
    register_native(e.ctx, sr, "console", js_console, 2);
    register_native(e.ctx, sr, "dirty", js_dirty, 0);

    {
        e.set_deadline(e.opts.script_budget_ms);
        JSValue pv = JS_Eval(e.ctx, kPrelude, std::strlen(kPrelude),
                             "<sr-prelude>", JS_EVAL_TYPE_GLOBAL);
        e.clear_deadline();
        if (JS_HasException(e.ctx)) take_exception(e);
        JS_FreeValue(e.ctx, pv);
    }

    e.begin_hard_budget(e.opts.total_budget_ms);
    for (const auto& s : scripts) run_script(e, s);

    // DOMContentLoaded / load 事件，再泵到期定时器（setTimeout(0) 生效）。
    auto fire_doc = [&](const char* ev) {
        JSValue sr = JS_GetPropertyStr(e.ctx, global, "__sr");
        if (!JS_IsObject(sr)) { JS_FreeValue(e.ctx, sr); return; }
        JSValue fn = JS_GetPropertyStr(e.ctx, sr, "fire_doc");
        JS_FreeValue(e.ctx, sr);
        if (JS_IsFunction(e.ctx, fn)) {
            JSValue arg = JS_NewString(e.ctx, ev);
            JSValueConst args[1] = { arg };
            e.set_deadline(e.opts.callback_budget_ms);
            JSValue r = JS_Call(e.ctx, fn, JS_UNDEFINED, 1, args);
            if (JS_HasException(e.ctx)) take_exception(e);
            JS_FreeValue(e.ctx, r);
            e.clear_deadline();
            JS_FreeValue(e.ctx, arg);
        }
        JS_FreeValue(e.ctx, fn);
        drain_jobs(e);
    };
    fire_doc("DOMContentLoaded");
    for (int guard = 0; guard < 256 && pump_one_timer(e); ++guard) {}
    fire_doc("load");
    for (int guard = 0; guard < 256 && pump_one_timer(e); ++guard) {}
    flush_mo(e);
    e.clear_hard_budget();

    JS_FreeValue(e.ctx, global);

    result.dirty = e.dirty || result.dirty;
    if (result.dirty) result.html = serialize_document(doc, html);

    for (auto& t : e.timers) {
        if (!JS_IsUndefined(t.fn)) JS_FreeValue(e.ctx, t.fn);
    }
    JS_FreeContext(e.ctx);
    JS_FreeRuntime(rt);
    return result;
}

// ============================================================================
// 常驻引擎（J2）：保留 runtime/context 与监听器注册，供用户点击时派发事件。
// ============================================================================
namespace {

std::mutex g_persistMtx;
std::map<litehtml::document*, std::shared_ptr<Engine>> g_persist;

std::shared_ptr<Engine> persist_lookup(litehtml::document* doc) {
    if (!doc) return nullptr;
    std::lock_guard<std::mutex> lk(g_persistMtx);
    const auto it = g_persist.find(doc);
    return it == g_persist.end() ? nullptr : it->second;
}

void persist_shutdown(Engine& e) {
    if (!e.ctx) return;
    for (auto& t : e.timers) {
        if (!JS_IsUndefined(t.fn)) JS_FreeValue(e.ctx, t.fn);
    }
    e.timers.clear();
    if (!JS_IsUndefined(e.global)) JS_FreeValue(e.ctx, e.global);
    e.global = JS_UNDEFINED;
    JS_FreeContext(e.ctx);
    e.ctx = nullptr;
    if (e.rt) {
        JS_FreeRuntime(e.rt);
        e.rt = nullptr;
    }
}

bool persist_init(Engine& e, const RunOptions& opts) {
    e.opts = opts;
    e.suppress = opts.suppress_mutations;
    e.rt = JS_NewRuntime();
    if (!e.rt) return false;
    JS_SetMemoryLimit(e.rt, opts.mem_limit);
    JS_SetMaxStackSize(e.rt, opts.stack_limit);
    JS_SetInterruptHandler(e.rt, interrupt_cb, &e);
    JS_SetModuleLoaderFunc(e.rt, module_normalize_cb, module_loader_cb, &e);
    e.ctx = JS_NewContext(e.rt);
    if (!e.ctx) {
        JS_FreeRuntime(e.rt);
        e.rt = nullptr;
        return false;
    }
    JS_SetContextOpaque(e.ctx, &e);
    e.global = JS_GetGlobalObject(e.ctx);

    JSContext* ctx = e.ctx;
    JSValue global = e.global;
    JSValue sr = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, global, "__sr", sr);
    register_native(ctx, sr, "by_id", js_by_id, 1);
    register_native(ctx, sr, "query", js_query, 3);
    register_native(ctx, sr, "tag", js_tag, 1);
    register_native(ctx, sr, "attr", js_attr, 2);
    register_native(ctx, sr, "set_attr", js_set_attr, 3);
    register_native(ctx, sr, "has_attr", js_has_attr, 2);
    register_native(ctx, sr, "remove_attr", js_remove_attr, 2);
    register_native(ctx, sr, "text", js_text, 1);
    register_native(ctx, sr, "set_text", js_set_text, 2);
    register_native(ctx, sr, "inner_html", js_inner_html, 1);
    register_native(ctx, sr, "set_inner_html", js_set_inner_html, 2);
    register_native(ctx, sr, "insert_before", js_insert_before, 3);
    register_native(ctx, sr, "append", js_append, 2);
    register_native(ctx, sr, "remove_child", js_remove_child, 2);
    register_native(ctx, sr, "remove_self", js_remove_self, 1);
    register_native(ctx, sr, "create", js_create, 1);
    register_native(ctx, sr, "create_text", js_create_text, 1);
    register_native(ctx, sr, "parent", js_parent, 1);
    register_native(ctx, sr, "children", js_children, 2);
    register_native(ctx, sr, "rect", js_rect, 1);
    register_native(ctx, sr, "suppress_on", js_suppress_on, 0);
    register_native(ctx, sr, "style_get", js_style_get, 2);
    register_native(ctx, sr, "style_set", js_style_set, 3);
    register_native(ctx, sr, "style_remove", js_style_remove, 2);
    register_native(ctx, sr, "timer", js_timer, 3);
    register_native(ctx, sr, "timer_clear", js_timer_clear, 1);
    register_native(ctx, sr, "console", js_console, 2);
    register_native(ctx, sr, "dirty", js_dirty, 0);

    e.set_deadline(opts.script_budget_ms);
    JSValue pv = JS_Eval(ctx, kPrelude, std::strlen(kPrelude), "<sr-prelude>",
                         JS_EVAL_TYPE_GLOBAL);
    e.clear_deadline();
    if (JS_HasException(ctx)) take_exception(e);
    JS_FreeValue(ctx, pv);
    return true;
}

void persist_run_events(Engine& e) {
    JSContext* ctx = e.ctx;
    auto fire_doc = [&](const char* ev) {
        JSValue sr = JS_GetPropertyStr(ctx, e.global, "__sr");
        if (!JS_IsObject(sr)) { JS_FreeValue(ctx, sr); return; }
        JSValue fn = JS_GetPropertyStr(ctx, sr, "fire_doc");
        JS_FreeValue(ctx, sr);
        if (JS_IsFunction(ctx, fn)) {
            JSValue arg = JS_NewString(ctx, ev);
            JSValueConst args[1] = { arg };
            e.set_deadline(e.opts.callback_budget_ms);
            JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, args);
            if (JS_HasException(ctx)) take_exception(e);
            JS_FreeValue(ctx, r);
            e.clear_deadline();
            JS_FreeValue(ctx, arg);
        }
        JS_FreeValue(ctx, fn);
        drain_jobs(e);
    };
    fire_doc("DOMContentLoaded");
    for (int guard = 0; guard < 256 && pump_one_timer(e); ++guard) {}
    fire_doc("load");
    for (int guard = 0; guard < 256 && pump_one_timer(e); ++guard) {}
    flush_mo(e);
}

} // namespace

bool run_and_persist(litehtml::document* doc, const std::string& html,
                     const RunOptions& opts, RunResult* out) {
    RunResult none;
    RunResult& result = out ? *out : none;
    if (!doc || !doc->root()) return false;
    auto scripts = collect_scripts(html);
    if (scripts.empty()) return false;
    if (static_cast<int>(scripts.size()) > opts.max_scripts) {
        scripts.resize(static_cast<size_t>(std::max(0, opts.max_scripts)));
        result.error = "script limit exceeded";
    }

    auto e = std::make_shared<Engine>();
    e->doc = doc;
    e->source_html = html;
    e->result = &result;
    if (!persist_init(*e, opts)) {
        persist_shutdown(*e);
        result.error = "js init failed";
        e->result = nullptr;
        return false;
    }
    result.ran = true;
    e->begin_hard_budget(e->opts.total_budget_ms);
    for (const auto& s : scripts) run_script(*e, s);
    persist_run_events(*e);
    e->clear_hard_budget();
    result.dirty = e->dirty;
    e->result = nullptr;
    sr_dbg("[js] persist doc=" + std::to_string(reinterpret_cast<uintptr_t>(doc)) +
           " scripts=" + std::to_string(scripts.size()) + " dirty=" + (result.dirty ? "1" : "0") + " err=" + result.error);

    std::lock_guard<std::mutex> lk(g_persistMtx);
    const auto old = g_persist.find(doc);
    if (old != g_persist.end()) {
        persist_shutdown(*old->second);
        g_persist.erase(old);
    }
    while (g_persist.size() >= 4) {   // 引擎限流（每引擎最多 64MB 堆；跳过派发中的引擎）
        auto victim = g_persist.end();
        for (auto it = g_persist.begin(); it != g_persist.end(); ++it) {
            if (&it->second->doc && it->first != doc && !it->second->in_use.load()) {
                victim = it;
                break;
            }
        }
        if (victim == g_persist.end()) break;
        persist_shutdown(*victim->second);
        g_persist.erase(victim);
    }
    g_persist[doc] = std::move(e);
    return true;
}

bool dispatch_click(litehtml::document* doc, const std::shared_ptr<litehtml::element>& target) {
    auto e = persist_lookup(doc);
    if (!e || !e->ctx || !target) return false;
    JSContext* ctx = e->ctx;
    int64_t h = -1;
    litehtml::element::ptr cur = target;
    while (cur) {
        const auto it = e->rev.find(cur.get());
        if (it != e->rev.end()) { h = it->second; break; }
        cur = cur->parent();
    }
    if (h < 0) return false;

    // 引导脚本沙箱加固后，事件助手挂在 SR.* 上（原全局 __sr_has/__sr_dispatch 已移除，
    // 仍读旧名会让书内 JS 的 click 派发与 preventDefault 全部失效）。
    JSValue srObj = JS_GetPropertyStr(ctx, e->global, "__sr");   // 引导脚本内别名 SR
    {
        JSValue hf = JS_GetPropertyStr(ctx, srObj, "has");
        if (JS_IsFunction(ctx, hf)) {
            JSValue av[2] = { JS_NewInt64(ctx, h), JS_NewString(ctx, "click") };
            JSValue hv = JS_Call(ctx, hf, JS_UNDEFINED, 2, av);
            std::string hx;
            if (JS_HasException(ctx)) {
                JSValue exc = JS_GetException(ctx);
                hx = js_string(ctx, exc);
                JS_FreeValue(ctx, exc);
            }
            sr_dbg("[js] has_listener=" + std::to_string(JS_ToBool(ctx, hv)) +
                   " h=" + std::to_string(h) + " exc=" + hx);
            JS_FreeValue(ctx, hv); JS_FreeValue(ctx, av[0]); JS_FreeValue(ctx, av[1]);
        }
        JS_FreeValue(ctx, hf);
    }
    JSValue fn = JS_GetPropertyStr(ctx, srObj, "dispatch");
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, srObj);
        return false;
    }
    JSValue args[2] = { JS_NewInt64(ctx, h), JS_NewString(ctx, "click") };
    const bool prev_suppress = e->suppress;
    e->suppress = false;                    // 事件回调允许改 DOM（随后重建）
    e->in_use.store(true);
    e->begin_hard_budget(e->opts.total_budget_ms);
    e->set_deadline(e->opts.callback_budget_ms);
    JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 2, args);
    e->clear_deadline();
    e->in_use.store(false);
    e->suppress = prev_suppress;
    bool prevented = false;
    e->result = nullptr;
    if (JS_HasException(ctx)) {
        take_exception(*e);
    } else {
        prevented = JS_ToBool(ctx, r) == 0;   // JS 返回 false ⇒ preventDefault
    }
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, srObj);
    drain_jobs(*e);
    flush_mo(*e);
    e->clear_hard_budget();
    sr_dbg("[js] click doc=" + std::to_string(reinterpret_cast<uintptr_t>(doc)) +
           " h=" + std::to_string(h) + " prevented=" + (prevented ? "1" : "0") +
           " dirty=" + (e->dirty ? "1" : "0"));
    return prevented;
}

bool is_dirty(litehtml::document* doc) {
    auto e = persist_lookup(doc);
    return e && e->dirty;
}

// J5：同文档增量 reflow。touched 子树按 finalize 序初始化（新元素吃到 CSS），
// 然后全树刷新级联 + 重建渲染树；元素指针与 quickjs 状态全程有效。
// 布局（render）留给调用方：宿主知道版心宽与容器口径。
bool reflow(litehtml::document* doc) {
    auto e = persist_lookup(doc);
    if (!e || !e->dirty || !doc) return false;
    for (const auto& t : e->touched) {
        // 已从树上摘除的节点跳过（remove 后又被丢弃的旧子树）。
        if (t && (t == doc->root() || t->parent())) doc->restyle_subtree(t);
    }
    e->touched.clear();
    doc->reflow_after_dom_mutation();
    e->dirty = false;
    sr_dbg("[js] reflow doc=" + std::to_string(reinterpret_cast<uintptr_t>(doc)));
    return true;
}

bool take_serialized(litehtml::document* doc, std::string& html) {
    auto e = persist_lookup(doc);
    if (!e) return false;
    html = serialize_document(doc, e->source_html);
    e->dirty = false;
    return true;
}

std::string source_html(litehtml::document* doc) {
    auto e = persist_lookup(doc);
    return e ? e->source_html : std::string();
}

RunOptions options_of(litehtml::document* doc) {
    auto e = persist_lookup(doc);
    return e ? e->opts : RunOptions{};
}

void drop(litehtml::document* doc) {
    std::shared_ptr<Engine> e;
    {
        std::lock_guard<std::mutex> lk(g_persistMtx);
        const auto it = g_persist.find(doc);
        if (it == g_persist.end()) return;
        e = std::move(it->second);
        g_persist.erase(it);
    }
    if (e && e->ctx) persist_shutdown(*e);
}

void drop_others(litehtml::document* keep) {
    std::vector<std::shared_ptr<Engine>> dead;
    {
        std::lock_guard<std::mutex> lk(g_persistMtx);
        for (auto it = g_persist.begin(); it != g_persist.end();) {
            if (it->first == keep) { ++it; continue; }
            dead.push_back(std::move(it->second));
            it = g_persist.erase(it);
        }
    }
    for (auto& e : dead) if (e && e->ctx) persist_shutdown(*e);
}

std::size_t live_engine_count() {
    std::lock_guard<std::mutex> lk(g_persistMtx);
    return g_persist.size();
}

} // namespace srjs2
