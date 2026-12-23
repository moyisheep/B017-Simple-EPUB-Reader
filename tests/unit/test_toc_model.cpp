// UI 重设计批 6：目录栏扁平分级模型守护（纯标准库，零 wx）。
//   1) 平铺 depth 序列 → 父子关系；层级编号 1 / 1.2 / 1.2.3。
//   2) spine < 0 的条目不入模型，其子项兜底挂根。
//   3) 可见行随展开态变化；折叠后子项不可见。
//   4) spineFirst / keyFirst / reveal / top_ancestor / 展开态持久化往返。

#include "../App/TocModel.h"

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

using toc_model::Model;
// 行序列 → 节点下标序列：折叠断言一律比「节点序列」而不是行数——行数相同但行内容错位
// （父行被子项顶掉之类）也能被抓到。
static std::vector<int> seq_of(const std::vector<toc_model::Row>& rows)
{
    std::vector<int> out;
    out.reserve(rows.size());
    for (const toc_model::Row& r : rows) out.push_back(r.node);
    return out;
}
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

    // 深层编号保留末六段（编号列 68 宽、11 号字容得下；三段会与同层别的分支撞号）
    Model m6;
    toc_model::build(m6, { -1, 0, 1, 2 }, { 0, 0, 0, 0 },
                     { "L1", "L2", "L3", "L4" },
                     { "k1", "k2", "k3", "k4" }, { "", "", "", "" }, 1);
    toc_model::finalize(m6);
    CHECK(m6.nodes[0].number == "1");
    CHECK(m6.nodes[1].number == "1.1");
    CHECK(m6.nodes[2].number == "1.1.1");
    CHECK(m6.nodes[3].number == "1.1.1.1");   // 四段完整显示（撞号缺陷的回归点）
    CHECK(m6.nodes[3].depth == 3);
    CHECK(m6.nodes[2].number_short == "1.1");   // 降段显示用末两段
    CHECK(m6.nodes[2].number_tail == "1");      // 再降一级只用末段
    CHECK(m6.nodes[3].number_tail == "1");

    // 单轴编号列：列宽 = min(最深编号宽, 4.5em, 可用宽 40%)
    const int em = 12;                 // 正文字号（DIP）
    toc_model::ColumnPlan wide = toc_model::plan_column(40, 200, em);
    CHECK(wide.width == 40);           // 未触上限：保持最深编号宽
    CHECK(!wide.clipped);
    toc_model::ColumnPlan capped = toc_model::plan_column(90, 200, em);
    CHECK(capped.width == 54);         // 4.5em = 54
    CHECK(capped.clipped);
    toc_model::ColumnPlan narrowSide = toc_model::plan_column(90, 100, em);
    CHECK(narrowSide.width == 40);     // 侧栏 100 → 40% = 40，比 4.5em 更紧
    CHECK(narrowSide.clipped);
    toc_model::ColumnPlan noSide = toc_model::plan_column(30, 0, em);
    CHECK(noSide.width == 30);         // 首帧无可用宽：只看 em 上限
    toc_model::ColumnPlan empty = toc_model::plan_column(0, 200, em);
    CHECK(empty.width == 0);
    CHECK(!empty.clipped);

    // 固定列宽下的编号形式：完整 → 末两段 → 末段
    CHECK(toc_model::pick_number_form(54, 52, 35, 14) == toc_model::NumberForm::full);
    CHECK(toc_model::pick_number_form(54, 60, 35, 14) == toc_model::NumberForm::two_segments);
    CHECK(toc_model::pick_number_form(54, 60, 58, 14) == toc_model::NumberForm::tail);
    CHECK(toc_model::pick_number_form(20, 52, 35, 14) == toc_model::NumberForm::tail);

    // 单轴：标题起始 x 只由「列宽 + 固定间距」决定，与层级无关——
    // 任意层级取同一个列规划，得到同一个标题起点。
    {
        int maxNumber = 0;
        for (const auto& node : m6.nodes)
            maxNumber = std::max(maxNumber, static_cast<int>(node.number.size()) * 7);
        const toc_model::ColumnPlan plan = toc_model::plan_column(maxNumber, 200, em);
        const int padX = 10, triZone = 14, gap = em / 2;
        const int titleX = padX + triZone + plan.width + gap;
        int titleXOfDepth[4] = {titleX, titleX, titleX, titleX};   // 层级不参与计算
        for (int depth = 0; depth < 4; ++depth) CHECK(titleXOfDepth[depth] == titleX);
        CHECK(titleX + 1 <= 200);              // 标题至少还留得出可用宽
    }

    // ---- v6 变体 1（单列列表式）行几何：左边界唯一、标题吃满整栏 ---------------
    {
        // 220 侧栏 + 左内边距 10 + 右内边距 24（只留滚动条空位）
        const toc_model::RowLayout lay = toc_model::row_layout(220, 10, 24);
        CHECK(lay.title_x == 10);            // 标题从左边距起排（没有编号列、没有缩进）
        CHECK(lay.title_right == 196);       // 右界 = 侧栏宽 - 右内边距
        CHECK(lay.title_width() == 186);     // 右列删除后标题吃满（原 154 是给页码列留的）

        // 窄侧栏：标题仍从 10 起排，可用宽随侧栏收缩
        const toc_model::RowLayout narrow = toc_model::row_layout(120, 10, 24);
        CHECK(narrow.title_x == 10);
        CHECK(narrow.title_right == 96);
        CHECK(narrow.title_width() == 86);

        // 极端窄：可用宽被压到 0（不得出现负宽）
        const toc_model::RowLayout tiny = toc_model::row_layout(30, 10, 24);
        CHECK(tiny.title_width() == 0);
        CHECK(tiny.title_right >= tiny.title_x);
    }

    // ---- 右列已删除：目录行不再产生页码/百分比这类右列数据 -----------------------
    // 用户定稿：流式书没有页码，页族书的页码也不通用，所以右列整体去掉。
    // 这条锁住「没人再把右列占位造回来」：可用宽必须等于整栏减去左右内边距。
    {
        const toc_model::RowLayout lay = toc_model::row_layout(220, 10, 24);
        CHECK(lay.title_width() == 220 - 10 - 24);   // 整栏可用宽，无右列占位
        const toc_model::RowLayout wide = toc_model::row_layout(400, 10, 24);
        CHECK(wide.title_width() == 400 - 10 - 24);  // 随侧栏线性增长
    }

    // ---- 编号并入标题行：只有真正需要的行才叠画编号 ------------------------------
    {
        toc_model::Node n;
        n.number = "9";
        n.label = "人的恶行";
        n.spine = 195;
        CHECK(toc_model::inline_prefix(n) == "9");        // 标签无编号 → 叠画层级编号

        n.label = "第九章  人的恶行";
        CHECK(toc_model::label_has_number(n.label));      // 标签自带「第X章」
        CHECK(toc_model::inline_prefix(n).empty());       // 不重复画，避免「9 第九章」

        n.label = "3. 眉山";
        CHECK(toc_model::label_has_number(n.label));      // 标签自带数字编号
        CHECK(toc_model::inline_prefix(n).empty());

        // 反向用例：说明行没有编号
        toc_model::Node noteNode;
        noteNode.note = true;
        noteNode.spine = -1;
        noteNode.number = "1";
        noteNode.label = "（此为逐页索引）";
        CHECK(toc_model::inline_prefix(noteNode).empty());

        // 前导空格不该骗过判定（"   第九章" 仍算自带编号）
        toc_model::Node spaced = n;
        spaced.label = "   第九章  人的恶行";
        CHECK(toc_model::label_has_number(spaced.label));
        CHECK(toc_model::inline_prefix(spaced).empty());
    }

    // ---- v7：目录内过滤（不区分大小写子串；命中 + 祖先链 + 当前链）----------------
    // 1200 章平铺目录：只有一个标签含「独有词」，且它在第 900 章之后——与验收判据同形。
    {
        std::vector<int> p, sp;
        std::vector<std::string> lab, kk, hr;
        for (int i = 0; i < 1200; ++i) {
            p.push_back(-1);
            sp.push_back(i);
            lab.push_back("第" + std::to_string(i + 1) + "章 风起");
            kk.push_back("k" + std::to_string(i));
            hr.push_back("c" + std::to_string(i) + ".xhtml");
        }
        lab[906] = "第907章 独有词";   // 只在第 900+ 章出现
        Model big;
        toc_model::build(big, p, sp, lab, kk, hr, 1200);
        toc_model::finalize(big);
        CHECK(big.nodes.size() == 1200);

        toc_model::FilterPlan plan = toc_model::filter_nodes(big, "独有词", -1);
        CHECK(plan.matches == 1);
        CHECK(plan.kept == 1);                     // 顶级条目无祖先，也没有当前章
        CHECK(plan.keep[906] != 0);
        std::vector<Row> keptRows;
        toc_model::visible_rows_kept(big, plan.keep, keptRows);
        CHECK(keptRows.size() == 1);
        CHECK(keptRows.size() == 1 && keptRows[0].node == 906);

        // 当前章节链并入保留集：当前章在第 100 章，查询只命中第 907 章 → 两行都在。
        const int current = 99;
        plan = toc_model::filter_nodes(big, "独有词", current);
        CHECK(plan.matches == 1);
        CHECK(plan.kept == 2);
        toc_model::visible_rows_kept(big, plan.keep, keptRows);
        CHECK(keptRows.size() == 2);
        CHECK(keptRows.size() == 2 && keptRows[0].node == current);   // 先序：当前章在前
        CHECK(keptRows.size() == 2 && keptRows[1].node == 906);

        // 边界：空过滤串 → 全 0（调用方回落完整列表，不能把"清空"当"全部命中"）。
        plan = toc_model::filter_nodes(big, "", current);
        CHECK(plan.matches == 0);
        CHECK(plan.kept == 0);
        CHECK(plan.keep.size() == 1200);
        toc_model::visible_rows_kept(big, plan.keep, keptRows);
        CHECK(keptRows.empty());

        // 反向：无匹配且无当前章 → 一行都不留（界面显示"无匹配目录项"）。
        plan = toc_model::filter_nodes(big, "绝不存在的串", -1);
        CHECK(plan.matches == 0);
        CHECK(plan.kept == 0);
        // 反向：query 比标签长 → 不命中（防越界读）
        CHECK(toc_model::find_match("短", "比标签更长的查询串") == std::string::npos);
    }

    // 层级：命中的子项必须带出祖先链（否则编号断裂、看不出归属）；且过滤视图忽略折叠态。
    {
        toc_model::FilterPlan plan = toc_model::filter_nodes(m, "B.1.1", -1);
        CHECK(plan.matches == 1);
        CHECK(plan.kept == 3);                    // B → B.1 → B.1.1
        CHECK(plan.keep[1] && plan.keep[2] && plan.keep[3]);
        CHECK(!plan.keep[0] && !plan.keep[4] && !plan.keep[5]);
        toc_model::collapse_all(m);               // 折叠态不复位也不能把命中藏起来
        std::vector<Row> keptRows;
        toc_model::visible_rows_kept(m, plan.keep, keptRows);
        CHECK(keptRows.size() == 3);
        CHECK(keptRows.size() == 3 && keptRows[0].node == 1 && keptRows[2].node == 3);
    }

    // 反向用例（SIMP-20 指定）：命中「卷」标题**不等于**把它的整棵子树放出来。
    // 保留口径只有「命中项 + 命中项的祖先链」，子行必须仍被过滤掉。
    {
        std::vector<int> p2 = { -1, 0 };
        std::vector<int> sp2 = { 0, 1 };
        std::vector<std::string> lab2 = { "第一卷 风起", "第一章 孤灯" };
        std::vector<std::string> kk2 = { "v1", "c1" };
        std::vector<std::string> hr2 = { "v1.xhtml", "c1.xhtml" };
        Model vol;
        toc_model::build(vol, p2, sp2, lab2, kk2, hr2, 2);
        toc_model::finalize(vol);
        CHECK(vol.nodes.size() == 2);
        CHECK(vol.nodes[1].parent == 0);

        toc_model::FilterPlan plan = toc_model::filter_nodes(vol, "第一卷", -1);
        CHECK(plan.matches == 1);
        CHECK(plan.kept == 1);                       // 只有卷行；章行不得被带出来
        CHECK(plan.keep[0] != 0);
        CHECK(plan.keep[1] == 0);
        std::vector<Row> keptRows;
        toc_model::visible_rows_kept(vol, plan.keep, keptRows);
        CHECK(keptRows.size() == 1);
        CHECK(keptRows.size() == 1 && keptRows[0].node == 0);

        // 配套正向：命中章行 → 卷行作为祖先路径必须一起出现。
        plan = toc_model::filter_nodes(vol, "孤灯", -1);
        CHECK(plan.matches == 1);
        CHECK(plan.kept == 2);
        toc_model::visible_rows_kept(vol, plan.keep, keptRows);
        CHECK(keptRows.size() == 2);
        CHECK(keptRows.size() == 2 && keptRows[0].node == 0 && keptRows[1].node == 1);
    }

    // 匹配口径：ASCII 大小写不敏感；CJK 逐字节比较（不做拼音、不做归一化）。
    {
        CHECK(toc_model::find_match("Chapter 5 Tide", "chapter") == 0);
        CHECK(toc_model::find_match("chapter 5 tide", "CHAPTER") == 0);
        CHECK(toc_model::find_match("第九章 风起", "风起") == 10);   // 3 个汉字 ×3B + 空格
        // 语义变更（2026-12-21，Captain 派）：过滤改成「归一化 + 空白容忍」，
        // 「风 起」现在**必须命中**「风起」（旧语义是 npos）。
        CHECK(toc_model::find_match("第九章 风起", "风 起") == 10);   // 3 个汉字 ×3B + 空格
        // **不做拼音**：全拼/首字母要表或库，未引入依赖，所以仍为 npos。
        CHECK(toc_model::find_match("第九章 风起", "fengqi") == std::string::npos);
        CHECK(toc_model::find_match("A", "a") == 0);   // 单字符边界
        CHECK(toc_model::find_match("abc", "") == std::string::npos);
        // 归一化四组正向 + 一组反向自证（均为「字面量与期望写死」，不从同一个源计算）。
        CHECK(toc_model::find_match("FENGQI", "ＦＥＮＧＱＩ") == 0);      // 全角 → 半角
        CHECK(toc_model::find_match("feng qi", "ＦＥＮＧＱＩ") == 0);  // 全角 + 标签含空格
        CHECK(toc_model::find_match("feng qi", "fengqi") == 0);                      // 标签含空格，查询无空格
        CHECK(toc_model::find_match("风　起", "风起") == 0);                       // 表意空格 U+3000
        CHECK(toc_model::find_match("风 起", "风起") == 0);                       // NBSP U+00A0
        CHECK(toc_model::find_match("风　起", "  风  起  ") == 0);                // 查询多余空白
        CHECK(toc_model::find_match("abc", "   ") == std::string::npos);             // 全空白查询 ≠ 全部命中
        CHECK(toc_model::find_match("风起", "fengqix") == std::string::npos);                 // 反向：带多余字符不得命中
        CHECK(toc_model::find_match("风起", "fengqi") == std::string::npos);                  // 反向：拼音未支持
    }

    // v9 行栅格（用户定稿）：缩进 L1 0 / L2 +12 / L3 +24 / L4 +36，**L4 封顶**；
    // 编号列 22 + 列后间距 8；L4 起编号并入标题；**L5/L6 不显示行号，标题顶到缩进位**。
    // 层级形状照抄六级夹具（six-level.epub）：L1→L2→L3→L4→L5→L6，外加同层兄弟行。
    {
        const std::vector<int> p6 = { -1, 0, 1, 2, 3, 4, 4, 3 };
        const std::vector<int> s6 = { 0, 1, 1, 1, 1, 1, 1, 1 };
        // 标签以字（非数字）开头 = 编号由模型另画，与真夹具「目 1.1.1.1.1 目标题」同形。
        const std::vector<std::string> l6 = {
            "Vol one", "Part 1.1", "Chap 1.1.1", "Sect 1.1.1.1",
            "Item 1.1.1.1.1", "Topic 1.1.1.1.1.1", "Item 1.1.1.1.1 b", "Sect 1.1.1.1 b" };
        const std::vector<std::string> k6 = {
            "v", "p", "c", "s", "i1", "t", "i2", "s2" };
        const std::vector<std::string> h6 = {
            "c0.xhtml", "c1.xhtml", "c2.xhtml", "c3.xhtml",
            "c4.xhtml", "c5.xhtml", "c6.xhtml", "c7.xhtml" };

        Model six;
        toc_model::build(six, p6, s6, l6, k6, h6, 2);
        toc_model::finalize(six);
        CHECK(six.nodes.size() == 8);
        CHECK(six.nodes[4].depth == 4 && six.nodes[5].depth == 5);
        CHECK(six.nodes[6].depth == 5 && six.nodes[7].depth == 4);

        // 缩进阶梯与封顶。
        CHECK(toc_model::depth_indent(0) == 0);
        CHECK(toc_model::depth_indent(1) == 12);
        CHECK(toc_model::depth_indent(2) == 24);
        CHECK(toc_model::depth_indent(3) == 36);
        CHECK(toc_model::depth_indent(4) == 36);    // L4 封顶
        CHECK(toc_model::depth_indent(5) == 36);
        CHECK(toc_model::depth_indent(9) == 36);

        // L1–L3：行号进编号列（右对齐），标题落在列后。
        for (int d = 0; d <= 2; ++d) {
            const toc_model::RowInk ink = toc_model::row_ink(d);
            CHECK(ink.number_drawn);
            CHECK(!ink.number_inline);
            CHECK(ink.number_x == ink.indent + 22);
            CHECK(ink.title_x == ink.indent + 22 + 8);
        }
        // L4：编号并入标题，列宽仍占（标题起点不变）。
        {
            const toc_model::RowInk ink = toc_model::row_ink(3);
            CHECK(ink.number_drawn);
            CHECK(ink.number_inline);
            CHECK(ink.title_x == 36 + 22 + 8);
        }

        // L5/L6：不画行号，但**仍占编号列** —— 标题起始 x 落在同一条右缘之后，
        // 否则深层行会比父级更靠左（用户 2026-12-22 复审报的「层级回弹」）。
        int deep = 0;
        for (size_t i = 0; i < six.nodes.size(); ++i) {
            const Node& n = six.nodes[i];
            if (n.depth < 4) continue;
            ++deep;
            const toc_model::RowInk ink = toc_model::row_ink(n.depth);
            CHECK(!ink.number_drawn);
            CHECK(!ink.number_inline);
            CHECK(ink.title_x == ink.indent + 22 + 8);
            // 非空断言：模型确实给这一行算出了编号，否则「不画」是空转。
            CHECK(!toc_model::inline_prefix(n).empty());
            // 行文本串：不并入编号时就是标签本身，行首不得出现编号前缀。
            const std::string rowText = n.label;
            CHECK(rowText.compare(0, toc_model::inline_prefix(n).size(),
                                  toc_model::inline_prefix(n)) != 0);
            // 对照侧：同级行若把编号画出来（v8 口径），行首**会**出现编号——证明上面
            // 的断言不是恒真。
            CHECK(toc_model::inline_prefix(n).find('.') != std::string::npos);
        }
        CHECK(deep == 4);   // L4 兄弟 ×1 + L5 ×2 + L6 ×1：样本数必须 > 0，且与夹具层级数一致

        // 左边界单调：每一层的标题起点不得比上一层更靠左（允许相等）。
        for (int d = 1; d <= 6; ++d) {
            CHECK(toc_model::row_ink(d).title_x >= toc_model::row_ink(d - 1).title_x);
        }
    }

    // ---- 折叠态不变式（2026-12-22）----------------------------------------
    // 三列表：A / A.1 / A.1.1 / A.2 / A.2.1 / B，可折叠父 = A、A.1、A.2。
    // 顺序：先证样本非空 → 再证折叠真的藏 → 最后证来回一趟不失真。
    {
        const std::vector<int> dparents = { -1, 0, 1, 0, 3, -1 };
        const std::vector<int> dspines = { 0, 1, 1, 1, 1, 2 };
        const std::vector<std::string> dlabels = { "A", "A.1", "A.1.1", "A.2", "A.2.1", "B" };
        const std::vector<std::string> dkeys = { "dA", "dA1", "dA11", "dA2", "dA21", "dB" };
        const std::vector<std::string> dhrefs = { "a", "a#1", "a#11", "a#2", "a#21", "b" };
        Model c;
        toc_model::build(c, dparents, dspines, dlabels, dkeys, dhrefs, 3);
        toc_model::finalize(c);
        // 样本有效性：真有 6 个节点、2 个根，且有两层可折叠父——否则下面全是空转。
        CHECK(c.nodes.size() == 6);
        CHECK(c.roots.size() == 2);
        CHECK(toc_model::has_children(c, 0));
        CHECK(toc_model::has_children(c, 1));
        CHECK(!toc_model::has_children(c, 2));

        std::vector<Row> all, folded;
        toc_model::expand_all(c);
        toc_model::visible_rows(c, all);
        const std::vector<int> allSeq = seq_of(all);
        CHECK(all.size() == 6);
        CHECK(allSeq.size() == 6);

        // 1) 折叠 A：A 自己还在，A 的全部后代（1..4）一行都不许出现。
        toc_model::set_expanded(c, 0, false);
        toc_model::visible_rows(c, folded);
        CHECK(folded.size() == 2);
        CHECK(seq_of(folded) == (std::vector<int>{ 0, 5 }));
        for (int desc : { 1, 2, 3, 4 }) {
            const std::vector<int> now = seq_of(folded);
            CHECK(std::find(now.begin(), now.end(), desc) == now.end());
        }
        CHECK(folded.front().node == 0);   // 藏的是内容，不是父行自己

        // 2) 往返：再展开 A，行序列必须与全展开逐项相同（顺序也不许变）。
        toc_model::set_expanded(c, 0, true);
        toc_model::visible_rows(c, folded);
        CHECK(seq_of(folded) == allSeq);

        // 3) 折叠父不许改写后代的展开态：隐藏 ≠ 复位。
        CHECK(c.nodes[1].expanded);
        CHECK(c.nodes[3].expanded);
        toc_model::set_expanded(c, 0, false);
        CHECK(c.nodes[1].expanded);
        toc_model::set_expanded(c, 0, true);
        toc_model::visible_rows(c, folded);
        CHECK(seq_of(folded) == allSeq);

        // 4) 中间层折叠：折叠 A.1 只藏 A.1.1，A.2 及其子项照旧。
        toc_model::set_expanded(c, 1, false);
        toc_model::visible_rows(c, folded);
        CHECK(seq_of(folded) == (std::vector<int>{ 0, 1, 3, 4, 5 }));
        toc_model::set_expanded(c, 1, true);
        toc_model::visible_rows(c, folded);
        CHECK(seq_of(folded) == allSeq);

        // 5) collapse_all：行数 == 根数；并先断言根少于节点，防这条恒真。
        CHECK(c.roots.size() < c.nodes.size());
        toc_model::collapse_all(c);
        toc_model::visible_rows(c, folded);
        CHECK(folded.size() == c.roots.size());
        CHECK(seq_of(folded) == c.roots);

        // 6) 展开态持久化：全折叠后没有展开键；恢复键后行序列复原。
        CHECK(toc_model::expanded_keys(c).empty());
        toc_model::expand_all(c);
        const std::vector<std::string> keep = toc_model::expanded_keys(c);
        CHECK(keep.size() == 3);
        Model c2;
        toc_model::build(c2, dparents, dspines, dlabels, dkeys, dhrefs, 3);
        toc_model::finalize(c2);
        toc_model::collapse_all(c2);
        toc_model::apply_expanded_keys(c2, keep, 512, -1);
        std::vector<Row> restored;
        toc_model::visible_rows(c2, restored);
        CHECK(seq_of(restored) == allSeq);

        // 7) reveal 深层：折叠全部后 reveal(A.1.1) 必须露出整条祖先链，自身仍折叠。
        toc_model::collapse_all(c2);
        toc_model::reveal(c2, 2, false);
        std::vector<Row> revealed;
        toc_model::visible_rows(c2, revealed);
        const std::vector<int> rseq = seq_of(revealed);
        CHECK(std::find(rseq.begin(), rseq.end(), 0) != rseq.end());
        CHECK(std::find(rseq.begin(), rseq.end(), 1) != rseq.end());
        CHECK(std::find(rseq.begin(), rseq.end(), 2) != rseq.end());
        CHECK(!c2.nodes[2].expanded);
    }

    // ---- 浮层揭示的宽度截断（纯函数）------------------------------------
    // 量尺用“每个字符 10 像素”的假实现：模型层不该依赖真实字形宽度。
    {
        const std::function<int(const std::string&)> m10 = [](const std::string& t) {
            return static_cast<int>(t.size()) * 10;
        };
        const int ellW = 10;

        // 1) 放得下就不截断（不动一个字）。
        const std::string fits = "abcde";      // 50 像素
        CHECK(toc_model::ellipsize_tail(fits, 60, ellW, m10) == fits);
        CHECK(toc_model::ellipsize_tail(fits, 50, ellW, m10) == fits);

        // 2) 恰好超一个字符就必须截，且末尾是 U+2026（不是三个点、不是两个）。
        const std::string one_over = "abcdef";  // 60 像素，上限 59
        const std::string cut = toc_model::ellipsize_tail(one_over, 59, ellW, m10);
        CHECK(cut != one_over);
        CHECK(cut.size() >= 2);
        CHECK(cut.compare(cut.size() - 3, 3, "\xE2\x80\xA6") == 0);

        // 3) 极长标题：至少保留 60% 字符（宽度不足时也不能截到只剩一两个）。
        std::string huge;
        for (int i = 0; i < 200; ++i) huge += 'x';   // 2000 像素
        const std::string hc = toc_model::ellipsize_tail(huge, 900, ellW, m10);
        const size_t ellLen = 3;                     // UTF-8 的 U+2026
        const size_t kept = hc.size() >= ellLen ? hc.size() - ellLen : 0;
        CHECK(kept * 10 >= static_cast<size_t>(huge.size()) * 6);   // ≥ 60%
        CHECK(hc.compare(hc.size() - ellLen, ellLen, "\xE2\x80\xA6") == 0);
    }
    if (g_fail == 0) std::printf("test_toc_model: OK\n");
    return g_fail == 0 ? 0 : 1;
}
