// TocModel.h —— 目录栏扁平分级模型（纯标准库，零 wx，可无头测试）。
//
// UI 重设计批 6：目录栏不再用 wxTreeCtrl（缩进表示层级，长目录难读），改为
// 自绘扁平列表。本头只负责「一份节点模型 + 可见行计算 + 展开态」，渲染与
// 命中测试在 TocListView。模型一次性持有全部节点（自绘虚拟列表不再需要
// 懒加载补建子项），节点下标即稳定 id。
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

namespace toc_model {

struct Node {
    int parent = -1;
    std::vector<int> children;
    int spine = -1;        // 目标章节下标；-1 = 不可导航（说明行）
    int toc_index = -1;    // 解析器平铺序列下标（说明行/回退行为 -1）
    int depth = 0;         // 0 = 顶级
    bool note = false;     // 说明行（DjVu 逐页索引提示），不可导航
    bool expanded = false;
    std::string label;
    std::string key;       // 展开状态稳定 id（href 优先，缺则 label）
    std::string href;      // 原始 href（右键「复制链接」）
    std::string number;    // 层级编号：1 / 1.2 / 1.2.3（深层只保留末三段）
};

struct Model {
    std::vector<Node> nodes;
    std::vector<int> roots;
    std::vector<int> spineFirst;                    // spine → 首个节点下标（-1 无）
    std::unordered_map<std::string, int> keyFirst;  // key → 首个节点下标

    void clear()
    {
        nodes.clear();
        roots.clear();
        spineFirst.clear();
        keyFirst.clear();
    }
    bool empty() const { return nodes.empty(); }
};

struct Row {
    int node = -1;
    int depth = 0;
};

// 由平铺序列建模型。parents 来自 toctree::build_parents（跳跃钳制防孤儿）。
// spine < 0 的条目（解析期未命中章节）不入模型，其子项自动上提到最近祖先。
void build(Model& m, const std::vector<int>& parents, const std::vector<int>& spines,
           const std::vector<std::string>& labels, const std::vector<std::string>& keys,
           const std::vector<std::string>& hrefs, int spineCount);

// 追加一行说明（插到根列表最前；不可导航、无编号）。
int add_note(Model& m, const std::string& label);

// 追加一个顶级可导航行（无目录点时的逐章回退）。
int add_root(Model& m, int spine, const std::string& label, const std::string& key,
             const std::string& href);

// 计算 depth 与层级编号（1 / 1.2 / 1.2.3，深层只保留末三段）。build/add_* 之后调用一次。
void finalize(Model& m);

// 按展开态做深度优先展开，得到当前可见行。
void visible_rows(const Model& m, std::vector<Row>& out);

void set_expanded(Model& m, int node, bool on);
void expand_all(Model& m);
void collapse_all(Model& m);
// 展开 node 的全部祖先（expandSelf=true 时连自身一起展开）。
void reveal(Model& m, int node, bool expandSelf);

int first_for_spine(const Model& m, int spine);
int find_key(const Model& m, const std::string& key);
// 沿父链上溯到顶级祖先（状态栏章名用）。
int top_ancestor(const Model& m, int node);
bool has_children(const Model& m, int node);

// 展开态持久化：收集有子且已展开的节点 key（按 key 排序，便于稳定写盘）。
std::vector<std::string> expanded_keys(const Model& m);
// 按 key 集合恢复展开态（最多 maxKeys 个）；current 所在路径强制展开。
void apply_expanded_keys(Model& m, const std::vector<std::string>& keys, size_t maxKeys,
                         int current);

int row_of_node(const std::vector<Row>& rows, int node);

} // namespace toc_model
