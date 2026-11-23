// js_bindings.cpp — jsproto DOM API 绑定实现
// 实现约定：
//  - 绑定 C 函数经 JS_GetContextOpaque(ctx) 取回 JsBindings*，引擎经其 eng_ 引用访问；
//  - JS_SetPropertyStr/JS_SetPropertyUint32 的 JSValue 参数为"被消费"语义（vcpkg 装的
//    quickjs-ng 0.10.1 头文件实测），传值即转移所有权，接收后不得再 Free；
//  - element_wrap 返回的新引用归调用方；缓存表自持一份。
#include "js_bindings.h"

#include "js_engine.h"
#include "mini_dom.h"

#include <algorithm>
#include <cstdio>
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

// ---------------- element 绑定 ----------------

static Node* node_of(JSContext* ctx, JSValueConst this_val) {
    JsBindings* b = bindings_of(ctx);
    return b ? static_cast<Node*>(JS_GetOpaque(this_val, b->element_class()))
             : nullptr;
}

// textContent（读：递归拼接后代文本；写：替换为单个 #text）
static JSValue el_textContent_get(JSContext* ctx, JSValueConst this_val) {
    Node* n = node_of(ctx, this_val);
    if (!n) return JS_ThrowTypeError(ctx, "textContent: not an element");
    return JS_NewString(ctx, n->text_content().c_str());
}

static JSValue el_textContent_set(JSContext* ctx, JSValueConst this_val,
                                  JSValueConst val) {
    Node* n = node_of(ctx, this_val);
    if (!n) return JS_ThrowTypeError(ctx, "textContent: not an element");
    n->set_text_content(to_stdstr(ctx, val));
    return JS_UNDEFINED;
}

// className（读/写）
static JSValue el_className_get(JSContext* ctx, JSValueConst this_val) {
    Node* n = node_of(ctx, this_val);
    if (!n) return JS_ThrowTypeError(ctx, "className: not an element");
    return JS_NewString(ctx, n->class_name().c_str());
}

static JSValue el_className_set(JSContext* ctx, JSValueConst this_val,
                                JSValueConst val) {
    Node* n = node_of(ctx, this_val);
    if (!n) return JS_ThrowTypeError(ctx, "className: not an element");
    n->set_class_name(to_stdstr(ctx, val));
    return JS_UNDEFINED;
}

// addEventListener(type, fn)——P0 仅 'click'
static JSValue el_addEventListener(JSContext* ctx, JSValueConst this_val,
                                   int argc, JSValueConst* argv) {
    Node* n = node_of(ctx, this_val);
    if (!n) return JS_ThrowTypeError(ctx, "addEventListener: not an element");
    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "addEventListener(type, listener)");
    }
    string type = to_stdstr(ctx, argv[0]);
    if (type != "click") {
        // 软失败（计划书 R6）：不支持的类型不抛错，console.warn 一次
        bindings_of(ctx)->engine().console_append(
            "warn", "addEventListener: unsupported type '" + type +
                        "' (P0 supports 'click' only)");
        return JS_UNDEFINED;
    }
    if (!JS_IsFunction(ctx, argv[1])) {
        return JS_ThrowTypeError(ctx, "addEventListener: listener must be a function");
    }
    bindings_of(ctx)->add_click_listener(n, JS_DupValue(ctx, argv[1]));
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry kElementProps[] = {
    JS_CGETSET_DEF("textContent", el_textContent_get, el_textContent_set),
    JS_CGETSET_DEF("className", el_className_get, el_className_set),
    JS_CFUNC_DEF("addEventListener", 2, el_addEventListener),
};

// ---------------- style 子对象（ES Proxy + C trap）----------------

// get trap(target, prop, receiver)：读 node.style[prop]，未设返回 ""
static JSValue style_get_trap(JSContext* ctx, JSValueConst, int argc,
                              JSValueConst* argv, int, JSValueConst* data) {
    JsBindings* b = bindings_of(ctx);
    Node* n = static_cast<Node*>(JS_GetOpaque(data[0], b->element_class()));
    if (!n || argc < 2) return JS_NewString(ctx, "");
    string prop = to_stdstr(ctx, argv[1]);
    auto it = n->style.find(prop);
    if (it == n->style.end()) return JS_NewString(ctx, "");
    return JS_NewString(ctx, it->second.c_str());
}

// set trap(target, prop, value, receiver)：写 node.style[prop]；"" = 删除
static JSValue style_set_trap(JSContext* ctx, JSValueConst, int argc,
                              JSValueConst* argv, int, JSValueConst* data) {
    JsBindings* b = bindings_of(ctx);
    Node* n = static_cast<Node*>(JS_GetOpaque(data[0], b->element_class()));
    if (!n || argc < 3) return JS_FALSE;
    string prop = trim(to_stdstr(ctx, argv[1]));
    if (prop.empty()) return JS_FALSE;
    string value = trim(to_stdstr(ctx, argv[2]));
    if (value.empty()) {
        n->style.erase(prop); // DOM 语义：赋空串 = 移除
    } else {
        n->style[prop] = value; // P0 不做 camelCase→kebab 转换，原样记录
    }
    return JS_TRUE;
}

// ---------------- document 绑定 ----------------

static JSValue doc_getElementById(JSContext* ctx, JSValueConst, int argc,
                                  JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    if (!b || argc < 1) return JS_NULL;
    string id = to_stdstr(ctx, argv[0]);
    Node* n = find_by_id(b->document_root(), id);
    if (!n) return JS_NULL;
    return b->element_wrap(n); // 新引用归调用方
}

static JSValue doc_querySelectorAll(JSContext* ctx, JSValueConst, int argc,
                                    JSValueConst* argv) {
    JsBindings* b = bindings_of(ctx);
    if (!b || argc < 1) return JS_ThrowTypeError(ctx, "querySelectorAll(selector)");
    string sel = to_stdstr(ctx, argv[0]);
    std::vector<Node*> hits = select(b->document_root(), sel);
    JSValue arr = JS_NewArray(ctx);
    for (size_t i = 0; i < hits.size(); ++i) {
        // JS_SetPropertyUint32 消费传入值（转移所有权），wrap 新引用直接交出
        JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(i),
                             b->element_wrap(hits[i]));
    }
    return arr;
}

static const JSCFunctionListEntry kDocumentProps[] = {
    JS_CFUNC_DEF("getElementById", 1, doc_getElementById),
    JS_CFUNC_DEF("querySelectorAll", 1, doc_querySelectorAll),
};

// ---------------- console / __expect / event ----------------

// magic: 0=log 1=warn 2=error 3=info
static JSValue console_dispatch(JSContext* ctx, JSValueConst, int argc,
                                JSValueConst* argv, int magic) {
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

static JSValue expect_fn(JSContext* ctx, JSValueConst, int argc,
                         JSValueConst* argv) {
    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "__expect(name, condition)");
    }
    string name = to_stdstr(ctx, argv[0]);
    int ok = JS_ToBool(ctx, argv[1]);
    bindings_of(ctx)->engine().report_expect(name, ok == 1);
    return JS_UNDEFINED;
}

static JSValue ev_preventDefault(JSContext* ctx, JSValueConst, int,
                                 JSValueConst*) {
    bindings_of(ctx)->mark_prevent_default();
    return JS_UNDEFINED;
}

// ---------------- 定时器绑定 ----------------

static JSValue timer_set_common(JSContext* ctx, int argc, JSValueConst* argv,
                                bool repeating) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
        return JS_ThrowTypeError(ctx, "timer: first argument must be a function");
    }
    int64_t ms = 0;
    if (argc > 1 && JS_IsNumber(argv[1])) {
        if (JS_ToInt64(ctx, &ms, argv[1]) != 0) return JS_EXCEPTION;
        if (JS_HasException(ctx)) return JS_EXCEPTION;
    }
    uint32_t id = bindings_of(ctx)->timer_add(repeating, JS_DupValue(ctx, argv[0]), ms);
    return JS_NewUint32(ctx, id);
}

static JSValue js_setTimeout(JSContext* ctx, JSValueConst, int argc,
                             JSValueConst* argv) {
    return timer_set_common(ctx, argc, argv, false);
}

static JSValue js_setInterval(JSContext* ctx, JSValueConst, int argc,
                              JSValueConst* argv) {
    return timer_set_common(ctx, argc, argv, true);
}

static JSValue js_timer_clear(JSContext* ctx, JSValueConst, int argc,
                              JSValueConst* argv) {
    if (argc < 1 || !JS_IsNumber(argv[0])) return JS_UNDEFINED; // 宽松：非数字忽略
    int64_t id = 0;
    JS_ToInt64(ctx, &id, argv[0]);
    bindings_of(ctx)->timer_cancel(static_cast<uint32_t>(id));
    return JS_UNDEFINED;
}

// ---------------- 类生命周期 ----------------

JsBindings::JsBindings(JsEngine& engine) : eng_(engine) {}

JsBindings::~JsBindings() { teardown_values(); }

void JsBindings::teardown_values() {
    if (!ctx_) return;
    for (auto& kv : element_wraps_) JS_FreeValue(ctx_, kv.second);
    element_wraps_.clear();
    for (auto& kv : click_listeners_)
        for (JSValue f : kv.second) JS_FreeValue(ctx_, f);
    click_listeners_.clear();
    for (Timer& t : timers_) JS_FreeValue(ctx_, t.func);
    timers_.clear();
    if (!JS_IsUndefined(element_proto_)) JS_FreeValue(ctx_, element_proto_);
    element_proto_ = JS_UNDEFINED;
    if (!JS_IsUndefined(document_obj_)) JS_FreeValue(ctx_, document_obj_);
    document_obj_ = JS_UNDEFINED;
    ctx_ = nullptr;
}

JSValue JsBindings::element_wrap(Node* n) {
    auto it = element_wraps_.find(n);
    if (it != element_wraps_.end()) return JS_DupValue(ctx_, it->second);

    JSValue el = JS_NewObjectProtoClass(ctx_, element_proto_, element_class_id_);
    JS_SetOpaque(el, n);

    // style 子对象：ES Proxy，trap 经 func_data 携带 element 包装
    JSValue target = JS_NewObject(ctx_);
    JSValue handler = JS_NewObject(ctx_);
    JSValueConst trap_data[1] = {el};
    JS_SetPropertyStr(ctx_, handler, "get",
                      JS_NewCFunctionData(ctx_, style_get_trap, 2, 0, 1, trap_data));
    JS_SetPropertyStr(ctx_, handler, "set",
                      JS_NewCFunctionData(ctx_, style_set_trap, 3, 0, 1, trap_data));
    JSValue global = JS_GetGlobalObject(ctx_);
    JSValue proxy_ctor = JS_GetPropertyStr(ctx_, global, "Proxy");
    JSValueConst proxy_args[2] = {target, handler};
    JSValue style_proxy = JS_CallConstructor(ctx_, proxy_ctor, 2, proxy_args);
    JS_FreeValue(ctx_, proxy_ctor);
    JS_FreeValue(ctx_, global);
    JS_FreeValue(ctx_, target);
    JS_FreeValue(ctx_, handler);
    if (JS_IsException(style_proxy)) {
        eng_.take_exception("style-proxy"); // 防御：Proxy 理论上不会失败
        style_proxy = JS_NewObject(ctx_);
    }
    JS_SetPropertyStr(ctx_, el, "style", style_proxy); // 消费 style_proxy

    element_wraps_[n] = JS_DupValue(ctx_, el); // 缓存自持一份
    return el;                                 // 新引用归调用方
}

void JsBindings::add_click_listener(Node* n, JSValue func) {
    click_listeners_[n].push_back(func); // 取所有权
}

uint32_t JsBindings::timer_add(bool repeating, JSValue func, int64_t delay_ms) {
    Timer t;
    t.id = next_timer_id_++;
    t.func = func;
    t.repeating = repeating;
    if (delay_ms < 0) delay_ms = 0;
    t.interval_ms = repeating ? (std::max<int64_t>(delay_ms, 1)) : delay_ms;
    t.next_fire = std::chrono::steady_clock::now() +
                  std::chrono::milliseconds(delay_ms);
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

bool JsBindings::register_all(JSContext* ctx, Node* document_root) {
    ctx_ = ctx;
    document_root_ = document_root;
    JS_SetContextOpaque(ctx, this);

    // Element 类（Node* 所有权归 C++ 树，无需 finalizer）
    JSRuntime* rt = JS_GetRuntime(ctx);
    JS_NewClassID(rt, &element_class_id_);
    JSClassDef def = {};
    def.class_name = "Element";
    if (JS_NewClass(rt, element_class_id_, &def) != 0) {
        eng_.take_exception("register_all");
        return false;
    }
    element_proto_ = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, element_proto_, kElementProps,
                               static_cast<int>(sizeof(kElementProps) /
                                                sizeof(kElementProps[0])));

    // document 对象
    document_obj_ = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, document_obj_, kDocumentProps,
                               static_cast<int>(sizeof(kDocumentProps) /
                                                sizeof(kDocumentProps[0])));
    JSValue body = element_wrap(document_root_);
    JS_SetPropertyStr(ctx, document_obj_, "body", body); // 消费 body

    // 全局注入（沙箱：除 document/console/timers/__expect 外无任何 std/IO）
    JSValue global = JS_GetGlobalObject(ctx);
    // JS_SetPropertyStr 消费传入值 → dup 一份交出，成员引用仍归本对象
    JS_SetPropertyStr(ctx, global, "document",
                      JS_DupValue(ctx, document_obj_));

    JSValue console = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console, "log",
                      JS_NewCFunctionMagic(ctx, console_dispatch, "log", 1, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(ctx, console, "warn",
                      JS_NewCFunctionMagic(ctx, console_dispatch, "warn", 1, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(ctx, console, "error",
                      JS_NewCFunctionMagic(ctx, console_dispatch, "error", 1, JS_CFUNC_generic_magic, 2));
    JS_SetPropertyStr(ctx, console, "info",
                      JS_NewCFunctionMagic(ctx, console_dispatch, "info", 1, JS_CFUNC_generic_magic, 3));
    JS_SetPropertyStr(ctx, global, "console", console);

    JS_SetPropertyStr(ctx, global, "setTimeout",
                      JS_NewCFunction(ctx, js_setTimeout, "setTimeout", 1));
    JS_SetPropertyStr(ctx, global, "setInterval",
                      JS_NewCFunction(ctx, js_setInterval, "setInterval", 1));
    JS_SetPropertyStr(ctx, global, "clearTimeout",
                      JS_NewCFunction(ctx, js_timer_clear, "clearTimeout", 1));
    JS_SetPropertyStr(ctx, global, "clearInterval",
                      JS_NewCFunction(ctx, js_timer_clear, "clearInterval", 1));

    JS_SetPropertyStr(ctx, global, "__expect",
                      JS_NewCFunction(ctx, expect_fn, "__expect", 2));

    JS_FreeValue(ctx, global);
    return true;
}

bool JsBindings::dispatch_click(Node* target, int client_x, int client_y) {
    auto it = click_listeners_.find(target);
    if (it == click_listeners_.end() || it->second.empty()) return false;

    reset_prevent_default();

    JSValue event = JS_NewObject(ctx_);
    JS_SetPropertyStr(ctx_, event, "type", JS_NewString(ctx_, "click"));
    JS_SetPropertyStr(ctx_, event, "target", element_wrap(target)); // 消费 wrap
    JS_SetPropertyStr(ctx_, event, "clientX", JS_NewInt32(ctx_, client_x));
    JS_SetPropertyStr(ctx_, event, "clientY", JS_NewInt32(ctx_, client_y));
    JS_SetPropertyStr(ctx_, event, "preventDefault",
                      JS_NewCFunction(ctx_, ev_preventDefault, "preventDefault", 0));

    JSValueConst ev = event;
    for (JSValue f : it->second) {
        eng_.begin_phase(JsEngine::kCallbackBudgetMs);
        JSValue r = JS_Call(ctx_, f, JS_UNDEFINED, 1, &ev);
        eng_.end_phase();
        if (JS_HasException(ctx_)) eng_.take_exception("click-callback");
        JS_FreeValue(ctx_, r);
    }
    JS_FreeValue(ctx_, event);
    return prevent_default_count() > 0;
}

int JsBindings::pump_timers() {
    int fired = 0;
    for (;;) {
        auto now = std::chrono::steady_clock::now();
        // 取最早到期且已到期的一项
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
        JSValue func = best->func; // 表内引用；调用期间表可能被回调修改

        eng_.begin_phase(JsEngine::kCallbackBudgetMs);
        JSValue r = JS_Call(ctx_, func, JS_UNDEFINED, 0, nullptr);
        eng_.end_phase();
        fired++;
        if (JS_HasException(ctx_)) eng_.take_exception("timer-callback");
        JS_FreeValue(ctx_, r);

        // 回调可能增删定时器（含自删/自清），按 id 重新定位
        auto it2 = std::find_if(timers_.begin(), timers_.end(),
                                [id](const Timer& t) { return t.id == id; });
        if (it2 == timers_.end()) continue; // 已被回调取消
        if (repeating) {
            // 顺延一拍；若已落后多拍只补一拍（防连发轰炸）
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
