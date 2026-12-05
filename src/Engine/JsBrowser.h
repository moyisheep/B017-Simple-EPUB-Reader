// JsBrowser.h — 章节 JavaScript 执行（quickjs-ng 全语言特性 + litehtml 真实 DOM）
//
// 取代旧 jsproto（MiniDom 预渲染）：脚本直接在 litehtml 文档树上执行，
// document.querySelector 走 litehtml Selectors 引擎；DOM 修改后由宿主把整棵
// 文档序列化回 HTML 重建一次（新元素经正常 CSS 级联重新排版）。
//
// 支持：内联/外部(<script src>)/module(type=module，含本地 import) 脚本、
// 定时器与微任务泵、完整 ES2023（quickjs-ng 原生）；无 IO/网络绑定。
// 安全：64MB 内存墙、1MB 栈、初始脚本 2s / 回调 500ms 看门狗。
#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace litehtml {
class document;
}

namespace srjs2 {

struct RunOptions {
    // 外部脚本/module import：href → 源码（宿主按章节目录解包；空 = 不可用）。
    std::function<bool(const std::string& href, std::string& code_out)> resolver;
    int script_budget_ms = 2000;     // 每个初始脚本
    int callback_budget_ms = 500;    // 定时器/事件回调
    std::size_t mem_limit = 64ull << 20;
    std::size_t stack_limit = 1ull << 20;
};

struct RunResult {
    bool ran = false;          // 章节内确有脚本并执行
    bool dirty = false;        // DOM 被修改（需要宿主按 html 重建文档）
    int scripts = 0;           // 已执行脚本数
    int console_lines = 0;
    std::string error;         // 首个脚本错误（非致命）
    std::string html;          // dirty 时的整文档序列化结果
};

// 在已创建的 litehtml 文档上执行章节脚本（原始 html 用于提取脚本顺序与内容）。
RunResult run_on_document(litehtml::document* doc, const std::string& html,
                          const RunOptions& opts);

// 整文档 → HTML（跳过已执行的 script；属性来自 html_tag 的完整属性表）。
std::string serialize_document(litehtml::document* doc);

} // namespace srjs2
