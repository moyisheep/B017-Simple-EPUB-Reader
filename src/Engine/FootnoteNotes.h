// FootnoteNotes.h — 脚注引用识别与 litehtml DOM 到 HTML 的序列化（无 wx）
//
// 阅读链路：点脚注引用 → 宿主按 href="#id" 在本章找目标元素，序列化其子树交给
// 浮层就地展示；判定不准时一律回落常规导航（宁可漏判，不要误判）。
//
// 跨容器统一判定：EPUB3 的 epub:type/role 标记、EPUB2 的 #fn1/#note1/#footnote1
// 锚点、单 HTML 的 #footnote 锚点共用同一条 classify() 规则链，不写三份判定。
#pragma once

#include <memory>
#include <string>

#include <litehtml.h>

namespace footnote {

// 单次点击的判定结论。handled=false 时调用方保持原跳转行为。
struct Decision {
    bool handled = false;      // true = 就地预览
    std::string target_id;     // 命中的同章目标 id（handled 时非空）
};

// 注释正文序列化长度上限（字符数）。超过视为「指向整节/整章」而非单条注释，
// 判不准就不接管。
constexpr std::size_t kMaxNoteChars = 4000;

// 唯一判定入口：el 为被点击的锚点元素，href 为其 href 原值。
Decision classify(litehtml::document* doc, const litehtml::element::ptr& el,
                  const std::string& href);

// 属性值按空白分词，任一 token 命中（ASCII 大小写不敏感）即 true。
bool attr_has_token(const char* value, const char* token);

// 引用侧强信号：epub:type 含 noteref / role=doc-noteref / class 含 noteref|footnote-ref。
bool is_noteref(const litehtml::element::ptr& el);

// 目标侧强信号：epub:type|role 的 footnote/endnote/rearnote，class 含 footnote 类词，
// 或这些标记在目标元素的近祖先上（如 <aside epub:type="footnote"><ol><li id="m1">）。
bool is_note_target(const litehtml::element::ptr& el);

// 锚点 id 形态：#fn1/#fn-1/#footnote1/#note1/#n1/#endnote1（大小写不敏感）。
bool is_note_fragment(const std::string& id);

// 短标记文本（[1]、¹、①、(1)、*、†、i）：返回规范化后的标记（去括号/全角/上标 →
// ASCII）；不是标记返回空串。参考序号取自链接文本或其中图片的 alt。
std::string reference_marker(const litehtml::element::ptr& el);

// 目标正文是否以同一标记开头（"1 注文…" / "[1] 注文…"）。
bool target_starts_with_marker(const std::string& target_text, const std::string& marker);

// 上标样式：<sup> 祖先、vertical-align:super，或字号明显小于父元素。
bool is_superscript(const litehtml::element::ptr& el);

// 元素纯文本（递归取文本节点，空白折叠为单空格并去首尾空白）。
std::string element_text(const litehtml::element::ptr& el);

// 仅同章片段 href（"#id"）返回 id；跨文件或空片段返回空串。
std::string same_doc_fragment(const std::string& href);

// 在文档内按 id 找元素（属性精确匹配，避开 CSS 选择器转义问题）。
litehtml::element::ptr find_by_id(litehtml::document* doc, const std::string& id);

// 序列化目标元素子树为可独立展示的 HTML（去掉 script/style/head，属性白名单，
// 文本与属性转义）。目标不存在返回空串。
std::string note_html_by_id(litehtml::document* doc, const std::string& id);

} // namespace footnote
