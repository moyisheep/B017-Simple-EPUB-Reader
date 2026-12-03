// mini_dom.h — jsproto 内存 DOM 模型（quickjs-ng 绑定层的后备树）
//
// 设计定位：当前产品链路是「章节 HTML → 解析进本内存树 → JS 在树上执行 →
// 序列化回 HTML → litehtml 排版」（见 src/js/JsChapter.cpp）。本模型覆盖
// DOM 规范的常用节点类型与树操作面，作为 quickjs 绑定层的后备存储；
// 未来接入 litehtml 活树时，字段与 litehtml element 读取面一一映射
// （tag→get_tag，id/classes→get_attr，style→m_style 写入，text→get_text）。
//
// 节点类型对齐 DOM nodeType：Element=1, Attr=2, Text=3, Comment=8,
// Document=9, DocumentFragment=11。
#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace jsproto {

enum DomNodeType {
    NODE_ELEMENT = 1,
    NODE_ATTR = 2,
    NODE_TEXT = 3,
    NODE_COMMENT = 8,
    NODE_DOCUMENT = 9,
    NODE_FRAGMENT = 11,
};

struct Node;
using NodePtr = std::unique_ptr<Node>;

struct Node {
    int type = NODE_ELEMENT;
    std::string tag;            // 元素小写标签；"#text"/"#comment"/"#document"/"#fragment"
    std::string ns;             // namespaceURI（createElementNS 记录）
    std::string id;             // get_attr("id") 的模拟
    std::vector<std::string> classes; // get_attr("class") 空白拆分
    std::map<std::string, std::string> attrs; // 其余属性（键小写）
    std::map<std::string, std::string> style; // 内联样式（CSSStyleDeclaration 后备）
    std::string text;          // 仅 Text/Comment 使用
    std::vector<NodePtr> children;
    Node* parent = nullptr;
    Node* owner = nullptr;     // 所属文档节点（跨树节点创建时回填）

    bool is_text() const { return type == NODE_TEXT; }
    bool is_comment() const { return type == NODE_COMMENT; }
    bool is_element() const { return type == NODE_ELEMENT; }
    bool is_document() const { return type == NODE_DOCUMENT; }
    bool is_fragment() const { return type == NODE_FRAGMENT; }

    // DOM nodeName 语义：元素 = 大写标签；#text/#comment/#document/#fragment 原名
    std::string node_name() const;
    // DOM nodeValue 语义：Text/Comment 返回文本；元素/文档返回 null（C++ 侧空串区分）
    std::string node_value() const;

    std::string class_name() const;
    void set_class_name(const std::string& v);

    std::string text_content() const;
    void set_text_content(const std::string& v);

    Node* first_child() const;
    Node* last_child() const;
    Node* next_sibling() const;
    Node* prev_sibling() const;
    bool has_child_nodes() const;

    // 属性同步：setAttribute 落到 attrs 时同步 id/classes 镜像
    void attr_set(const std::string& name, const std::string& value);
    void attr_remove(const std::string& name);
    bool attr_has(const std::string& name) const;
    std::string attr_get(const std::string& name) const;
};

// ---------------- 树构建 helpers ----------------

NodePtr make_document();
NodePtr make_element(const std::string& tag, const std::string& ns = "");
NodePtr make_text(const std::string& text);
NodePtr make_comment(const std::string& text);
NodePtr make_fragment();

// 接管 child 所有权挂到 parent 末尾，返回裸指针便于后续操作
Node* append_child(Node* parent, NodePtr child);
// 在 ref 之前插入；ref==nullptr 等价 append_child。返回裸指针
Node* insert_before(Node* parent, NodePtr child, Node* ref);
// 摘下 child（所有权移交返回值）；child 不在 parent 下返回 nullptr
NodePtr detach_child(Node* parent, Node* child);
// 从父树摘除并销毁整棵子树
void remove_subtree(Node* child);
// 深拷贝 src（deep=false 仅拷节点本身）；owner 由调用方回填
NodePtr clone_node(const Node* src, bool deep);

// ---------------- 查询（选择器引擎，见 dom_selector.cpp）----------------

Node* find_by_id(Node* root, const std::string& id);

// 选择器求值：逗号分组，支持 tag / * / #id / .class / [attr] / [attr=v] /
// [attr~=v] / :first-child / :last-child / :not(简单组)，后代（空格）与子（>）
// 组合器。返回按文档序（先序）去重的命中列表；root 自身不含在结果内。
std::vector<Node*> select(Node* root, const std::string& selector);
// 单命中 = select 的第一项；无命中返回 nullptr
Node* select_one(Node* root, const std::string& selector);

// 简单选择器（单组、无组合器），供 select 与绑定层 matches/closest 复用
struct SimpleSelector {
    std::string tag;      // 空 或 "*" 表示任意
    std::string id;
    std::vector<std::string> classes;
    std::vector<std::string> attrs;      // 存在性选择器 [x]
    std::vector<std::pair<std::string, std::string>> attr_eq; // [x=v]
    bool first_child = false;
    bool last_child = false;
    bool empty() const {
        return tag.empty() && id.empty() && classes.empty() && attrs.empty() &&
               attr_eq.empty() && !first_child && !last_child;
    }
};
// 解析单个简单选择器；失败 *ok=false 且 out 为空
bool parse_simple_selector(const std::string& s, SimpleSelector& out, bool* ok = nullptr);
bool matches(const Node* n, const SimpleSelector& sel);

} // namespace jsproto
