// main.cpp — jsproto 测试驱动
// 流程：构建内存 DOM → 每用例全新 JsEngine + JsBindings → 装载并运行 JS →
//       C++ 侧断言观察结果（JS 侧另有 __expect 双保险）。
// 设计对应 docs/analysis/jsproto-design.md 第 4 节。
#include "DomHtml.h"
#include "JsBindings.h"
#include "JsEngine.h"
#include "MiniDom.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace jsproto;
namespace fs = std::filesystem;

// ---------------- 测试树 ----------------
// 与真实章节 HTML 同构：id/class/嵌套/文本节点；btn-a/btn-b/timer-log/tick-log
// 供事件与定时器用例使用。
static NodePtr build_test_doc() {
    auto root = make_element("body");

    auto add = [](Node* parent, NodePtr child, const std::string& text) -> Node* {
        Node* raw = child.get();
        if (!text.empty()) append_child(raw, make_text(text));
        append_child(parent, std::move(child));
        return raw;
    };

    Node* header = add(root.get(), make_element("div"), "");
    header->attr_set("id", "");
    header->classes = {"title", "main"};
    add(header, make_element("h1"), "Sample Book");
    add(header, make_element("p"), "Author X")->classes = {"author"};

    Node* content = add(root.get(), make_element("div"), "");
    content->attr_set("id", "content");
    add(content, make_element("p"), "First paragraph.")->classes = {"para", "first"};
    add(content, make_element("p"), "Second paragraph.")->classes = {"para"};
    Node* note = add(content, make_element("span"), "Note one");
    note->attr_set("id", "note-1");
    note->classes = {"note", "hidden"};
    add(content, make_element("button"), "Button A")->attr_set("id", "btn-a");
    add(content, make_element("button"), "Button B")->attr_set("id", "btn-b");
    add(content, make_element("div"), "")->attr_set("id", "timer-log");
    add(content, make_element("div"), "")->attr_set("id", "tick-log");

    Node* toc = add(root.get(), make_element("ul"), "");
    toc->attr_set("id", "toc");
    add(toc, make_element("li"), "Chapter 1")->classes = {"toc-item"};
    add(toc, make_element("li"), "Chapter 2")->classes = {"toc-item"};

    // 新 DOM 用例专用挂点
    add(root.get(), make_element("div"), "")->attr_set("id", "ih-host");
    add(root.get(), make_element("div"), "")->attr_set("id", "crud-host");
    add(root.get(), make_element("div"), "")->attr_set("id", "sel-host");
    add(root.get(), make_element("div"), "")->attr_set("id", "attr-host");
    Node* ev = add(root.get(), make_element("div"), "outer");
    ev->attr_set("id", "ev-outer");
    Node* inner = add(ev, make_element("div"), "inner");
    inner->attr_set("id", "ev-inner");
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
    } else if (name == "t08_inner_html") {
        check("eval-ok", eval_ok);
        Node* host = find_by_id(root, "ih-host");
        check("cpp-innerhtml-written",
              host && serialize_node(host).find("class=\"y\"") != std::string::npos &&
              host->text_content().find("replaced") != std::string::npos);
        Node* ns = find_by_id(root, "math-ns");
        check("cpp-createElementNS-ns",
              ns && ns->ns == "http://www.w3.org/1998/Math/MathML");
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t09_node_crud") {
        check("eval-ok", eval_ok);
        Node* host = find_by_id(root, "crud-host");
        check("cpp-children-after-crud",
              host && host->children.size() == 2);
        Node* first = host ? host->first_child() : nullptr;
        check("cpp-first-text", first && first->text_content() == "kept");
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t10_selectors") {
        check("eval-ok", eval_ok);
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t11_class_attrs") {
        check("eval-ok", eval_ok);
        Node* host = find_by_id(root, "attr-host");
        check("cpp-classlist-writeback",
              host && std::find(host->classes.begin(), host->classes.end(), std::string("on")) !=
                          host->classes.end());
        check("cpp-attr-writeback", host && host->attr_get("data-k") == "v2");
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t12_events_bubble") {
        check("eval-ok", eval_ok);
        Node* outer = find_by_id(root, "ev-outer");
        check("cpp-bubble-outer-saw",
              outer && outer->text_content().find("outer-saw") != std::string::npos);
        check("js-expectations", expectations_all_ok(engine));
    } else if (name == "t13_uaf_reentry") {
        // UAF 回归：回调内自删（clearTimeout/removeEventListener 自身）。
        // 修复前 pump_timers/dispatch_event 浅拷贝 JSValue，自删释放表内唯一
        // 引用后 JS_Call 继续执行 → 间歇 SEGFAULT。
        check("eval-ok", eval_ok);
        pump_until_quiet(bindings);
        check("pump-quiet", bindings.pending_timers() == 0);
        Node* tlog = find_by_id(root, "timer-log");
        Node* inner = find_by_id(root, "ev-inner");
        std::string tl = tlog ? tlog->text_content() : "";
        check("cpp-self-timeout-fired", tl.find('S') != std::string::npos);
        int ticks = 0;
        for (char c : tl) if (c == 'I') ticks++;
        check("cpp-interval-exact-2", ticks == 2);
        check("cpp-event-self-removed-once",
              inner && inner->text_content() == "innerE");
        check("no-js-error", engine.last_error().empty());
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
            bindings.dispatch_dom_ready();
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
        "t08_inner_html.js", "t09_node_crud.js", "t10_selectors.js",
        "t11_class_attrs.js", "t12_events_bubble.js", "t13_uaf_reentry.js",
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
