// mini_dom.h — jsproto 独立原型：mini-DOM，模拟未来 litehtml element 的形状
// 设计对应 docs/analysis/jsproto-design.md 第 2.1 节
#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace jsproto {

// 模拟 litehtml element 的读取面：tag/id/classes/style/text。
// 字段一一映射：tag->get_tag()，id/classes->get_attr("id"/"class")，
// style->element::m_style 写入，text->get_text()。见设计文档第 5.1 节对应表。
struct Node {
    std::string tag;                          // "div"/"p"/"#text"（#text = 文本节点）
    std::string id;                           // get_attr("id") 的模拟
    std::vector<std::string> classes;         // get_attr("class") 空白拆分的模拟
    std::map<std::string, std::string> attrs; // 其余属性（未来映射 get_attr(name)）
    std::map<std::string, std::string> style; // 内联样式（未来映射 element::m_style 写入）
    std::string text;                         // 仅 #text 节点使用
    std::vector<std::unique_ptr<Node>> children;
    Node* parent = nullptr;

    bool is_text() const { return tag == "#text"; }

    // className 语义（get_attr("class") 的标准形状）
    std::string class_name() const;
    void set_class_name(const std::string& v);

    // textContent 读：递归拼接全部后代 #text（含自身若是 #text）
    std::string text_content() const;
    // textContent 写：对元素清空 children 换成单个 #text；对 #text 直接改 text
    void set_text_content(const std::string& v);
};

// ---- 树构建 helpers ----
using NodePtr = std::unique_ptr<Node>;

NodePtr create_element(const std::string& tag,
                       const std::string& id = "",
                       const std::vector<std::string>& classes = {});
NodePtr create_text(const std::string& text);
// 接管 child 所有权挂到 parent 下，返回裸指针便于后续操作
Node* append(Node* parent, NodePtr child);
// 便捷：元素直接带文本子节点
Node* append_element(Node* parent, NodePtr elem, const std::string& text = "");

// ---- 查询（简单选择器：id/class/tag，见设计文档 2.1）----
// 先序遍历 root 子树（不含 root 自身）找 id
Node* find_by_id(Node* root, const std::string& id);
// 简单选择器求值：逗号分隔多组，每组可含 tag/.class/#id 组合（如 "tag.class"、"*.cls"、"#id"）
// 不支持后代/组合器。返回按文档序（先序）去重的命中列表。
std::vector<Node*> select(Node* root, const std::string& selector);

// 单个简单选择器与节点求交（供 select 与未来绑定层复用）
struct SimpleSelector {
    std::string tag;      // 空 或 "*" 表示任意
    std::string id;
    std::vector<std::string> classes;
    bool empty() const { return tag.empty() && id.empty() && classes.empty(); }
};
// 解析一组简单选择器（不含逗号）；失败返回 empty() 且 *ok=false
SimpleSelector parse_simple_selector(const std::string& s, bool* ok = nullptr);
bool matches(const Node* n, const SimpleSelector& sel);

} // namespace jsproto
