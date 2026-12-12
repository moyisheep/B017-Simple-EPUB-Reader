// UI 重设计批 6：目录栏扁平分级模型守护（纯标准库，零 wx）。
//   1) 平铺 depth 序列 → 父子关系；层级编号 1 / 1.2 / 1.2.3。
//   2) spine < 0 的条目不入模型，其子项兜底挂根。
//   3) 可见行随展开态变化；折叠后子项不可见。
//   4) spineFirst / keyFirst / reveal / top_ancestor / 展开态持久化往返。

#include "../App/TocModel.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

using toc_model::Model;
using toc_model::Node;
using toc_model::Row;

int main()
{
    // 深度序列：0 0 1 2 0 1（章 / 章 / 节 / 小节 / 章 / 节）
    const std::vector<int> depths = { 0, 0, 1, 2, 0, 1 };
    // 与 toctree::build_parents 同口径的父下标
    const std::vector<int> parents = { -1, -1, 1, 2, -1, 4 };
    const std::vector<int> spines = { 0, 1, 1, 1, 2, 2 };
    const std::vector<std::string> labels = {
        "A", "B", "B.1", "B.1.1", "C", "C.1" };
    const std::vector<std::string> keys = {
        "kA", "kB", "kB1", "kB11", "kC", "kC1" };
    const std::vector<std::string> hrefs = {
        "a.xhtml", "b.xhtml", "b.xhtml#s1", "b.xhtml#s2", "c.xhtml", "c.xhtml#s1" };

    Model m;
    toc_model::build(m, parents, spines, labels, keys, hrefs, 3);
    toc_model::finalize(m);

    CHECK(m.nodes.size() == 6);
    CHECK(m.roots.size() == 3);
    CHECK(m.nodes[0].number == "1");
    CHECK(m.nodes[1].number == "2");
    CHECK(m.nodes[2].number == "2.1");
    CHECK(m.nodes[3].number == "2.1.1");
    CHECK(m.nodes[4].number == "3");
    CHECK(m.nodes[5].number == "3.1");
    CHECK(m.nodes[3].depth == 2);
    CHECK(toc_model::has_children(m, 1));
    CHECK(!toc_model::has_children(m, 0));

    // spineFirst：同 spine 多小节取首项
    CHECK(toc_model::first_for_spine(m, 1) == 1);
    CHECK(toc_model::first_for_spine(m, 2) == 4);
    CHECK(toc_model::first_for_spine(m, 9) == -1);
    CHECK(toc_model::find_key(m, "kB11") == 3);
    CHECK(toc_model::find_key(m, "nope") == -1);
    CHECK(toc_model::top_ancestor(m, 3) == 1);

    // 默认全折叠：只可见 3 个顶级行
    std::vector<Row> rows;
    toc_model::visible_rows(m, rows);
    CHECK(rows.size() == 3);

    // 展开 B：可见 5 行（1 + B + B.1 + B.1.1 + C）
    toc_model::set_expanded(m, 1, true);
    toc_model::set_expanded(m, 2, true);
    toc_model::visible_rows(m, rows);
    CHECK(rows.size() == 5);
    CHECK(rows[2].node == 2);
    CHECK(rows[3].node == 3);

    // reveal：展开祖先链，自身保持折叠
    toc_model::collapse_all(m);
    toc_model::reveal(m, 3, false);
    toc_model::visible_rows(m, rows);
    CHECK(rows.size() == 5);
    CHECK(!m.nodes[3].expanded);

    // 展开态持久化往返
    const std::vector<std::string> saved = toc_model::expanded_keys(m);
    CHECK(saved.size() == 2);   // B 与 B.1
    Model m2;
    toc_model::build(m2, parents, spines, labels, keys, hrefs, 3);
    toc_model::finalize(m2);
    toc_model::apply_expanded_keys(m2, saved, 512, -1);
    CHECK(m2.nodes[1].expanded);
    CHECK(m2.nodes[2].expanded);
    CHECK(!m2.nodes[4].expanded);

    // 当前章路径强制展开
    toc_model::collapse_all(m2);
    toc_model::apply_expanded_keys(m2, {}, 512, 5);
    CHECK(m2.nodes[4].expanded);
    CHECK(!m2.nodes[1].expanded);

    // 说明行：不可导航、无编号、插在根列表最前
    Model m3;
    toc_model::build(m3, parents, spines, labels, keys, hrefs, 3);
    const int note = toc_model::add_note(m3, "page index");
    toc_model::finalize(m3);
    CHECK(m3.roots.front() == note);
    CHECK(m3.nodes[static_cast<size_t>(note)].note);
    CHECK(m3.nodes[static_cast<size_t>(note)].number.empty());
    CHECK(m3.nodes[0].number == "1");   // 说明行不占用编号

    // spine < 0 的条目不入模型，子项兜底挂根
    Model m4;
    toc_model::build(m4, { -1, 0, 1 }, { -1, 2, 2 },
                     { "skip", "child", "grand" },
                     { "k0", "k1", "k2" }, { "", "c", "g" }, 3);
    toc_model::finalize(m4);
    CHECK(m4.nodes.size() == 2);
    CHECK(m4.nodes[0].parent == -1);   // 父被跳过 → 挂根
    CHECK(m4.nodes[1].parent == 0);

    // 逐章回退（无目录点）
    Model m5;
    for (int i = 0; i < 3; ++i)
        toc_model::add_root(m5, i, "Chapter " + std::to_string(i + 1), "k" + std::to_string(i), "");
    toc_model::finalize(m5);
    CHECK(m5.nodes.size() == 3);
    CHECK(toc_model::first_for_spine(m5, 2) == 2);
    toc_model::visible_rows(m5, rows);
    CHECK(rows.size() == 3);
    CHECK(toc_model::row_of_node(rows, 2) == 2);
    CHECK(toc_model::row_of_node(rows, 9) == -1);

    // 深层编号只保留末三段（避免挤压标签宽度）
    Model m6;
    toc_model::build(m6, { -1, 0, 1, 2 }, { 0, 0, 0, 0 },
                     { "L1", "L2", "L3", "L4" },
                     { "k1", "k2", "k3", "k4" }, { "", "", "", "" }, 1);
    toc_model::finalize(m6);
    CHECK(m6.nodes[0].number == "1");
    CHECK(m6.nodes[1].number == "1.1");
    CHECK(m6.nodes[2].number == "1.1.1");
    CHECK(m6.nodes[3].number == "1.1.1");   // 第四段被截断，保留末三段
    CHECK(m6.nodes[3].depth == 3);

    if (g_fail == 0) std::printf("test_toc_model: OK\n");
    return g_fail == 0 ? 0 : 1;
}
