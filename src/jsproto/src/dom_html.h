// dom_html.h — 内存 DOM 的 HTML 片段解析与序列化（innerHTML/outerHTML 后备管线）
//
// 说明：sr_js 是与 core/litehtml 解耦的轻量静态库，不链接 litehtml 内嵌 gumbo；
// 这里复用章节链路（JsChapter）既有的手写 HTML 分词/属性解析管线，抽成共享模块，
// 覆盖元素/文本/注释/属性/void 标签的片段子集。完整浏览器级容错解析仍以
// litehtml/gumbo 为下游兜底（序列化结果最终交给 createFromString）。
#pragma once

#include <string>

#include "mini_dom.h"

namespace jsproto {

// 解析一段 HTML 片段，挂到返回的 DocumentFragment 节点下（所有权移交）。
// 解析失败/空输入返回空片段（无子节点）。
NodePtr parse_fragment(const std::string& html);

// 序列化单棵子树为 HTML 字符串（文本/属性转义；void 标签自闭合）。
std::string serialize_node(const Node* n);

// 文本/属性转义工具（绑定层序列化与 JsChapter 复用）
std::string escape_text(const std::string& s);
std::string escape_attr(const std::string& s);

// 是否 void 元素（自闭合，无子节点）
bool is_void_element(const std::string& tag);

} // namespace jsproto
