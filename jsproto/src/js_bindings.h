// js_bindings.h — jsproto 独立原型：DOM API 绑定注册
// globalThis.document、element 对象（textContent/className/style/addEventListener）、
// 事件表、定时器、console 捕获。设计对应 docs/analysis/jsproto-design.md 第 2.2 节。
#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <vector>

#include <quickjs.h>

namespace jsproto {

class JsEngine;
struct Node;

class JsBindings {
public:
    explicit JsBindings(JsEngine& engine);
    ~JsBindings();
    JsBindings(const JsBindings&) = delete;
    JsBindings& operator=(const JsBindings&) = delete;

    // 注册 globalThis.document / console / __expect；document.body = wrap(root)。
    // 绑定 C 函数经 JS_GetContextOpaque(ctx) 取回本对象。
    bool register_all(JSContext* ctx, Node* document_root);

    // C++ → JS：对 target 派发 click（P0 仅 target 精确命中，不冒泡）。
    // 每个回调 500ms 看门狗预算；回调异常记录进 engine.last_error 并继续。
    // 返回是否被 preventDefault。
    bool dispatch_click(Node* target, int client_x, int client_y);

    // 泵到期定时器（无后台线程；未来收敛到 VirtualDoc worker 的 cv 超时）。
    // 每回调 500ms 预算；返回本次触发次数。
    int pump_timers();

    // 等待触发的定时器数（驱动循环据此判断静默）
    size_t pending_timers() const;

    Node* document_root() const { return document_root_; }

    // —— 供绑定 C 函数（静态函数）调用的内部接口 ——
    JSContext* jctx() const { return ctx_; }
    JsEngine& engine() { return eng_; }
    JSClassID element_class() const { return element_class_id_; }

    // wrap 缓存（DOM 身份语义：同一 Node 同一 JS 对象）；返回值归缓存所有，
    // 调用方需 JS_DupValue 才可持有。
    JSValue element_wrap(Node* n);
    // 事件表
    void add_click_listener(Node* n, JSValue func); // 取 func 所有权
    // 定时器表
    uint32_t timer_add(bool repeating, JSValue func, int64_t delay_ms); // 取 func 所有权
    void timer_cancel(uint32_t id);
    // preventDefault 计数（每次 dispatch 前清零）
    int prevent_default_count() const { return prevent_default_count_; }
    void reset_prevent_default() { prevent_default_count_ = 0; }
    void mark_prevent_default() { prevent_default_count_++; }

private:
    void teardown_values();

    JsEngine& eng_;
    JSContext* ctx_ = nullptr;
    Node* document_root_ = nullptr;

    JSClassID element_class_id_ = 0;
    JSValue element_proto_ = JS_UNDEFINED;
    JSValue document_obj_ = JS_UNDEFINED;
    std::map<Node*, JSValue> element_wraps_;

    // 事件表：Node* → click listener 列表（JSValue 归本表所有）
    std::map<Node*, std::vector<JSValue>> click_listeners_;

    // 定时器表（JSValue 归本表所有）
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
