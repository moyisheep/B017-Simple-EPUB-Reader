// js_engine.cpp — jsproto 引擎封装实现
#include "js_engine.h"

#include <quickjs.h>

#include <cstdio>

namespace jsproto {

JsEngine::~JsEngine() {
    if (ctx_) JS_FreeContext(ctx_);
    if (rt_) JS_FreeRuntime(rt_);
}

int JsEngine::watchdog_trampoline(JSRuntime* rt, void* opaque) {
    (void)rt;
    auto* self = static_cast<JsEngine*>(opaque);
    return std::chrono::steady_clock::now() > self->deadline_ ? 1 : 0;
}

bool JsEngine::init() {
    rt_ = JS_NewRuntime();
    if (!rt_) {
        last_error_ = "[init] JS_NewRuntime failed";
        return false;
    }
    // 安全机制：内存墙 + 栈深限制 + 执行看门狗（设计文档第 3 节）
    JS_SetMemoryLimit(rt_, kDefaultMemLimit);
    JS_SetMaxStackSize(rt_, kDefaultStackLimit);
    JS_SetInterruptHandler(rt_, watchdog_trampoline, this);

    ctx_ = JS_NewContext(rt_);
    if (!ctx_) {
        last_error_ = "[init] JS_NewContext failed";
        return false;
    }
    // 引擎指针注入 ctx：所有绑定 C 函数经 JS_GetContextOpaque 取回（无全局单例）
    JS_SetContextOpaque(ctx_, this);
    return true;
}

void JsEngine::begin_phase(int64_t budget_ms) {
    deadline_ = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(budget_ms);
}

void JsEngine::end_phase() {
    deadline_ = std::chrono::steady_clock::time_point::max();
}

int JsEngine::drain_jobs(int max_jobs) {
    if (!rt_) return 0;
    int ran = 0;
    JSContext* pctx = nullptr;
    while (max_jobs-- > 0 && JS_IsJobPending(rt_)) {
        begin_phase(kCallbackBudgetMs);
        if (JS_ExecutePendingJob(rt_, &pctx) <= 0) { end_phase(); break; }
        end_phase();
        ++ran;
    }
    return ran;
}

bool JsEngine::eval(const std::string& code, const std::string& filename) {
    if (!ctx_) {
        last_error_ = "[eval] engine not initialized";
        return false;
    }
    last_error_.clear();
    begin_phase(kInitialScriptBudgetMs);
    JSValue result = JS_Eval(ctx_, code.data(), code.size(), filename.c_str(),
                             JS_EVAL_TYPE_GLOBAL);
    end_phase();
    if (take_exception("eval")) return false;
    JS_FreeValue(ctx_, result);
    return true;
}

bool JsEngine::take_exception(const std::string& where) {
    if (!JS_HasException(ctx_)) return false;

    JSValue exc = JS_GetException(ctx_);
    std::string msg;
    if (JS_IsError(ctx_, exc)) {
        // error.message / error.stack（可能缺省）
        JSValue m = JS_GetPropertyStr(ctx_, exc, "message");
        const char* ms = JS_ToCString(ctx_, m);
        if (ms) msg = ms;
        JS_FreeCString(ctx_, ms);
        JS_FreeValue(ctx_, m);

        JSValue st = JS_GetPropertyStr(ctx_, exc, "stack");
        const char* ss = JS_ToCString(ctx_, st);
        if (ss && *ss) msg += std::string("\n") + ss;
        JS_FreeCString(ctx_, ss);
        JS_FreeValue(ctx_, st);
    } else {
        // throw 出的非 Error 值（字符串/数字等）
        const char* s = JS_ToCString(ctx_, exc);
        if (s) msg = s;
        JS_FreeCString(ctx_, s);
    }
    JS_FreeValue(ctx_, exc);

    last_error_ = "[" + where + "] " + (msg.empty() ? "<no message>" : msg);
    return true;
}

void JsEngine::console_append(const std::string& level, const std::string& msg) {
    std::string line = "[" + level + "] " + msg;
    console_log.push_back(line);
    std::printf("%s\n", line.c_str());
}

void JsEngine::report_expect(const std::string& name, bool ok) {
    expectations.push_back({name, ok});
    std::printf("  [expect %s] %s\n", ok ? "ok" : "FAIL", name.c_str());
}

} // namespace jsproto
