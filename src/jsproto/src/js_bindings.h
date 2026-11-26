// js_bindings.h — jsproto 完整 DOM API 绑定注册（quickjs-ng ↔ 内存 DOM 树）
//
// 绑定面：Document / Element / Text / Comment / Attr / DocumentFragment、
// DOMTokenList（classList）、CSSStyleDeclaration（style）、attributes 全操作、
// querySelector(All) / getElementById / getElementsBy*、节点遍历、
// innerHTML / outerHTML / textContent、createElement(NS) / createTextNode /
// createComment / createDocumentFragment、事件系统（add/remove/dispatch +
// DOMContentLoaded）、节点增删替换全套。
//
// 后备树为内存 DOM（mini_dom）；序列化结果再交 litehtml 排版（预渲染管线）。
#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <quickjs.h>

#include "mini_dom.h"

namespace jsproto {

class JsEngine;

class JsBindings {
public:
    explicit JsBindings(JsEngine& engine);
    ~JsBindings();
    JsBindings(const JsBindings&) = delete;
    JsBindings& operator=(const JsBindings&) = delete;

    // 注册 globalThis.document / window / navigator / location / console /
    // timers / DOM 构造器；document.body = wrap(root)。
    bool register_all(JSContext* ctx, Node* document_root);

    // C++ → JS：派发 click（沿父链冒泡）。返回是否被 preventDefault。
    bool dispatch_click(Node* target, int client_x, int client_y);

    // 派发 DOMContentLoaded（初始脚本执行完后由章节管线调用一次）
    void dispatch_dom_ready();

    // 泵到期定时器；返回本次触发次数
    int pump_timers();
    size_t pending_timers() const;

    Node* document_root() const { return document_root_; }

    // —— 供绑定 C 函数（静态函数）调用的内部接口 ——
    JSContext* jctx() const { return ctx_; }
    JsEngine& engine() { return eng_; }
    JSClassID dom_class() const { return dom_class_id_; }

    // wrap 缓存（DOM 身份语义：同一 Node 同一 JS 对象）；返回新引用归调用方
    JSValue wrap(Node* n);
    // 从 JS 对象取回后备节点（类型不符返回 nullptr）
    Node* node_of(JSValueConst v) const;

    // 脱离树节点所有权登记：JS 创建但尚未挂入树的节点由 detached_ 持有；
    // 挂入树时 attach 移出，摘回时 reattach 登记，避免裸指针泄漏/UAF。
    Node* retain(NodePtr p);
    void attach(Node* n);
    NodePtr release_detached(Node* n);

    // 派发事件（沿父链冒泡；回调异常记进引擎错误槽，不中断派发）
    void dispatch_event(Node* target, const std::string& type, JSValue event);

    void add_listener(Node* n, const std::string& type, JSValue func);
    void remove_listener(Node* n, const std::string& type, JSValueConst func);

    std::map<Node*, JSValue>& style_cache() { return style_wraps_; }
    std::map<Node*, JSValue>& classlist_cache() { return classlist_wraps_; }

    uint32_t timer_add(bool repeating, JSValue func, int64_t delay_ms);
    void timer_cancel(uint32_t id);
    int prevent_default_count() const { return prevent_default_count_; }
    void reset_prevent_default() { prevent_default_count_ = 0; }
    void mark_prevent_default() { prevent_default_count_++; }

    void purge_subtree(Node* root, bool include_root = true);

private:
    void teardown_values();
    static void gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func);

    JsEngine& eng_;
    JSContext* ctx_ = nullptr;
    Node* document_root_ = nullptr;

    JSClassID dom_class_id_ = 0;
    JSValue dom_proto_ = JS_UNDEFINED;
    JSValue document_obj_ = JS_UNDEFINED;
    std::map<Node*, JSValue> wraps_;
    std::map<Node*, JSValue> classlist_wraps_;
    std::map<Node*, JSValue> style_wraps_;
    std::vector<NodePtr> detached_;

    // 事件表：Node* → type → listener 列表（JSValue 归本表所有）
    std::map<Node*, std::map<std::string, std::vector<JSValue>>> listeners_;

    struct Timer {
        uint32_t id = 0;
        JSValue func = JS_UNDEFINED;
        int64_t interval_ms = 0;
        std::chrono::steady_clock::time_point next_fire;
        bool repeating = false;
    };
    std::vector<Timer> timers_;
    uint32_t next_timer_id_ = 1;

    int prevent_default_count_ = 0;
};

} // namespace jsproto
