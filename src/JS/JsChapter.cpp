// JsChapter.cpp — 章节 JS 执行与 DOM 回写
//
// 复用 jsproto 已验证的 JsEngine / JsBindings / 内存 DOM（同一 quickjs-ng 沙箱）。
// 主项目侧只新增这一层适配：
//   1) 快速判定是否有 <script>，无脚本时原样返回（绝大多数章节零开销、零渲染差异）；
//   2) 有脚本时把 HTML 解析进内存 DOM（共享 dom_html 片段管线）；
//   3) 逐段 eval（初始脚本 2s / 回调 500ms 看门狗、64MB 内存墙）；
//   4) 泵一轮到期定时器，让 setTimeout(0) 生效；
//   5) 把 JS 对 DOM 的修改序列化回 HTML，交给 litehtml。
// 沙箱不注册文件/网络/进程绑定；脚本错误不致命，阅读器继续渲染。
#include "JsChapter.h"

#include "../JsProto/DomHtml.h"
#include "../JsProto/JsBindings.h"
#include "../JsProto/JsEngine.h"
#include "../JsProto/MiniDom.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <string>
#include <vector>

namespace srjs {
namespace {

using jsproto::Node;
using jsproto::NodePtr;

bool has_script_tag(const std::string& html) {
    const std::string needle = "<script";
    for (size_t k = 0; k + needle.size() <= html.size(); ++k) {
        bool ok = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            const char a = static_cast<char>(std::tolower(
                static_cast<unsigned char>(html[k + j])));
            const char b = needle[j];
            if (a != b) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

// 收集内联脚本文本，并把 <script> 元素从树中摘除（执行后不进输出 HTML）。
std::vector<std::string> collect_and_strip_scripts(Node* root) {
    std::vector<std::string> scripts;
    std::function<void(Node*)> walk = [&](Node* n) {
        std::vector<Node*> kill;
        for (auto& c : n->children) {
            if (c->is_element() && c->tag == "script") {
                if (!c->attr_has("src")) scripts.push_back(c->text_content());
                kill.push_back(c.get());
            } else {
                walk(c.get());
            }
        }
        for (Node* k : kill) jsproto::detach_child(n, k);
    };
    walk(root);
    return scripts;
}

} // namespace

ChapterResult run_chapter_scripts(const std::string& html, bool enable) {
    ChapterResult r;
    r.html = html;
    if (!enable || !has_script_tag(html)) return r;   // 无脚本：零解析、零渲染差异

    NodePtr doc = jsproto::make_document();
    NodePtr frag = jsproto::parse_fragment(html);
    while (frag->has_child_nodes())
        jsproto::append_child(doc.get(), jsproto::detach_child(frag.get(), frag->first_child()));

    std::vector<std::string> scripts = collect_and_strip_scripts(doc.get());
    if (scripts.empty()) return r;
    r.script_count = scripts.size();

    jsproto::JsEngine engine;
    if (!engine.init()) {
        r.error = engine.last_error();
        r.html = jsproto::serialize_node(doc.get());
        return r;
    }

    jsproto::JsBindings bindings(engine);
    if (!bindings.register_all(engine.ctx(), doc.get())) {
        r.error = engine.last_error();
        r.html = jsproto::serialize_node(doc.get());
        return r;
    }

    r.executed = true;
    for (std::size_t k = 0; k < scripts.size(); ++k) {
        if (!engine.eval(scripts[k], "<script>")) {
            r.error = engine.last_error();
            break;   // 后续脚本不再执行，但继续渲染已生效的 DOM 修改
        }
        engine.drain_jobs();   // 每段 eval 后排空 Promise 微任务
    }

    bindings.dispatch_dom_ready();
    engine.drain_jobs();

    // 泵一轮到期定时器：让 setTimeout(fn, 0) / setInterval 的首批回调生效。
    // 长延时回调随引擎销毁而丢弃（后续批次收敛到 VirtualDoc worker 的 cv 超时）。
    for (int round = 0; round < 8 && bindings.pending_timers() > 0; ++round) {
        if (bindings.pump_timers() == 0) break;
        engine.drain_jobs();
    }

    r.console_lines = engine.console_log.size();
    if (r.error.empty() && !engine.last_error().empty()) r.error = engine.last_error();
    r.html = jsproto::serialize_node(doc.get());
    r.changed = (r.html != html);
    return r;
}

} // namespace srjs
