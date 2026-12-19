// ============================================================
// JsBrowserStub.cpp —— qjs 缺失（SIMPLEADER_JS_ENABLED=OFF）时的 JS 引擎占位实现
//
// 设计意图（见 cmake/deps.cmake）：未安装 quickjs-ng 的环境「降级为不执行脚本，
// 保证仍能构建阅读器主体」。此前只关了 jsengine 目标，app_wx/测试仍引用 srjs2::
// 符号，链接期直接失败（LNK2019），降级路径实际上不成立。这里提供同签名的空实现：
//   * 所有「执行/派发/查询」返回 false / 空，宿主走「本章无脚本」分支；
//   * drop/drop_others 为幂等空操作（无引擎实例）；
//   * options_of 返回默认 RunOptions（宿主只读 budget 字段，不会被使用）。
// 该实现不含任何 Win32 依赖，跨平台同源；qjs 可用时由 src/Engine/JsBrowser.cpp 取代。
// ============================================================
#include "../Engine/JsBrowser.h"

namespace srjs2 {

RunResult run_on_document(litehtml::document*, const std::string&, const RunOptions&)
{
    return RunResult{};
}

std::string serialize_document(litehtml::document*) { return std::string(); }

std::string serialize_document(litehtml::document*, const std::string& src_html)
{
    // 无引擎时不改写 DOM：原样返回调用方给的 HTML，序列化回退路径不发生内容丢失。
    return src_html;
}

bool run_and_persist(litehtml::document*, const std::string&, const RunOptions&, RunResult* out)
{
    if (out) *out = RunResult{};
    return false;
}

bool dispatch_click(litehtml::document*, const std::shared_ptr<litehtml::element>&)
{
    return false;   // 无监听器 → 不阻止默认行为
}

bool is_dirty(litehtml::document*) { return false; }

bool take_serialized(litehtml::document*, std::string&) { return false; }

std::string source_html(litehtml::document*) { return std::string(); }

RunOptions options_of(litehtml::document*) { return RunOptions{}; }

bool reflow(litehtml::document*) { return false; }

void drop(litehtml::document*) {}

void drop_others(litehtml::document*) {}

std::size_t live_engine_count() { return 0; }

} // namespace srjs2
