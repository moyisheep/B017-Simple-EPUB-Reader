// js_engine.h — jsproto 独立原型：JSRuntime/JSContext 封装
// 职责：初始化/看门狗/内存限制/异常转译 + console 与测试自报的收集槽
// 设计对应 docs/analysis/jsproto-design.md 第 2.2、3 节
#pragma once

#include <chrono>
#include <string>
#include <vector>

struct JSRuntime;
struct JSContext;

namespace jsproto {

class JsEngine {
public:
    JsEngine() = default;
    ~JsEngine();
    JsEngine(const JsEngine&) = delete;
    JsEngine& operator=(const JsEngine&) = delete;

    // 创建 runtime+context，装内存墙/栈深/看门狗。不注册任何 std/IO helper。
    bool init();

    // 全局求值一段脚本（JS_EVAL_TYPE_GLOBAL）。预算 = 看门狗 deadline。
    bool eval(const std::string& code, const std::string& filename);

    // 回调阶段预算控制（事件/定时器回调统一走这里）：
    // begin_phase 设 deadline = now + budget；end_phase 恢复为无穷。
    void begin_phase(int64_t budget_ms);
    void end_phase();

    // 排空 Promise 作业（微任务）队列：quickjs 嵌入式宿主需显式执行 pending job，
    // 否则 .then 回调永不运行（MathJax 启动链即挂在此处）。返回已执行作业数。
    int drain_jobs(int max_jobs = 4096);

    // 取走 ctx 上的挂起异常并转译进 last_error_；返回是否有异常。
    bool take_exception(const std::string& where);

    const std::string& last_error() const { return last_error_; }
    void clear_last_error() { last_error_.clear(); }

    JSRuntime* rt() const { return rt_; }
    JSContext* ctx() const { return ctx_; }

    // console 输出捕获槽（console.log/warn/error/info 追加到此处）
    std::vector<std::string> console_log;
    void console_append(const std::string& level, const std::string& msg);

    // JS 测试自报槽：__expect(name, cond)
    struct Expectation {
        std::string name;
        bool ok = false;
    };
    std::vector<Expectation> expectations;
    void report_expect(const std::string& name, bool ok);

    // 预算参数（与计划书 3.5 一致）
    static constexpr size_t kDefaultMemLimit = 64ull << 20;  // 64MB
    static constexpr size_t kDefaultStackLimit = 1ull << 20; // 1MB
    static constexpr int64_t kInitialScriptBudgetMs = 2000;  // 初始脚本 2s
    static constexpr int64_t kCallbackBudgetMs = 500;        // 回调每次 500ms

private:
    JSRuntime* rt_ = nullptr;
    JSContext* ctx_ = nullptr;
    std::chrono::steady_clock::time_point deadline_ =
        std::chrono::steady_clock::time_point::max();
    std::string last_error_;

    // JS_SetInterruptHandler 回调：超预算返回 1 → quickjs 中止执行并抛异常
    static int watchdog_trampoline(JSRuntime* rt, void* opaque);
};

} // namespace jsproto
