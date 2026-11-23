// main.cpp — jsproto 测试驱动
// 流程：构建 mini-DOM → 每用例全新 JsEngine + JsBindings → 装载并运行 JS →
//       C++ 侧断言观察结果（JS 侧另有 __expect 双保险）。
// 设计对应 docs/analysis/jsproto-design.md 第 4 节。
#include "js_bindings.h"
#include "js_engine.h"
#include "mini_dom.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace jsproto;
namespace fs = std::filesystem;

// ---------------- mini-DOM 测试树 ----------------
// 与真实章节 HTML 同构：id/class/嵌套/文本节点；btn-a/btn-b/timer-log/tick-log
// 供事件与定时器用例使用。
static NodePtr build_test_doc() {
    auto root = create_element("body");
    Node* header = append_element(root.get(), create_element("div", "header", {"title", "main"}));
    append_element(header, create_element("h1"), "Sample Book");
    append_element(header, create_element("p", "", {"author"}), "Author X");

    Node* content = append(root.get(), create_element("div", "content"));
    append_element(content, create_element("p", "", {"para", "first"}), "First paragraph.");
    append_element(content, create_element("p", "", {"para"}), "Second paragraph.");
    append_element(content, create_element("span", "note-1", {"note", "hidden"}), "Note one");
    append_element(content, create_element("button", "btn-a"), "Button A");
    append_element(content, create_element("button", "btn-b"), "Button B");
    append(content, create_element("div", "timer-log"));
    append(content, create_element("div", "tick-log"));

    Node* toc = append(root.get(), create_element("ul", "toc"));
    append_element(toc, create_element("li", "", {"toc-item"}), "Chapter 1");
    append_element(toc, create_element("li", "", {"toc-item"}), "Chapter 2");
    return root;
}

// ---------------- 检查工具 ----------------

struct Check {
    std::string name;
    bool ok = false;
};

static std::vector<Check> g_checks;
static void check(const std::string& name, bool ok) {
    g_checks.push_back({name, ok});
    std::printf("  [check %s] %s\n", ok ? "ok" : "FAIL", name.c_str());
}

static bool contains(const std::vector<std::string>& v, const std::string& needle) {
    for (const auto& s : v)
        if (s.find(needle) != std::string::npos) return true;
    return false;
}

static std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// argv[0] 透传（find_test_file 内部使用）
static const char* g_argv0 = "";

static fs::path find_test_file(const std::string& name, const fs::path& tests_dir_hint) {
    std::vector<fs::path> dirs;
    if (!tests_dir_hint.empty()) dirs.push_back(tests_dir_hint);
    fs::path exe_dir;
    try {
        exe_dir = fs::absolute(fs::path(g_argv0)).parent_path();
    } catch (...) {
        exe_dir = fs::current_path();
    }
    dirs.push_back(exe_dir / "tests");
    dirs.push_back(exe_dir / ".." / "tests");
    dirs.push_back(exe_dir / ".." / ".." / "tests");
    dirs.push_back(fs::current_path() / "tests");
    dirs.push_back(fs::current_path() / ".." / "tests");
    for (const auto& d : dirs) {
        fs::path p = d / name;
        if (fs::exists(p)) return p;
    }
    return {};
}

// ---------------- 各用例的 C++ 侧断言 ----------------

static bool expectations_all_ok(JsEngine& engine, bool require_nonempty = true) {
    if (require_nonempty && engine.expectations.empty()) return false;
    for (const auto& e : engine.expectations)
        if (!e.ok) return false;
    return true;
}

// 泵定时器至静默（上限 5s 真实时间，防呆）
static void pump_until_quiet(JsBindings& bindings) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (bindings.pending_timers() > 0 &&
           std::chrono::steady_clock::now() < deadline) {
        int fired = bindings.pump_timers();
        if (fired == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

static void run_case(const std::string& name, bool eval_ok, Node* root,
                     JsEngine& engine, JsBindings& bindings) {
    if (name == "t01_dom_query") {
        check("eval-ok", eval_ok);
        Node* note = find_by_id(root, "note-1");
        check("cpp-textcontent-readback",
              note && note->text_content() == "changed by JS");
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t02_style_rw") {
        check("eval-ok", eval_ok);
        Node* content = find_by_id(root, "content");
        check("cpp-style-color",
              content && content->style.count("color") &&
                  content->style.at("color") == "blue");
        check("cpp-style-fontsize",
              content && content->style.count("fontSize") &&
                  content->style.at("fontSize") == "14px");
        check("cpp-style-display-removed",
              content && content->style.count("display") == 0);
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t03_events") {
        check("eval-ok", eval_ok);
        Node* a = find_by_id(root, "btn-a");
        Node* b = find_by_id(root, "btn-b");
        Node* li = find_by_id(root, "toc") ? find_by_id(root, "toc")->children[0].get()
                                           : nullptr;
        bool pd_a = bindings.dispatch_click(a, 10, 20);
        check("dispatch-a-no-preventdefault", !pd_a);
        check("dispatch-a-style-writeback",
              a && a->style.count("background") &&
                  a->style.at("background") == "yellow");
        bool pd_b = bindings.dispatch_click(b, 5, 5);
        check("dispatch-b-preventdefault", pd_b);
        check("dispatch-b-text-writeback",
              b && b->text_content() == "clicked B");
        bool unhandled = bindings.dispatch_click(li, 0, 0);
        check("dispatch-unregistered-noop",
              !unhandled && li && li->text_content() == "Chapter 1");
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t04_timers") {
        check("eval-ok", eval_ok);
        pump_until_quiet(bindings);
        check("pump-quiet", bindings.pending_timers() == 0);
        Node* tlog = find_by_id(root, "timer-log");
        Node* klog = find_by_id(root, "tick-log");
        check("cpp-timeout-fired-once",
              tlog && tlog->text_content() == "A");
        check("cpp-interval-fired-exactly-3",
              klog && klog->text_content() == "III");
        check("no-js-error", engine.last_error().empty());
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t05_watchdog") {
        check("eval-ok", eval_ok); // 脚本本身只注册 setTimeout
        int fired = bindings.pump_timers(); // 回调内死循环 → 500ms 看门狗中止
        check("watchdog-callback-fired", fired == 1);
        check("watchdog-error-interrupted",
              engine.last_error().find("interrupted") != std::string::npos);
        check("watchdog-timer-removed", bindings.pending_timers() == 0);
        std::printf("  (watchdog last_error: %s)\n", engine.last_error().c_str());
    } else if (name == "t06_memlimit") {
        check("eval-failed-as-expected", !eval_ok);
        check("memlimit-error-reported",
              engine.last_error().find("memory") != std::string::npos);
        std::printf("  (memlimit last_error: %s)\n",
                    engine.last_error().substr(0, 200).c_str());
    } else if (name == "t07_console") {
        check("eval-ok", eval_ok);
        const auto& log = engine.console_log;
        check("console-log", contains(log, "[log] hello 42"));
        check("console-warn", contains(log, "[warn] careful"));
        check("console-error", contains(log, "[error] bad! [object Object]"));
        check("console-info", contains(log, "[info] info here"));
        check("js-expectations", expectations_all_ok(engine));
    }
}

struct TestResult {
    std::string name;
    bool pass = false;
    std::string detail;
};

static TestResult run_test(const std::string& name, const fs::path& js_path) {
    TestResult result;
    result.name = name;
    g_checks.clear();

    auto root = build_test_doc();
    Node* raw_root = root.get();

    JsEngine engine;
    JsBindings bindings(engine);
    std::string fatal;
    if (!engine.init()) {
        fatal = "engine.init failed: " + engine.last_error();
    } else if (!bindings.register_all(engine.ctx(), raw_root)) {
        fatal = "register_all failed: " + engine.last_error();
    } else {
        std::string code = read_file(js_path);
        if (code.empty()) {
            fatal = "test script empty/missing: " + js_path.string();
        } else {
            bool eval_ok = engine.eval(code, js_path.filename().string());
            run_case(name, eval_ok, raw_root, engine, bindings);
        }
    }

    if (fatal.empty()) {
        for (const auto& c : g_checks) {
            if (!c.ok) {
                fatal = "check failed: " + c.name;
                break;
            }
        }
    }
    result.pass = fatal.empty();
    result.detail = fatal;
    return result;
}

// ---------------- main ----------------

int main(int argc, char** argv) {
    g_argv0 = argc > 0 ? argv[0] : "";

    fs::path tests_dir_hint;
    if (argc > 1) tests_dir_hint = argv[1];

    std::vector<std::string> tests = {
        "t01_dom_query.js", "t02_style_rw.js", "t03_events.js", "t04_timers.js",
        "t05_watchdog.js",  "t06_memlimit.js", "t07_console.js",
    };

    std::printf("=== jsproto tests (quickjs-ng standalone prototype) ===\n");
    auto t0 = std::chrono::steady_clock::now();

    std::vector<TestResult> results;
    for (const auto& t : tests) {
        std::string base = t.substr(0, t.size() - 3); // 去 .js
        std::printf("\n--- %s ---\n", base.c_str());
        fs::path path = find_test_file(t, tests_dir_hint);
        if (path.empty()) {
            results.push_back({base, false, "test file not found: " + t});
            std::printf("  [FAIL] test file not found: %s\n", t.c_str());
            continue;
        }
        TestResult r = run_test(base, path);
        std::printf("  => [%s] %s%s%s\n", r.pass ? "PASS" : "FAIL", base.c_str(),
                    r.detail.empty() ? "" : " — ", r.detail.c_str());
        results.push_back(r);
    }

    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    int failed = 0;
    std::printf("\n=== summary ===\n");
    for (const auto& r : results) {
        std::printf("  [%s] %s%s%s\n", r.pass ? "PASS" : "FAIL", r.name.c_str(),
                    r.detail.empty() ? "" : " — ", r.detail.c_str());
        if (!r.pass) failed++;
    }
    std::printf("total: %zu, failed: %d, wall: %.2fs\n", results.size(), failed, secs);
    return failed == 0 ? 0 : 1;
}
