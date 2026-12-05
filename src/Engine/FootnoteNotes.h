// FootnoteNotes.h — epub:type 脚注识别与 litehtml DOM 到 HTML 的序列化（无 wx）
//
// 阅读链路：litehtml 保留原始属性（epub:type / role），点击 noteref 锚点时
// 在宿主侧按 href="#id" 找同章目标元素，序列化其子树为独立 HTML 交给浮层面板。
// 仅同章片段（"#id"）在浮层内展示；跨文件链接仍走常规导航。
#pragma once

#include <memory>
#include <string>

#include <litehtml.h>

namespace footnote {

// 属性值按空白分词，任一 token 命中（ASCII 大小写不敏感）即 true。
bool attr_has_token(const char* value, const char* token);

// epub:type 含 noteref / role=doc-noteref / class 含 noteref|footnote-ref。
bool is_noteref(const litehtml::element::ptr& el);

// 仅同章片段 href（"#id"）返回 id；跨文件或空片段返回空串。
std::string same_doc_fragment(const std::string& href);

// 在文档内按 id 找元素（属性精确匹配，避开 CSS 选择器转义问题）。
litehtml::element::ptr find_by_id(litehtml::document* doc, const std::string& id);

// 序列化目标元素子树为可独立展示的 HTML（去掉 script/style/head，属性白名单，
// 文本与属性转义）。目标不存在返回空串。
std::string note_html_by_id(litehtml::document* doc, const std::string& id);

} // namespace footnote
