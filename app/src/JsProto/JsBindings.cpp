// js_bindings.cpp — jsproto 完整 DOM API 绑定实现
//
// 约定：
//  - 绑定 C 函数经 JS_GetContextOpaque(ctx) 取回 JsBindings*；
//  - JS_SetPropertyStr/JS_SetPropertyUint32 消费传入值（转移所有权）；
//  - wrap 返回的新引用归调用方；缓存表自持一份；
//  - 后备树 C++ 独占所有权；JS 侧移除子树时同步清理 wrap 缓存，避免悬垂指针。
#include "JsBindings.h"

#include "DomHtml.h"
#include "JsEngine.h"
#include "MiniDom.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <functional>
#include <map>
#include <sstream>
#include <string>

namespace jsproto {

using std::string;

// ---------------- 小工具 ----------------

static JsBindings* bindings_of(JSContext* ctx) {
    return static_cast<JsBindings*>(JS_GetContextOpaque(ctx));
}

static string to_stdstr(JSContext* ctx, JSValueConst v) {
    const char* s = JS_ToCString(ctx, v);
    string out = s ? s : "";
    JS_FreeCString(ctx, s);
    return out;
}

static string trim(const string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

static string lower(string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// camelCase → kebab（style map 写入与读取双向归一用）
static string to_kebab(string key) {
    string out;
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

// ================= 节点包装 =================

Node* JsBindings::node_of(JSValueConst v) const {
    if (!JS_IsObject(v)) return nullptr;
    return static_cast<Node*>(JS_GetOpaque(v, dom_class_id_));
}

static Node* node_of_ctx(JSContext* ctx, JSValueConst this_val) {
    JsBindings* b = bindings_of(ctx);
    return b ? b->node_of(this_val) : nullptr;
}

void JsBindings::purge_subtree(Node* root, bool include_root) {
    if (!root) return;
    std::vector<Node*> all;
    std::function<void(Node*)> collect = [&](Node* n) {
        all.push_back(n);
        for (auto& c : n->children) collect(c.get());
    };
    if (include_root) collect(root);
    else for (auto& c : root->children) collect(c.get());
    for (Node* n : all) {
        auto it = wraps_.find(n);
        if (it != wraps_.end()) {
            JS_FreeValue(ctx_, it->second);
            wraps_.erase(it);
        }
        auto cs = classlist_wraps_.find(n);
        if (cs != classlist_wraps_.end()) {
            JS_FreeValue(ctx_, cs->second);
            classlist_wraps_.erase(cs);
        }
        auto ss = style_wraps_.find(n);
        if (ss != style_wraps_.end()) {
            JS_FreeValue(ctx_, ss->second);
            style_wraps_.erase(ss);
        }
        // 引用泄漏修复：erase 前逐个释放监听器函数对象（对齐 teardown_values），
        // 否则表内 JSValue 引用永不 Free，回调对象无法被 GC 回收。
        auto lt = listeners_.find(n);
        if (lt != listeners_.end()) {
            for (auto& kv : lt->second)
                for (JSValue f : kv.second) JS_FreeValue(ctx_, f);
            listeners_.erase(lt);
        }
    }
}

// GC 标记：C++ 表自持的 JSValue 必须登记，否则标记-清扫会回收外部引用
static std::vector<JsBindings*> g_all_bindings;

void JsBindings::gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
    (void)rt; (void)val;
    for (JsBindings* b : g_all_bindings) {
        for (auto& kv : b->wraps_) JS_MarkValue(rt, kv.second, mark_func);
        for (auto& kv : b->classlist_cache()) JS_MarkValue(rt, kv.second, mark_func);
        for (auto& kv : b->style_cache()) JS_MarkValue(rt, kv.second, mark_func);
        for (auto& lt : b->listeners_)
            for (auto& kv : lt.second)
                for (JSValue f : kv.second) JS_MarkValue(rt, f, mark_func);
        for (auto& t : b->timers_) JS_MarkValue(rt, t.func, mark_func);
    }
}

JSValue JsBindings::wrap(Node* n) {
    if (!n) return JS_NULL;
    auto it = wraps_.find(n);
    if (it != wraps_.end()) return JS_DupValue(ctx_, it->second);

    JSValue el = JS_NewObjectProtoClass(ctx_, dom_proto_, dom_class_id_);
    JS_SetOpaque(el, n);
    wraps_[n] = JS_DupValue(ctx_, el);
    return el;
}

Node* JsBindings::retain(NodePtr p) {
    Node* raw = p.get();
    detached_.push_back(std::move(p));
    return raw;
}

void JsBindings::attach(Node* n) {
    for (auto it = detached_.begin(); it != detached_.end(); ++it) {
        if (it->get() == n) { detached_.erase(it); return; }
    }
}

NodePtr JsBindings::release_detached(Node* n) {
    for (auto it = detached_.begin(); it != detached_.end(); ++it) {
        if (it->get() == n) {
            NodePtr owned = std::move(*it);
            detached_.erase(it);
            return owned;
        }
    }
    return nullptr;
}

// 取走节点所有权：树内节点从父树摘下；脱离树节点从登记表取出
static NodePtr acquire(JsBindings* b, Node* child) {
    if (child->parent) return detach_child(child->parent, child);
    return b->release_detached(child);
}

// style 方法（CFunctionData：data[0] = 节点包装）
static Node* sm_node(JSContext* ctx, JSValueConst* data) {
    return bindings_of(ctx)->node_of(data[0]);
}
static JSValue sm_getProperty(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                              int, JSValueConst* data) {
    Node* n = sm_node(ctx, data);
    if (!n || argc < 1) return JS_NewString(ctx, "");
    string k = lower(to_kebab(to_stdstr(ctx, argv[0])));
    for (auto& kv : n->style) {
        if (lower(to_kebab(kv.first)) == k) return JS_NewString(ctx, kv.second.c_str());
    }
    return JS_NewString(ctx, "");
}
static JSValue sm_setProperty(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                              int, JSValueConst* data) {
    Node* n = sm_node(ctx, data);
    if (n && argc >= 2) n->style[to_stdstr(ctx, argv[0])] = trim(to_stdstr(ctx, argv[1]));
    return JS_UNDEFINED;
}
static JSValue sm_removeProperty(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                                 int, JSValueConst* data) {
    Node* n = sm_node(ctx, data);
    string old;
    if (n && argc >= 1) {
        string k = lower(to_kebab(to_stdstr(ctx, argv[0])));
        for (auto& kv : n->style) {
            if (lower(to_kebab(kv.first)) == k) {
                old = kv.second;
                n->style.erase(kv.first);
                break;
            }
        }
    }
    return JS_NewString(ctx, old.c_str());
}

// ================= style 子对象（CSSStyleDeclaration）=================

static JSValue style_get_trap(JSContext* ctx, JSValueConst, int argc,
                              JSValueConst* argv, int, JSValueConst* data) {
    JsBindings* b = bindings_of(ctx);
    Node* n = static_cast<Node*>(JS_GetOpaque(data[0], b->dom_class()));
    if (!n || argc < 2) return JS_NewString(ctx, "");
    string prop = trim(to_stdstr(ctx, argv[1]));
    if (prop.empty()) return JS_NewString(ctx, "");

    // 方法名（CFunctionData 经 data[0] 持有节点包装，避免代理 this_val 取不到不透明指针）
    if (prop == "getPropertyValue") {
        return JS_NewCFunctionData(ctx, sm_getProperty, 1, 0, 1, data);
    }
    if (prop == "setProperty") {
        return JS_NewCFunctionData(ctx, sm_setProperty, 2, 0, 1, data);
    }
    if (prop == "removeProperty") {
        return JS_NewCFunctionData(ctx, sm_removeProperty, 1, 0, 1, data);
    }
    if (prop == "cssText") {
        std::ostringstream ss;
        bool first = true;
        for (auto& kv : n->style) {
            if (kv.second.empty()) continue;
            if (!first) ss << "; ";
            ss << to_kebab(kv.first) << ": " << kv.second;
            first = false;
        }
        return JS_NewString(ctx, ss.str().c_str());
    }

    // 查找：先原样，再 kebab/camel 归一
    auto hit = n->style.find(prop);
    if (hit != n->style.end()) return JS_NewString(ctx, hit->second.c_str());
    string kb = to_kebab(prop);
    for (auto& kv : n->style) {
        if (lower(to_kebab(kv.first)) == lower(kb)) return JS_NewString(ctx, kv.second.c_str());
    }
    return JS_NewString(ctx, "");
}

static JSValue style_set_trap(JSContext* ctx, JSValueConst, int argc,
                              JSValueConst* argv, int, JSValueConst* data) {
    JsBindings* b = bindings_of(ctx);
    Node* n = static_cast<Node*>(JS_GetOpaque(data[0], b->dom_class()));
    if (!n || argc < 3) return JS_FALSE;
    string prop = trim(to_stdstr(ctx, argv[1]));
    if (prop.empty() || prop == "cssText") return JS_FALSE;
    string value = trim(to_stdstr(ctx, argv[2]));
    // 覆盖已有同键（kebab/camel 归一）
    string kb = lower(to_kebab(prop));
    for (auto it = n->style.begin(); it != n->style.end(); ++it) {
        if (lower(to_kebab(it->first)) == kb) { n->style.erase(it); break; }
    }
    if (value.empty()) return JS_TRUE; // DOM 语义：赋空串 = 移除
    n->style[prop] = value;
    return JS_TRUE;
}

JSValue make_style_proxy(JsBindings* b, Node* n) {
    auto it = b->style_cache().find(n);
    if (it != b->style_cache().end()) return JS_DupValue(b->jctx(), it->second);

    JSContext* ctx = b->jctx();
    JSValue target = JS_NewObject(ctx);
    JSValue handler = JS_NewObject(ctx);
    JSValueConst trap_data[1] = {b->wrap(n)};
    JS_SetPropertyStr(ctx, handler, "get",
                      JS_NewCFunctionData(ctx, style_get_trap, 2, 0, 1, trap_data));
    JS_SetPropertyStr(ctx, handler, "set",
                      JS_NewCFunctionData(ctx, style_set_trap, 3, 0, 1, trap_data));
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue proxy_ctor = JS_GetPropertyStr(ctx, global, "Proxy");
    JS_FreeValue(ctx, global);
    JSValueConst proxy_args[2] = {target, handler};
    JSValue proxy = JS_CallConstructor(ctx, proxy_ctor, 2, proxy_args);
    JS_FreeValue(ctx, proxy_ctor);
    JS_FreeValue(ctx, target);
    JS_FreeValue(ctx, handler);
    if (JS_IsException(proxy)) {
        b->engine().take_exception("style-proxy");
        proxy = JS_NewObject(ctx);
    }
    b->style_cache()[n] = JS_DupValue(ctx, proxy);
    return proxy;
}

// ================= classList（DOMTokenList）=================

static JSValue cl_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, this_val);
    if (!n) return JS_UNDEFINED;
    for (int i = 0; i < argc; ++i) {
        string tok = trim(to_stdstr(ctx, argv[i]));
        if (tok.empty()) continue;
        if (std::find(n->classes.begin(), n->classes.end(), tok) == n->classes.end())
            n->classes.push_back(tok);
    }
    return JS_UNDEFINED;
}

static JSValue cl_remove(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, this_val);
    if (!n) return JS_UNDEFINED;
    for (int i = 0; i < argc; ++i) {
        string tok = trim(to_stdstr(ctx, argv[i]));
        n->classes.erase(std::remove(n->classes.begin(), n->classes.end(), tok),
                         n->classes.end());
    }
    return JS_UNDEFINED;
}

static JSValue cl_toggle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, this_val);
    if (!n) return JS_FALSE;
    string tok = argc > 0 ? trim(to_stdstr(ctx, argv[0])) : "";
    bool has = std::find(n->classes.begin(), n->classes.end(), tok) != n->classes.end();
    bool force = argc > 1 ? JS_ToBool(ctx, argv[1]) == 1 : !has;
    if (force && !has) n->classes.push_back(tok);
    if (!force && has) n->classes.erase(std::remove(n->classes.begin(), n->classes.end(), tok),
                                        n->classes.end());
    return JS_NewBool(ctx, force);
}

static JSValue cl_contains(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, this_val);
    if (!n || argc < 1) return JS_FALSE;
    string tok = trim(to_stdstr(ctx, argv[0]));
    return JS_NewBool(ctx, std::find(n->classes.begin(), n->classes.end(), tok) !=
                           n->classes.end());
}

static JSValue cl_length_get(JSContext* ctx, JSValueConst this_val) {
    Node* n = node_of_ctx(ctx, this_val);
    return JS_NewInt32(ctx, n ? static_cast<int>(n->classes.size()) : 0);
}

static JSValue cl_item(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, this_val);
    if (!n || argc < 1) return JS_NULL;
    int32_t i = 0;
    JS_ToInt32(ctx, &i, argv[0]);
    if (i < 0 || static_cast<size_t>(i) >= n->classes.size()) return JS_NULL;
    return JS_NewString(ctx, n->classes[i].c_str());
}

static const JSCFunctionListEntry kClassListProps[] = {
    JS_CFUNC_DEF("add", 1, cl_add),
    JS_CFUNC_DEF("remove", 1, cl_remove),
    JS_CFUNC_DEF("toggle", 1, cl_toggle),
    JS_CFUNC_DEF("contains", 1, cl_contains),
    JS_CFUNC_DEF("item", 1, cl_item),
    JS_CGETSET_DEF("length", cl_length_get, nullptr),
};

JSValue make_classlist(JsBindings* b, Node* n) {
    auto it = b->classlist_cache().find(n);
    if (it != b->classlist_cache().end()) return JS_DupValue(b->jctx(), it->second);
    JSContext* ctx = b->jctx();
    JSValue obj = JS_NewObjectProtoClass(ctx, JS_UNDEFINED, b->dom_class());
    JS_SetOpaque(obj, n);
    JS_SetPropertyFunctionList(ctx, obj, kClassListProps,
                                static_cast<int>(sizeof(kClassListProps) /
                                                 sizeof(kClassListProps[0])));
    b->classlist_cache()[n] = JS_DupValue(ctx, obj);
    return obj;
}

// ================= 列表（NodeList / HTMLCollection）=================

static JSValue list_item(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    int32_t i = 0;
    JS_ToInt32(ctx, &i, argv[0]);
    return JS_GetPropertyUint32(ctx, this_val, static_cast<uint32_t>(i));
}

static JSValue make_node_list(JsBindings* b, const std::vector<Node*>& nodes) {
    JSContext* ctx = b->jctx();
    JSValue arr = JS_NewArray(ctx);
    for (size_t i = 0; i < nodes.size(); ++i)
        JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(i), b->wrap(nodes[i]));
    JS_SetPropertyStr(ctx, arr, "item", JS_NewCFunction(ctx, list_item, "item", 1));
    return arr;
}

static std::vector<Node*> element_children(const Node* n) {
    std::vector<Node*> out;
    for (const auto& c : n->children)
        if (c->is_element()) out.push_back(c.get());
    return out;
}

// ================= Element 原型：属性 =================

static JSValue el_nodeType_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewInt32(ctx, n ? n->type : 0);
}
static JSValue el_nodeName_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewString(ctx, n ? n->node_name().c_str() : "");
}
static JSValue el_tagName_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewString(ctx, n && n->is_element() ? n->node_name().c_str() : "");
}
static JSValue el_nodeValue_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    if (!n) return JS_NULL;
    if (n->is_text() || n->is_comment()) return JS_NewString(ctx, n->text.c_str());
    return JS_NULL;
}
static JSValue el_nodeValue_set(JSContext* ctx, JSValueConst v, JSValueConst val) {
    Node* n = node_of_ctx(ctx, v);
    if (n && (n->is_text() || n->is_comment())) n->text = to_stdstr(ctx, val);
    return JS_UNDEFINED;
}
static JSValue el_id_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewString(ctx, n ? n->id.c_str() : "");
}
static JSValue el_id_set(JSContext* ctx, JSValueConst v, JSValueConst val) {
    Node* n = node_of_ctx(ctx, v);
    if (n) n->attr_set("id", to_stdstr(ctx, val));
    return JS_UNDEFINED;
}
static JSValue el_className_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewString(ctx, n ? n->class_name().c_str() : "");
}
static JSValue el_className_set(JSContext* ctx, JSValueConst v, JSValueConst val) {
    Node* n = node_of_ctx(ctx, v);
    if (n) n->set_class_name(to_stdstr(ctx, val));
    return JS_UNDEFINED;
}
static JSValue el_namespaceURI_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return (n && !n->ns.empty()) ? JS_NewString(ctx, n->ns.c_str()) : JS_NULL;
}
static JSValue el_ownerDocument_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    return (n && n->owner) ? b->wrap(n->owner) : JS_NULL;
}
static JSValue el_parentNode_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    return (n && n->parent) ? b->wrap(n->parent) : JS_NULL;
}
static JSValue el_parentElement_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    return (n && n->parent && n->parent->is_element()) ? b->wrap(n->parent) : JS_NULL;
}
static JSValue el_firstChild_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    Node* c = n ? n->first_child() : nullptr;
    return c ? b->wrap(c) : JS_NULL;
}
static JSValue el_lastChild_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    Node* c = n ? n->last_child() : nullptr;
    return c ? b->wrap(c) : JS_NULL;
}
static JSValue el_nextSibling_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    Node* c = n ? n->next_sibling() : nullptr;
    return c ? b->wrap(c) : JS_NULL;
}
static JSValue el_prevSibling_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    Node* c = n ? n->prev_sibling() : nullptr;
    return c ? b->wrap(c) : JS_NULL;
}
static JSValue el_firstElementChild_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    Node* c = nullptr;
    if (n) for (auto& ch : n->children) if (ch->is_element()) { c = ch.get(); break; }
    return c ? b->wrap(c) : JS_NULL;
}
static JSValue el_lastElementChild_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    Node* c = nullptr;
    if (n) for (auto it = n->children.rbegin(); it != n->children.rend(); ++it)
        if ((*it)->is_element()) { c = it->get(); break; }
    return c ? b->wrap(c) : JS_NULL;
}
static JSValue el_childNodes_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    std::vector<Node*> all;
    if (n) for (auto& c : n->children) all.push_back(c.get());
    return make_node_list(b, all);
}
static JSValue el_children_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    return make_node_list(b, n ? element_children(n) : std::vector<Node*>{});
}
static JSValue el_childElementCount_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewInt32(ctx, n ? static_cast<int>(element_children(n).size()) : 0);
}
static JSValue el_textContent_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewString(ctx, n ? n->text_content().c_str() : "");
}
static JSValue el_textContent_set(JSContext* ctx, JSValueConst v, JSValueConst val) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n) return JS_ThrowTypeError(ctx, "textContent: not a node");
    if (!n->is_text() && !n->is_comment()) b->purge_subtree(n, false);
    n->set_text_content(to_stdstr(ctx, val));
    return JS_UNDEFINED;
}
static JSValue el_innerText_get(JSContext* ctx, JSValueConst v) { return el_textContent_get(ctx, v); }
static JSValue el_innerText_set(JSContext* ctx, JSValueConst v, JSValueConst val) {
    return el_textContent_set(ctx, v, val);
}
static JSValue el_innerHTML_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    if (!n) return JS_NewString(ctx, "");
    if (n->is_text() || n->is_comment()) return JS_NewString(ctx, n->text.c_str());
    std::string out;
    for (auto& c : n->children) out += serialize_node(c.get());
    return JS_NewString(ctx, out.c_str());
}
static JSValue el_innerHTML_set(JSContext* ctx, JSValueConst v, JSValueConst val) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n) return JS_ThrowTypeError(ctx, "innerHTML: not an element");
    b->purge_subtree(n, false);
    n->children.clear();
    NodePtr frag = parse_fragment(to_stdstr(ctx, val));
    while (frag->has_child_nodes()) {
        Node* child = frag->first_child();
        append_child(n, detach_child(frag.get(), child));
    }
    return JS_UNDEFINED;
}
static JSValue el_outerHTML_get(JSContext* ctx, JSValueConst v) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewString(ctx, n ? serialize_node(n).c_str() : "");
}
static JSValue el_outerHTML_set(JSContext* ctx, JSValueConst v, JSValueConst val) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || !n->parent) return JS_UNDEFINED;
    NodePtr frag = parse_fragment(to_stdstr(ctx, val));
    Node* parent = n->parent;
    b->purge_subtree(n);
    // 在 n 的位置依次插入片段子节点
    std::vector<Node*> adopted;
    while (frag->has_child_nodes()) {
        Node* child = frag->first_child();
        adopted.push_back(insert_before(parent, detach_child(frag.get(), child), n));
    }
    remove_subtree(n);
    return JS_UNDEFINED;
}
static JSValue el_style_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    return n ? make_style_proxy(b, n) : JS_UNDEFINED;
}
static JSValue el_classList_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    return n ? make_classlist(b, n) : JS_UNDEFINED;
}
// dataset：Proxy 直挂节点 data-* 属性（camelCase ↔ kebab 双向归一）
static string ds_attr_name(const string& camel) { return "data-" + to_kebab(camel); }

static JSValue ds_get_trap(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                           int, JSValueConst* data) {
    JsBindings* b = bindings_of(ctx);
    Node* n = static_cast<Node*>(JS_GetOpaque(data[0], b->dom_class()));
    if (!n || argc < 2) return JS_UNDEFINED;
    string prop = trim(to_stdstr(ctx, argv[1]));
    if (prop.empty()) return JS_UNDEFINED;
    string an = ds_attr_name(prop);
    if (n->attr_has(an)) return JS_NewString(ctx, n->attr_get(an).c_str());
    return JS_UNDEFINED;
}

static JSValue ds_set_trap(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                           int, JSValueConst* data) {
    JsBindings* b = bindings_of(ctx);
    Node* n = static_cast<Node*>(JS_GetOpaque(data[0], b->dom_class()));
    if (!n || argc < 3) return JS_FALSE;
    string prop = trim(to_stdstr(ctx, argv[1]));
    if (prop.empty()) return JS_FALSE;
    string value = trim(to_stdstr(ctx, argv[2]));
    string an = ds_attr_name(prop);
    if (value.empty()) n->attr_remove(an);
    else n->attr_set(an, value);
    return JS_TRUE;
}

static JSValue make_dataset_proxy(JsBindings* b, Node* n) {
    JSContext* ctx = b->jctx();
    JSValue target = JS_NewObject(ctx);
    JSValue handler = JS_NewObject(ctx);
    JSValueConst trap_data[1] = {b->wrap(n)};
    JS_SetPropertyStr(ctx, handler, "get",
                      JS_NewCFunctionData(ctx, ds_get_trap, 2, 0, 1, trap_data));
    JS_SetPropertyStr(ctx, handler, "set",
                      JS_NewCFunctionData(ctx, ds_set_trap, 3, 0, 1, trap_data));
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue proxy_ctor = JS_GetPropertyStr(ctx, global, "Proxy");
    JS_FreeValue(ctx, global);
    JSValueConst proxy_args[2] = {target, handler};
    JSValue proxy = JS_CallConstructor(ctx, proxy_ctor, 2, proxy_args);
    JS_FreeValue(ctx, proxy_ctor);
    JS_FreeValue(ctx, target);
    JS_FreeValue(ctx, handler);
    if (JS_IsException(proxy)) {
        b->engine().take_exception("dataset-proxy");
        proxy = JS_NewObject(ctx);
    }
    return proxy;
}

static JSValue el_dataset_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    return n ? make_dataset_proxy(b, n) : JS_UNDEFINED;
}

// ================= Element 原型：方法 =================

static JSValue el_getAttribute(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_NULL;
    string name = lower(to_stdstr(ctx, argv[0]));
    if (!n->attr_has(name)) return JS_NULL;
    return JS_NewString(ctx, n->attr_get(name).c_str());
}
static JSValue el_setAttribute(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 2) return JS_UNDEFINED;
    n->attr_set(lower(to_stdstr(ctx, argv[0])), to_stdstr(ctx, argv[1]));
    return JS_UNDEFINED;
}
static JSValue el_removeAttribute(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, v);
    if (n && argc >= 1) n->attr_remove(lower(to_stdstr(ctx, argv[0])));
    return JS_UNDEFINED;
}
static JSValue el_hasAttribute(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_FALSE;
    return JS_NewBool(ctx, n->attr_has(lower(to_stdstr(ctx, argv[0]))));
}
static JSValue el_hasAttributes(JSContext* ctx, JSValueConst v, int, JSValueConst*) {
    Node* n = node_of_ctx(ctx, v);
    return JS_NewBool(ctx, n && !n->attrs.empty());
}

// 校验参数是节点包装，返回后备节点；否则抛 TypeError
static Node* arg_node(JSContext* ctx, JsBindings* b, JSValueConst v) {
    Node* n = b->node_of(v);
    if (!n) JS_ThrowTypeError(ctx, "argument is not a Node");
    return n;
}

static JSValue el_appendChild(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_NULL;
    Node* child = arg_node(ctx, b, argv[0]);
    if (!child) return JS_EXCEPTION;
    NodePtr owned = acquire(b, child);
    if (!owned) return JS_EXCEPTION;
    // 片段：展开其子节点
    if (child->is_fragment()) {
        std::vector<Node*> adopted;
        while (child->has_child_nodes())
            adopted.push_back(append_child(n, detach_child(child, child->first_child())));
        return adopted.empty() ? JS_NULL : b->wrap(adopted.front());
    }
    append_child(n, std::move(owned));
    return b->wrap(child);
}

static JSValue el_insertBefore(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_NULL;
    Node* child = arg_node(ctx, b, argv[0]);
    if (!child) return JS_EXCEPTION;
    Node* ref = argc >= 2 ? b->node_of(argv[1]) : nullptr;
    NodePtr owned = acquire(b, child);
    if (!owned) return JS_EXCEPTION;
    if (child->is_fragment()) {
        Node* first = nullptr;
        while (child->has_child_nodes()) {
            Node* c = insert_before(n, detach_child(child, child->first_child()), ref);
            if (!first) first = c;
        }
        return first ? b->wrap(first) : JS_NULL;
    }
    insert_before(n, std::move(owned), ref);
    return b->wrap(child);
}

static JSValue el_removeChild(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_NULL;
    Node* child = arg_node(ctx, b, argv[0]);
    if (!child) return JS_EXCEPTION;
    NodePtr owned = detach_child(n, child);
    if (!owned) return JS_NULL;
    // 后代包装缓存清理；节点本身保留登记，JS 引用可继续持有
    for (auto& c : child->children) b->purge_subtree(c.get());
    b->retain(std::move(owned));
    return b->wrap(child);
}

static JSValue el_replaceChild(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 2) return JS_NULL;
    Node* repl = arg_node(ctx, b, argv[0]);
    Node* old = arg_node(ctx, b, argv[1]);
    if (!repl || !old) return JS_EXCEPTION;
    Node* after = old->next_sibling();
    NodePtr repl_owned = acquire(b, repl);
    if (!repl_owned) return JS_EXCEPTION;
    NodePtr old_owned = detach_child(n, old);
    for (auto& c : old->children) b->purge_subtree(c.get());
    insert_before(n, std::move(repl_owned), after);
    if (old_owned) b->retain(std::move(old_owned));
    return b->wrap(old);
}

static JSValue el_remove(JSContext* ctx, JSValueConst v, int, JSValueConst*) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n) return JS_UNDEFINED;
    b->purge_subtree(n);
    remove_subtree(n);
    return JS_UNDEFINED;
}

static JSValue el_cloneNode(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n) return JS_NULL;
    bool deep = argc > 0 && JS_ToBool(ctx, argv[0]) == 1;
    NodePtr copy = clone_node(n, deep);
    copy->owner = n->owner;
    return b->wrap(b->retain(std::move(copy)));
}

static JSValue el_contains(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_FALSE;
    Node* other = b->node_of(argv[0]);
    if (!other) return JS_FALSE;
    for (Node* p = other; p; p = p->parent)
        if (p == n) return JS_TRUE;
    return JS_FALSE;
}

static JSValue el_insertAdjacentHTML(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 2) return JS_UNDEFINED;
    string pos = lower(to_stdstr(ctx, argv[0]));
    NodePtr frag = parse_fragment(to_stdstr(ctx, argv[1]));
    if (pos == "afterend") {
        for (auto it = frag->children.rbegin(); it != frag->children.rend(); ++it)
            insert_before(n->parent, std::move(*it), n->next_sibling());
    } else if (pos == "beforebegin") {
        for (auto& c : frag->children) insert_before(n->parent, std::move(c), n);
    } else if (pos == "afterbegin") {
        for (auto it = frag->children.rbegin(); it != frag->children.rend(); ++it)
            insert_before(n, std::move(*it), n->first_child());
    } else if (pos == "beforeend") {
        for (auto& c : frag->children) append_child(n, std::move(c));
    }
    return JS_UNDEFINED;
}

static JSValue el_querySelector(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_NULL;
    Node* hit = select_one(n, to_stdstr(ctx, argv[0]));
    return hit ? b->wrap(hit) : JS_NULL;
}
static JSValue el_querySelectorAll(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_ThrowTypeError(ctx, "querySelectorAll(selector)");
    return make_node_list(b, select(n, to_stdstr(ctx, argv[0])));
}

static JSValue el_by_tag_name(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    std::vector<Node*> out;
    if (n && argc >= 1) {
        string tag = lower(to_stdstr(ctx, argv[0]));
        std::function<void(Node*)> walk = [&](Node* cur) {
            for (auto& c : cur->children) {
                if (c->is_element() && (tag == "*" || c->tag == tag)) out.push_back(c.get());
                walk(c.get());
            }
        };
        walk(n);
    }
    return make_node_list(b, out);
}

static JSValue el_by_class_name(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    std::vector<Node*> out;
    if (n && argc >= 1) {
        string cls = trim(to_stdstr(ctx, argv[0]));
        std::function<void(Node*)> walk = [&](Node* cur) {
            for (auto& c : cur->children) {
                if (c->is_element() &&
                    std::find(c->classes.begin(), c->classes.end(), cls) != c->classes.end())
                    out.push_back(c.get());
                walk(c.get());
            }
        };
        walk(n);
    }
    return make_node_list(b, out);
}

static JSValue el_matches(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_FALSE;
    bool ok = true;
    SimpleSelector sel;
    parse_simple_selector(to_stdstr(ctx, argv[0]), sel, &ok);
    return JS_NewBool(ctx, ok && matches(n, sel));
}

static JSValue el_closest(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 1) return JS_NULL;
    string sel = to_stdstr(ctx, argv[0]);
    bool ok = true;
    SimpleSelector simple;
    parse_simple_selector(sel, simple, &ok);
    for (Node* p = n; p; p = p->parent) {
        if (ok && matches(p, simple)) return b->wrap(p);
        if (select_one(p, sel) == p) return b->wrap(p);
    }
    return JS_NULL;
}

static JSValue el_getBoundingClientRect(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JSValue r = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, r, "x", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, r, "y", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, r, "width", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, r, "height", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, r, "top", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, r, "left", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, r, "right", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, r, "bottom", JS_NewFloat64(ctx, 0));
    return r;
}

static JSValue el_noop(JSContext*, JSValueConst, int, JSValueConst*) { return JS_UNDEFINED; }

// ---------------- 事件 ----------------

static JSValue el_addEventListener(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n) return JS_ThrowTypeError(ctx, "addEventListener: not a node");
    if (argc < 2 || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "addEventListener(type, listener)");
    b->add_listener(n, to_stdstr(ctx, argv[0]), JS_DupValue(ctx, argv[1]));
    return JS_UNDEFINED;
}

static JSValue el_removeEventListener(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n || argc < 2) return JS_UNDEFINED;
    b->remove_listener(n, to_stdstr(ctx, argv[0]), argv[1]);
    return JS_UNDEFINED;
}

static JSValue el_dispatchEvent(JSContext* ctx, JSValueConst v, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    if (!n) return JS_FALSE;
    string type = "event";
    JSValue event = JS_UNDEFINED;
    if (argc >= 1 && JS_IsObject(argv[0])) {
        event = JS_DupValue(ctx, argv[0]);
        JSValue t = JS_GetPropertyStr(ctx, event, "type");
        const char* s = JS_ToCString(ctx, t);
        if (s && *s) type = s;
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, t);
    } else {
        event = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, event, "type", JS_NewString(ctx, type.c_str()));
    }
    b->dispatch_event(n, type, event);
    JS_FreeValue(ctx, event);
    return JS_NewBool(ctx, b->prevent_default_count() == 0);
}

// ---------------- 属性集合（NamedNodeMap 近似）----------------

static JSValue attr_wrap(JsBindings* b, const string& name, const string& value) {
    JSContext* ctx = b->jctx();
    JSValue a = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, a, "name", JS_NewString(ctx, name.c_str()));
    JS_SetPropertyStr(ctx, a, "nodeName", JS_NewString(ctx, name.c_str()));
    JS_SetPropertyStr(ctx, a, "value", JS_NewString(ctx, value.c_str()));
    JS_SetPropertyStr(ctx, a, "nodeValue", JS_NewString(ctx, value.c_str()));
    return a;
}

static JSValue attrmap_item(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                            int, JSValueConst* data) {
    JsBindings* b = bindings_of(ctx);
    Node* n = b->node_of(data[0]);
    if (!n || argc < 1) return JS_NULL;
    int32_t i = 0;
    JS_ToInt32(ctx, &i, argv[0]);
    std::vector<std::string> names;
    for (auto& kv : n->attrs) names.push_back(kv.first);
    if (i < 0 || static_cast<size_t>(i) >= names.size()) return JS_NULL;
    return attr_wrap(b, names[i], n->attr_get(names[i]));
}
static JSValue attrmap_nameditem(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                                 int, JSValueConst* data) {
    JsBindings* b = bindings_of(ctx);
    Node* n = b->node_of(data[0]);
    if (!n || argc < 1) return JS_NULL;
    string name = lower(to_stdstr(ctx, argv[0]));
    if (!n->attr_has(name)) return JS_NULL;
    return attr_wrap(b, name, n->attr_get(name));
}

static JSValue el_attributes_get(JSContext* ctx, JSValueConst v) {
    JsBindings* b = bindings_of(ctx);
    Node* n = node_of_ctx(ctx, v);
    JSContext* c = b->jctx();
    JSValue map = JS_NewObject(c);
    if (!n) return map;
    std::vector<std::string> names;
    for (auto& kv : n->attrs) names.push_back(kv.first);
    JS_SetPropertyStr(c, map, "length", JS_NewInt32(c, static_cast<int>(names.size())));
    JSValueConst adata[1] = {b->wrap(n)};
    JS_SetPropertyStr(c, map, "item",
                      JS_NewCFunctionData(c, attrmap_item, 1, 0, 1, adata));
    JS_SetPropertyStr(c, map, "getNamedItem",
                      JS_NewCFunctionData(c, attrmap_nameditem, 1, 0, 1, adata));
    for (const auto& nm : names)
        JS_SetPropertyStr(c, map, nm.c_str(), attr_wrap(b, nm, n->attr_get(nm)));
    return map;
}

// ---------------- Element 原型表 ----------------

static const JSCFunctionListEntry kElementProps[] = {
    JS_CGETSET_DEF("nodeType", el_nodeType_get, nullptr),
    JS_CGETSET_DEF("nodeName", el_nodeName_get, nullptr),
    JS_CGETSET_DEF("tagName", el_tagName_get, nullptr),
    JS_CGETSET_DEF("nodeValue", el_nodeValue_get, el_nodeValue_set),
    JS_CGETSET_DEF("id", el_id_get, el_id_set),
    JS_CGETSET_DEF("className", el_className_get, el_className_set),
    JS_CGETSET_DEF("namespaceURI", el_namespaceURI_get, nullptr),
    JS_CGETSET_DEF("ownerDocument", el_ownerDocument_get, nullptr),
    JS_CGETSET_DEF("parentNode", el_parentNode_get, nullptr),
    JS_CGETSET_DEF("parentElement", el_parentElement_get, nullptr),
    JS_CGETSET_DEF("firstChild", el_firstChild_get, nullptr),
    JS_CGETSET_DEF("lastChild", el_lastChild_get, nullptr),
    JS_CGETSET_DEF("nextSibling", el_nextSibling_get, nullptr),
    JS_CGETSET_DEF("previousSibling", el_prevSibling_get, nullptr),
    JS_CGETSET_DEF("firstElementChild", el_firstElementChild_get, nullptr),
    JS_CGETSET_DEF("lastElementChild", el_lastElementChild_get, nullptr),
    JS_CGETSET_DEF("childNodes", el_childNodes_get, nullptr),
    JS_CGETSET_DEF("children", el_children_get, nullptr),
    JS_CGETSET_DEF("childElementCount", el_childElementCount_get, nullptr),
    JS_CGETSET_DEF("textContent", el_textContent_get, el_textContent_set),
    JS_CGETSET_DEF("innerText", el_innerText_get, el_innerText_set),
    JS_CGETSET_DEF("innerHTML", el_innerHTML_get, el_innerHTML_set),
    JS_CGETSET_DEF("outerHTML", el_outerHTML_get, el_outerHTML_set),
    JS_CGETSET_DEF("style", el_style_get, nullptr),
    JS_CGETSET_DEF("classList", el_classList_get, nullptr),
    JS_CGETSET_DEF("dataset", el_dataset_get, nullptr),
    JS_CGETSET_DEF("attributes", el_attributes_get, nullptr),
    JS_CFUNC_DEF("getAttribute", 1, el_getAttribute),
    JS_CFUNC_DEF("setAttribute", 2, el_setAttribute),
    JS_CFUNC_DEF("removeAttribute", 1, el_removeAttribute),
    JS_CFUNC_DEF("hasAttribute", 1, el_hasAttribute),
    JS_CFUNC_DEF("hasAttributes", 0, el_hasAttributes),
    JS_CFUNC_DEF("appendChild", 1, el_appendChild),
    JS_CFUNC_DEF("insertBefore", 2, el_insertBefore),
    JS_CFUNC_DEF("removeChild", 1, el_removeChild),
    JS_CFUNC_DEF("replaceChild", 2, el_replaceChild),
    JS_CFUNC_DEF("remove", 0, el_remove),
    JS_CFUNC_DEF("cloneNode", 1, el_cloneNode),
    JS_CFUNC_DEF("contains", 1, el_contains),
    JS_CFUNC_DEF("insertAdjacentHTML", 2, el_insertAdjacentHTML),
    JS_CFUNC_DEF("addEventListener", 2, el_addEventListener),
    JS_CFUNC_DEF("removeEventListener", 2, el_removeEventListener),
    JS_CFUNC_DEF("dispatchEvent", 1, el_dispatchEvent),
    JS_CFUNC_DEF("querySelector", 1, el_querySelector),
    JS_CFUNC_DEF("querySelectorAll", 1, el_querySelectorAll),
    JS_CFUNC_DEF("getElementsByTagName", 1, el_by_tag_name),
    JS_CFUNC_DEF("getElementsByClassName", 1, el_by_class_name),
    JS_CFUNC_DEF("matches", 1, el_matches),
    JS_CFUNC_DEF("closest", 1, el_closest),
    JS_CFUNC_DEF("getBoundingClientRect", 0, el_getBoundingClientRect),
    JS_CFUNC_DEF("focus", 0, el_noop),
    JS_CFUNC_DEF("blur", 0, el_noop),
    JS_CFUNC_DEF("click", 0, el_noop),
};

// ================= document 绑定 =================

static Node* find_child_element(Node* root, const std::string& tag) {
    if (!root) return nullptr;
    for (auto& c : root->children) {
        if (c->is_element()) {
            if (c->tag == tag) return c.get();
            if (Node* hit = find_child_element(c.get(), tag)) return hit;
        }
    }
    return nullptr;
}

static JSValue doc_body_get(JSContext* ctx, JSValueConst) {
    JsBindings* b = bindings_of(ctx);
    Node* root = b->document_root();
    Node* body = find_child_element(root, "body");
    if (!body) body = root; // 测试桩：根即 body
    return body ? b->wrap(body) : JS_NULL;
}
static JSValue doc_head_get(JSContext* ctx, JSValueConst) {
    JsBindings* b = bindings_of(ctx);
    Node* n = find_child_element(b->document_root(), "head");
    if (!n) n = find_child_element(b->document_root(), "body");
    if (!n) n = b->document_root(); // 无 head/body 时回退根节点，避免 appendChild of null
    return n ? b->wrap(n) : JS_NULL;
}
static JSValue doc_documentElement_get(JSContext* ctx, JSValueConst) {
    JsBindings* b = bindings_of(ctx);
    Node* de = find_child_element(b->document_root(), "html");
    return de ? b->wrap(de) : JS_NULL;
}

static JSValue doc_createElement(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    NodePtr el = make_element(argc > 0 ? lower(to_stdstr(ctx, argv[0])) : "div");
    el->owner = b->document_root();
    return b->wrap(b->retain(std::move(el)));
}
static JSValue doc_createElementNS(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    string ns = argc > 0 ? to_stdstr(ctx, argv[0]) : "";
    string tag = argc > 1 ? lower(to_stdstr(ctx, argv[1])) : "div";
    NodePtr el = make_element(tag, ns);
    el->owner = b->document_root();
    return b->wrap(b->retain(std::move(el)));
}
static JSValue doc_createTextNode(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    NodePtr t = make_text(argc > 0 ? to_stdstr(ctx, argv[0]) : "");
    t->owner = b->document_root();
    return b->wrap(b->retain(std::move(t)));
}
static JSValue doc_createComment(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    NodePtr c = make_comment(argc > 0 ? to_stdstr(ctx, argv[0]) : "");
    c->owner = b->document_root();
    return b->wrap(b->retain(std::move(c)));
}
static JSValue doc_createFragment(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JsBindings* b = bindings_of(ctx);
    NodePtr f = make_fragment();
    f->owner = b->document_root();
    return b->wrap(b->retain(std::move(f)));
}
static JSValue doc_getElementById(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    if (!b || argc < 1) return JS_NULL;
    Node* n = find_by_id(b->document_root(), to_stdstr(ctx, argv[0]));
    return n ? b->wrap(n) : JS_NULL;
}
static JSValue doc_querySelector(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    if (!b || argc < 1) return JS_NULL;
    Node* hit = select_one(b->document_root(), to_stdstr(ctx, argv[0]));
    return hit ? b->wrap(hit) : JS_NULL;
}
static JSValue doc_querySelectorAll(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    if (!b || argc < 1) return JS_ThrowTypeError(ctx, "querySelectorAll(selector)");
    return make_node_list(b, select(b->document_root(), to_stdstr(ctx, argv[0])));
}
static JSValue doc_by_tag_name(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    std::vector<Node*> out;
    Node* root = b ? b->document_root() : nullptr;
    if (root && argc >= 1) {
        string tag = lower(to_stdstr(ctx, argv[0]));
        std::function<void(Node*)> walk = [&](Node* cur) {
            for (auto& c : cur->children) {
                if (c->is_element() && (tag == "*" || c->tag == tag)) out.push_back(c.get());
                walk(c.get());
            }
        };
        walk(root);
    }
    return make_node_list(b, out);
}
static JSValue doc_by_class_name(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    std::vector<Node*> out;
    Node* root = b ? b->document_root() : nullptr;
    if (root && argc >= 1) {
        string cls = trim(to_stdstr(ctx, argv[0]));
        std::function<void(Node*)> walk = [&](Node* cur) {
            for (auto& c : cur->children) {
                if (c->is_element() &&
                    std::find(c->classes.begin(), c->classes.end(), cls) != c->classes.end())
                    out.push_back(c.get());
                walk(c.get());
            }
        };
        walk(root);
    }
    return make_node_list(b, out);
}
static JSValue doc_addEventListener(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    if (!b || argc < 2 || !JS_IsFunction(ctx, argv[1])) return JS_UNDEFINED;
    b->add_listener(b->document_root(), to_stdstr(ctx, argv[0]), JS_DupValue(ctx, argv[1]));
    return JS_UNDEFINED;
}
static JSValue doc_removeEventListener(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    if (!b || argc < 2) return JS_UNDEFINED;
    b->remove_listener(b->document_root(), to_stdstr(ctx, argv[0]), argv[1]);
    return JS_UNDEFINED;
}
// XPath / selection 占位（沙箱无对应后端，返回空值；缺口入报告）
static JSValue doc_evaluate_stub(JSContext*, JSValueConst, int, JSValueConst*) { return JS_NULL; }
static JSValue doc_nsresolver_stub(JSContext* ctx, JSValueConst, int, JSValueConst*) { return JS_NewObject(ctx); }
static JSValue doc_getSelection(JSContext*, JSValueConst, int, JSValueConst*) { return JS_NULL; }

static const JSCFunctionListEntry kDocumentProps[] = {
    JS_CGETSET_DEF("body", doc_body_get, nullptr),
    JS_CGETSET_DEF("head", doc_head_get, nullptr),
    JS_CGETSET_DEF("documentElement", doc_documentElement_get, nullptr),
    JS_CFUNC_DEF("createElement", 1, doc_createElement),
    JS_CFUNC_DEF("createElementNS", 2, doc_createElementNS),
    JS_CFUNC_DEF("createTextNode", 1, doc_createTextNode),
    JS_CFUNC_DEF("createComment", 1, doc_createComment),
    JS_CFUNC_DEF("createDocumentFragment", 0, doc_createFragment),
    JS_CFUNC_DEF("getElementById", 1, doc_getElementById),
    JS_CFUNC_DEF("querySelector", 1, doc_querySelector),
    JS_CFUNC_DEF("querySelectorAll", 1, doc_querySelectorAll),
    JS_CFUNC_DEF("getElementsByTagName", 1, doc_by_tag_name),
    JS_CFUNC_DEF("getElementsByClassName", 1, doc_by_class_name),
    JS_CFUNC_DEF("addEventListener", 2, doc_addEventListener),
    JS_CFUNC_DEF("removeEventListener", 2, doc_removeEventListener),
    JS_CFUNC_DEF("evaluate", 5, doc_evaluate_stub),
    JS_CFUNC_DEF("createNSResolver", 1, doc_nsresolver_stub),
    JS_CFUNC_DEF("getSelection", 0, doc_getSelection),
};

// ================= 事件对象 =================

static JSValue ev_preventDefault(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    bindings_of(ctx)->mark_prevent_default();
    return JS_UNDEFINED;
}
static JSValue ev_stopPropagation(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    JS_SetPropertyStr(ctx, this_val, "__stop", JS_TRUE);
    return JS_UNDEFINED;
}

JSValue make_event(JSContext* ctx, const string& type, Node* target) {
    JsBindings* b = bindings_of(ctx);
    JSValue ev = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ev, "type", JS_NewString(ctx, type.c_str()));
    JS_SetPropertyStr(ctx, ev, "bubbles", JS_TRUE);
    JS_SetPropertyStr(ctx, ev, "cancelable", JS_TRUE);
    JS_SetPropertyStr(ctx, ev, "defaultPrevented", JS_FALSE);
    JS_SetPropertyStr(ctx, ev, "target", target ? b->wrap(target) : JS_NULL);
    JS_SetPropertyStr(ctx, ev, "currentTarget", target ? b->wrap(target) : JS_NULL);
    JS_SetPropertyStr(ctx, ev, "preventDefault",
                      JS_NewCFunction(ctx, ev_preventDefault, "preventDefault", 0));
    JS_SetPropertyStr(ctx, ev, "stopPropagation",
                      JS_NewCFunction(ctx, ev_stopPropagation, "stopPropagation", 0));
    JS_SetPropertyStr(ctx, ev, "stopImmediatePropagation",
                      JS_NewCFunction(ctx, ev_stopPropagation, "stopImmediatePropagation", 0));
    return ev;
}

// ================= 全局构造器 / 环境占位 =================

static JSValue ctor_event(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    string type = argc > 0 ? to_stdstr(ctx, argv[0]) : "";
    return make_event(ctx, type, nullptr);
}
static JSValue ctor_custom_event(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JSValue ev = ctor_event(ctx, JS_UNDEFINED, argc, argv);
    JS_SetPropertyStr(ctx, ev, "detail", argc > 1 ? argv[1] : JS_NULL);
    return ev;
}
static JSValue ctor_text(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    NodePtr t = make_text(argc > 0 ? to_stdstr(ctx, argv[0]) : "");
    t->owner = b->document_root();
    return b->wrap(b->retain(std::move(t)));
}
static JSValue ctor_comment(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    NodePtr c = make_comment(argc > 0 ? to_stdstr(ctx, argv[0]) : "");
    c->owner = b->document_root();
    return b->wrap(b->retain(std::move(c)));
}
static JSValue ctor_fragment(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JsBindings* b = bindings_of(ctx);
    NodePtr f = make_fragment();
    f->owner = b->document_root();
    return b->wrap(b->retain(std::move(f)));
}
static JSValue ctor_element(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JsBindings* b = bindings_of(ctx);
    NodePtr el = make_element("div");
    el->owner = b->document_root();
    return b->wrap(b->retain(std::move(el)));
}
static JSValue ctor_empty(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    return JS_NewObject(ctx);
}
static JSValue impl_hasFeature(JSContext*, JSValueConst, int, JSValueConst*) { return JS_TRUE; }
static JSValue impl_createHTMLDocument(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JsBindings* b = bindings_of(ctx);
    NodePtr d = make_document();
    return b->wrap(b->retain(std::move(d)));
}
static JSValue ctor_nodelist(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    return JS_NewArray(ctx);
}
static JSValue xs_serializeToString(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = argc > 0 ? b->node_of(argv[0]) : nullptr;
    return JS_NewString(ctx, n ? serialize_node(n).c_str() : "");
}
static JSValue dp_parseFromString(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    NodePtr doc = make_document();
    if (argc > 0) {
        NodePtr frag = parse_fragment(to_stdstr(ctx, argv[0]));
        while (frag->has_child_nodes())
            append_child(doc.get(), detach_child(frag.get(), frag->first_child()));
    }
    return b->wrap(b->retain(std::move(doc)));
}
static JSValue mo_observe(JSContext*, JSValueConst, int, JSValueConst*) { return JS_UNDEFINED; }
static JSValue mo_disconnect(JSContext*, JSValueConst, int, JSValueConst*) { return JS_UNDEFINED; }
static JSValue mo_takeRecords(JSContext* ctx, JSValueConst, int, JSValueConst*) { return JS_NewArray(ctx); }

static JSValue ctor_xmlserializer(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "serializeToString",
                      JS_NewCFunction(ctx, xs_serializeToString, "serializeToString", 1));
    return obj;
}
static JSValue ctor_domparser(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "parseFromString",
                      JS_NewCFunction(ctx, dp_parseFromString, "parseFromString", 2));
    return obj;
}
static JSValue ctor_mutationobserver(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "observe", JS_NewCFunction(ctx, mo_observe, "observe", 2));
    JS_SetPropertyStr(ctx, obj, "disconnect", JS_NewCFunction(ctx, mo_disconnect, "disconnect", 0));
    JS_SetPropertyStr(ctx, obj, "takeRecords", JS_NewCFunction(ctx, mo_takeRecords, "takeRecords", 0));
    return obj;
}

// localStorage 内存占位（无持久化；缺口入报告）
static std::map<string, string> g_local_storage;
static JSValue ls_getItem(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    string k = to_stdstr(ctx, argv[0]);
    auto it = g_local_storage.find(k);
    return it == g_local_storage.end() ? JS_NULL : JS_NewString(ctx, it->second.c_str());
}
static JSValue ls_setItem(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc >= 2) g_local_storage[to_stdstr(ctx, argv[0])] = to_stdstr(ctx, argv[1]);
    return JS_UNDEFINED;
}
static JSValue ls_removeItem(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc >= 1) g_local_storage.erase(to_stdstr(ctx, argv[0]));
    return JS_UNDEFINED;
}
static JSValue ls_clear(JSContext*, JSValueConst, int, JSValueConst*) {
    g_local_storage.clear();
    return JS_UNDEFINED;
}

// console / __expect / 定时器（沿用原型语义）
static JSValue console_dispatch(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    static const char* kLevels[] = {"log", "warn", "error", "info"};
    string msg;
    for (int i = 0; i < argc; ++i) {
        if (i) msg += " ";
        msg += to_stdstr(ctx, argv[i]);
    }
    bindings_of(ctx)->engine().console_append(
        kLevels[magic >= 0 && magic < 4 ? magic : 0], msg);
    return JS_UNDEFINED;
}

static JSValue expect_fn(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "__expect(name, condition)");
    string name = to_stdstr(ctx, argv[0]);
    int ok = JS_ToBool(ctx, argv[1]);
    bindings_of(ctx)->engine().report_expect(name, ok == 1);
    return JS_UNDEFINED;
}

static JSValue timer_set_common(JSContext* ctx, int argc, JSValueConst* argv, bool repeating) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "timer: first argument must be a function");
    int64_t ms = 0;
    if (argc > 1 && JS_IsNumber(argv[1])) {
        if (JS_ToInt64(ctx, &ms, argv[1]) != 0) return JS_EXCEPTION;
        if (JS_HasException(ctx)) return JS_EXCEPTION;
    }
    uint32_t id = bindings_of(ctx)->timer_add(repeating, JS_DupValue(ctx, argv[0]), ms);
    return JS_NewUint32(ctx, id);
}
static JSValue js_setTimeout(JSContext* ctx, JSValueConst, int a, JSValueConst* v) {
    return timer_set_common(ctx, a, v, false);
}
static JSValue js_setInterval(JSContext* ctx, JSValueConst, int a, JSValueConst* v) {
    return timer_set_common(ctx, a, v, true);
}
static JSValue js_timer_clear(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsNumber(argv[0])) return JS_UNDEFINED;
    int64_t id = 0;
    JS_ToInt64(ctx, &id, argv[0]);
    bindings_of(ctx)->timer_cancel(static_cast<uint32_t>(id));
    return JS_UNDEFINED;
}
static JSValue js_raf(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "requestAnimationFrame: callback required");
    uint32_t id = bindings_of(ctx)->timer_add(false, JS_DupValue(ctx, argv[0]), 0);
    return JS_NewUint32(ctx, id);
}
static JSValue js_getComputedStyle(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    Node* n = argc > 0 ? b->node_of(argv[0]) : nullptr;
    return n ? make_style_proxy(b, n) : JS_NewObject(ctx);
}

// ================= 类生命周期 / 注册 =================

JsBindings::JsBindings(JsEngine& engine) : eng_(engine) {}

JsBindings::~JsBindings() {
    g_all_bindings.erase(std::remove(g_all_bindings.begin(), g_all_bindings.end(), this),
                         g_all_bindings.end());
    teardown_values();
}

void JsBindings::teardown_values() {
    if (!ctx_) return;
    for (auto& kv : wraps_) JS_FreeValue(ctx_, kv.second);
    wraps_.clear();
    for (auto& kv : classlist_wraps_) JS_FreeValue(ctx_, kv.second);
    classlist_wraps_.clear();
    for (auto& kv : style_wraps_) JS_FreeValue(ctx_, kv.second);
    style_wraps_.clear();
    for (auto& lt : listeners_)
        for (auto& kv : lt.second)
            for (JSValue f : kv.second) JS_FreeValue(ctx_, f);
    listeners_.clear();
    for (Timer& t : timers_) JS_FreeValue(ctx_, t.func);
    timers_.clear();
    if (!JS_IsUndefined(dom_proto_)) JS_FreeValue(ctx_, dom_proto_);
    dom_proto_ = JS_UNDEFINED;
    if (!JS_IsUndefined(document_obj_)) JS_FreeValue(ctx_, document_obj_);
    document_obj_ = JS_UNDEFINED;
    ctx_ = nullptr;
}

void JsBindings::add_listener(Node* n, const string& type, JSValue func) {
    listeners_[n][type].push_back(func);
}

void JsBindings::remove_listener(Node* n, const string& type, JSValueConst func) {
    auto nit = listeners_.find(n);
    if (nit == listeners_.end()) return;
    auto tit = nit->second.find(type);
    if (tit == nit->second.end()) return;
    for (auto it = tit->second.begin(); it != tit->second.end(); ++it) {
        if (JS_IsSameValue(ctx_, *it, func)) {
            JS_FreeValue(ctx_, *it);
            tit->second.erase(it);
            break;
        }
    }
    if (tit->second.empty()) nit->second.erase(tit);
}

uint32_t JsBindings::timer_add(bool repeating, JSValue func, int64_t delay_ms) {
    Timer t;
    t.id = next_timer_id_++;
    t.func = func;
    t.repeating = repeating;
    if (delay_ms < 0) delay_ms = 0;
    t.interval_ms = repeating ? std::max<int64_t>(delay_ms, 1) : delay_ms;
    t.next_fire = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
    timers_.push_back(std::move(t));
    return timers_.back().id;
}

void JsBindings::timer_cancel(uint32_t id) {
    for (auto it = timers_.begin(); it != timers_.end(); ++it) {
        if (it->id == id) {
            JS_FreeValue(ctx_, it->func);
            timers_.erase(it);
            return;
        }
    }
}

size_t JsBindings::pending_timers() const { return timers_.size(); }

void JsBindings::dispatch_event(Node* target, const string& type, JSValue event) {
    if (!target) return;
    reset_prevent_default();
    Node* cur = target;
    while (cur) {
        JS_SetPropertyStr(ctx_, event, "currentTarget", wrap(cur));
        auto nit = listeners_.find(cur);
        if (nit != listeners_.end()) {
            auto tit = nit->second.find(type);
            if (tit != nit->second.end()) {
                // 回调可能改表（removeEventListener 会 Free 表内引用），浅拷贝
                // vector 不足以保命：逐个 Dup 持有，全部调用完再统一释放，
                // 避免回调删除自身/后续监听器后 JS_Call 读到已释放函数对象。
                std::vector<JSValue> fns;
                fns.reserve(tit->second.size());
                for (JSValue f : tit->second) fns.push_back(JS_DupValue(ctx_, f));
                for (JSValue f : fns) {
                    eng_.begin_phase(JsEngine::kCallbackBudgetMs);
                    JSValue r = JS_Call(ctx_, f, JS_UNDEFINED, 1, &event);
                    eng_.end_phase();
                    if (JS_HasException(ctx_)) eng_.take_exception("event-callback");
                    JS_FreeValue(ctx_, r);
                }
                for (JSValue f : fns) JS_FreeValue(ctx_, f);
            }
        }
        JSValue stop = JS_GetPropertyStr(ctx_, event, "__stop");
        bool stopped = JS_ToBool(ctx_, stop) == 1;
        JS_FreeValue(ctx_, stop);
        if (stopped) break;
        cur = cur->parent;
    }
}

bool JsBindings::dispatch_click(Node* target, int client_x, int client_y) {
    if (!target) return false;
    JSValue event = make_event(ctx_, "click", target);
    JS_SetPropertyStr(ctx_, event, "clientX", JS_NewInt32(ctx_, client_x));
    JS_SetPropertyStr(ctx_, event, "clientY", JS_NewInt32(ctx_, client_y));
    dispatch_event(target, "click", event);
    JS_FreeValue(ctx_, event);
    return prevent_default_count() > 0;
}

void JsBindings::dispatch_dom_ready() {
    if (!document_root_) return;
    JSValue event = make_event(ctx_, "DOMContentLoaded", document_root_);
    dispatch_event(document_root_, "DOMContentLoaded", event);
    if (Node* body = find_child_element(document_root_, "body"))
        dispatch_event(body, "DOMContentLoaded", event);
    JS_FreeValue(ctx_, event);
}

static void install_global_constructor(JsBindings* b, const char* name, JSCFunction* fn,
                                       int length, bool ctor_bit) {
    JSContext* ctx = b->jctx();
    JSValue f = JS_NewCFunction(ctx, fn, name, length);
    if (ctor_bit) JS_SetConstructorBit(ctx, f, true);
    JS_SetPropertyStr(ctx, JS_GetGlobalObject(ctx), name, f);
}

bool JsBindings::register_all(JSContext* ctx, Node* document_root) {
    ctx_ = ctx;
    document_root_ = document_root;
    if (document_root_ && !document_root_->owner) document_root_->owner = document_root_;
    JS_SetContextOpaque(ctx, this);
    g_all_bindings.push_back(this);

    JSRuntime* rt = JS_GetRuntime(ctx);
    JS_NewClassID(rt, &dom_class_id_);
    JSClassDef def = {};
    def.class_name = "DomNode";
    def.gc_mark = gc_mark;
    if (JS_NewClass(rt, dom_class_id_, &def) != 0) {
        eng_.take_exception("register_all");
        return false;
    }
    dom_proto_ = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, dom_proto_, kElementProps,
                               static_cast<int>(sizeof(kElementProps) /
                                                sizeof(kElementProps[0])));

    // document 对象
    document_obj_ = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, document_obj_, kDocumentProps,
                               static_cast<int>(sizeof(kDocumentProps) /
                                                sizeof(kDocumentProps[0])));
    JSValue body = wrap(document_root_);
    JS_FreeValue(ctx, body);

    // document 静态属性
    JS_SetPropertyStr(ctx, document_obj_, "compatMode", JS_NewString(ctx, "CSS1Compat"));
    JS_SetPropertyStr(ctx, document_obj_, "readyState", JS_NewString(ctx, "complete"));
    JS_SetPropertyStr(ctx, document_obj_, "currentScript", JS_NULL);
    {
        JSValue doctype = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, doctype, "name", JS_NewString(ctx, "html"));
        JS_SetPropertyStr(ctx, doctype, "publicId", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, doctype, "systemId", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, document_obj_, "doctype", doctype);
    }
    {
        JSValue impl = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, impl, "hasFeature",
            JS_NewCFunction(ctx, impl_hasFeature, "hasFeature", 1));
        JS_SetPropertyStr(ctx, impl, "createHTMLDocument",
            JS_NewCFunction(ctx, impl_createHTMLDocument, "createHTMLDocument", 1));
        JS_SetPropertyStr(ctx, document_obj_, "implementation", impl);
    }

    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "document", JS_DupValue(ctx, document_obj_));

    // window / navigator / location
    JS_SetPropertyStr(ctx, global, "window", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "self", JS_DupValue(ctx, global));
    {
        JSValue nav = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, nav, "userAgent",
                          JS_NewString(ctx, "SimpleReader/1.0 (quickjs-ng 0.10.1)"));
        JS_SetPropertyStr(ctx, nav, "appName", JS_NewString(ctx, "Netscape"));
        JS_SetPropertyStr(ctx, nav, "platform", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, nav, "language", JS_NewString(ctx, "en-US"));
        JSValue langs = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, langs, 0, JS_NewString(ctx, "en-US"));
        JS_SetPropertyStr(ctx, nav, "languages", langs);
        JS_SetPropertyStr(ctx, global, "navigator", nav);
    }
    {
        JSValue loc = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, loc, "href", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, loc, "protocol", JS_NewString(ctx, "about:"));
        JS_SetPropertyStr(ctx, loc, "host", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, loc, "hostname", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, loc, "pathname", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, loc, "search", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, loc, "hash", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, loc, "origin", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, loc, "reload", JS_NewCFunction(ctx, el_noop, "reload", 0));
        JS_SetPropertyStr(ctx, loc, "replace", JS_NewCFunction(ctx, el_noop, "replace", 1));
        JS_SetPropertyStr(ctx, loc, "assign", JS_NewCFunction(ctx, el_noop, "assign", 1));
        JS_SetPropertyStr(ctx, document_obj_, "location", loc);
        JS_SetPropertyStr(ctx, global, "location", JS_DupValue(ctx, loc));
    }
    JS_SetPropertyStr(ctx, document_obj_, "defaultView", JS_DupValue(ctx, global));

    // console
    JSValue console = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console, "log", JS_NewCFunctionMagic(ctx, console_dispatch, "log", 1, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(ctx, console, "warn", JS_NewCFunctionMagic(ctx, console_dispatch, "warn", 1, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(ctx, console, "error", JS_NewCFunctionMagic(ctx, console_dispatch, "error", 1, JS_CFUNC_generic_magic, 2));
    JS_SetPropertyStr(ctx, console, "info", JS_NewCFunctionMagic(ctx, console_dispatch, "info", 1, JS_CFUNC_generic_magic, 3));
    JS_SetPropertyStr(ctx, global, "console", console);

    // 定时器 / raf / 计算样式
    JS_SetPropertyStr(ctx, global, "setTimeout", JS_NewCFunction(ctx, js_setTimeout, "setTimeout", 1));
    JS_SetPropertyStr(ctx, global, "setInterval", JS_NewCFunction(ctx, js_setInterval, "setInterval", 1));
    JS_SetPropertyStr(ctx, global, "clearTimeout", JS_NewCFunction(ctx, js_timer_clear, "clearTimeout", 1));
    JS_SetPropertyStr(ctx, global, "clearInterval", JS_NewCFunction(ctx, js_timer_clear, "clearInterval", 1));
    JS_SetPropertyStr(ctx, global, "requestAnimationFrame", JS_NewCFunction(ctx, js_raf, "requestAnimationFrame", 1));
    JS_SetPropertyStr(ctx, global, "getComputedStyle", JS_NewCFunction(ctx, js_getComputedStyle, "getComputedStyle", 1));

    // localStorage 占位
    JSValue ls = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ls, "getItem", JS_NewCFunction(ctx, ls_getItem, "getItem", 1));
    JS_SetPropertyStr(ctx, ls, "setItem", JS_NewCFunction(ctx, ls_setItem, "setItem", 2));
    JS_SetPropertyStr(ctx, ls, "removeItem", JS_NewCFunction(ctx, ls_removeItem, "removeItem", 1));
    JS_SetPropertyStr(ctx, ls, "clear", JS_NewCFunction(ctx, ls_clear, "clear", 0));
    JS_SetPropertyStr(ctx, global, "localStorage", ls);

    // DOM 构造器
    install_global_constructor(this, "Event", ctor_event, 2, true);
    install_global_constructor(this, "CustomEvent", ctor_custom_event, 2, true);
    install_global_constructor(this, "Text", ctor_text, 1, true);
    install_global_constructor(this, "Comment", ctor_comment, 1, true);
    install_global_constructor(this, "DocumentFragment", ctor_fragment, 0, true);
    install_global_constructor(this, "Element", ctor_element, 0, true);
    install_global_constructor(this, "HTMLElement", ctor_element, 0, true);
    install_global_constructor(this, "Node", ctor_empty, 0, true);
    install_global_constructor(this, "Document", ctor_empty, 0, true);
    install_global_constructor(this, "Attr", ctor_empty, 0, true);
    install_global_constructor(this, "NodeList", ctor_nodelist, 0, true);
    install_global_constructor(this, "HTMLCollection", ctor_nodelist, 0, true);
    install_global_constructor(this, "XMLSerializer", ctor_xmlserializer, 0, true);
    install_global_constructor(this, "DOMParser", ctor_domparser, 0, true);
    install_global_constructor(this, "MutationObserver", ctor_mutationobserver, 0, true);

    JS_SetPropertyStr(ctx, global, "__expect",
                      JS_NewCFunction(ctx, expect_fn, "__expect", 2));

    JS_FreeValue(ctx, global);
    return true;
}

int JsBindings::pump_timers() {
    int fired = 0;
    for (;;) {
        auto now = std::chrono::steady_clock::now();
        auto best = timers_.end();
        for (auto it = timers_.begin(); it != timers_.end(); ++it) {
            if (it->next_fire > now) continue;
            if (best == timers_.end() || it->next_fire < best->next_fire) best = it;
        }
        if (best == timers_.end()) break;

        uint32_t id = best->id;
        bool repeating = best->repeating;
        int64_t interval = best->interval_ms;
        auto due = best->next_fire;
        // UAF 防护：回调可能 clearTimeout(自己) 触发 timer_cancel 释放表内唯一
        // 引用（quickjs 的 JS_Call 不给 func 增引用），先 Dup 持有再调用，
        // 返回后统一释放；否则 JS_Call 执行期间函数对象可能已被 Free。
        JSValue func = JS_DupValue(ctx_, best->func);

        eng_.begin_phase(JsEngine::kCallbackBudgetMs);
        JSValue r = JS_Call(ctx_, func, JS_UNDEFINED, 0, nullptr);
        eng_.end_phase();
        fired++;
        if (JS_HasException(ctx_)) eng_.take_exception("timer-callback");
        JS_FreeValue(ctx_, r);
        JS_FreeValue(ctx_, func);

        auto it2 = std::find_if(timers_.begin(), timers_.end(),
                                [id](const Timer& t) { return t.id == id; });
        if (it2 == timers_.end()) continue;
        if (repeating) {
            auto base = std::max(due, now);
            it2->next_fire = base + std::chrono::milliseconds(interval);
        } else {
            JS_FreeValue(ctx_, it2->func);
            timers_.erase(it2);
        }
    }
    return fired;
}

} // namespace jsproto
