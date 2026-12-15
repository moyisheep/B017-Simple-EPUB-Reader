// JsBrowser.h — 章节 JavaScript 执行（quickjs-ng 全语言特性 + litehtml 真实 DOM）
//
// 取代旧 jsproto（MiniDom 预渲染）：脚本直接在 litehtml 文档树上执行，
// document.querySelector 走 litehtml Selectors 引擎；DOM 修改后同文档增量
// reflow（J5：新子树按 finalize 序吃 CSS，全树重级联+重建渲染树），元素指针
// 与 quickjs 运行时全程有效——脚本状态/监听器不重置，不做 HTML 序列化往返。
//
// 支持：内联/外部(<script src>)/module(type=module，含本地 import) 脚本、
// 定时器与微任务泵、完整 ES2023（quickjs-ng 原生）；无 IO/网络绑定。
// 安全：64MB 内存墙、1MB 栈、初始脚本 2s / 回调 500ms 看门狗。
#pragma once

#include <cstddef>
#include <functional>
#include <string>

#include <memory>

namespace litehtml {
class document;
class element;
}

namespace srjs2 {

struct RunOptions {
    // 外部脚本/module import：href → 源码（宿主按章节目录解包；空 = 不可用）。
    std::function<bool(const std::string& href, std::string& code_out)> resolver;
    int script_budget_ms = 2000;     // 每个初始脚本
    int callback_budget_ms = 500;    // 定时器/事件回调
    int total_budget_ms = 4000;      // 单份文档 / 单次事件总预算（跨脚本、微任务、定时器泵）
    int max_scripts = 64;            // 单章脚本数上限
    int max_timers = 256;            // 同时活跃定时器上限
    int max_nodes = 20000;           // 引擎句柄表节点上限（含脚本创建元素）
    std::size_t mem_limit = 64ull << 20;
    std::size_t stack_limit = 1ull << 20;
    // true：初始脚本/定时器阶段的 DOM 写操作不落盘（仅注册监听器）。
    // J5 后主链路不再使用（同文档 reflow 无需二次附着）；保留给序列化回退路径。
    bool suppress_mutations = false;
};

struct RunResult {
    bool ran = false;          // 章节内确有脚本并执行
    bool dirty = false;        // DOM 被修改（宿主应调 reflow + render）
    int scripts = 0;           // 已执行脚本数
    int console_lines = 0;
    std::string error;         // 首个脚本错误（非致命）
    std::string html;          // run_on_document（临时引擎）dirty 时的序列化结果
};

// 在已创建的 litehtml 文档上执行章节脚本（原始 html 用于提取脚本顺序与内容）。
RunResult run_on_document(litehtml::document* doc, const std::string& html,
                          const RunOptions& opts);

// 整文档 → HTML（跳过已执行的 script；属性来自 html_tag 的完整属性表）。
std::string serialize_document(litehtml::document* doc);
// 带原始 HTML 的重载：<style> 块按文档顺序原文回填（el_style 树内取不到 CSS 文本）。
std::string serialize_document(litehtml::document* doc, const std::string& src_html);

// ---- 常驻引擎（J2：点击事件闭环）----
// 与 run_on_document 的区别：runtime/context 与监听器注册在文档生命周期内保留，
// 供宿主在用户点击时派发事件。以文档指针为键，宿主在文档销毁/替换时 drop。
bool run_and_persist(litehtml::document* doc, const std::string& html,
                     const RunOptions& opts, RunResult* out = nullptr);

// 向目标元素（及其祖先链）派发 click；返回 true = preventDefault（宿主应阻断默认行为）。
bool dispatch_click(litehtml::document* doc,
                    const std::shared_ptr<litehtml::element>& target);

// 事件导致的 DOM 变更查询/序列化。
bool is_dirty(litehtml::document* doc);
bool take_serialized(litehtml::document* doc, std::string& html);
std::string source_html(litehtml::document* doc);
RunOptions options_of(litehtml::document* doc);

// J5：同文档增量 reflow——DOM 写操作后调用（脚本/事件回调结束时自动调）。
// 新增子树按 finalize 序初始化样式，全树刷新级联并重建渲染树；元素指针与
// quickjs 运行时保持有效（脚本状态不重置）。返回 true = 确有变更并已 reflow；
// 调用方随后 doc->render(width) 完成布局。dirty 标记随之清除。
bool reflow(litehtml::document* doc);

// 释放绑定到该文档的常驻引擎；drop_others 保留 keep 对应项（限流，防引擎堆积）。
void drop(litehtml::document* doc);
void drop_others(litehtml::document* keep);

// A-3：常驻引擎注册表条目数（测试/诊断；锁内读取，不暴露内部表）。
std::size_t live_engine_count();

} // namespace srjs2
