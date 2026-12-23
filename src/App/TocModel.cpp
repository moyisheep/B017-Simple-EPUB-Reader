// TocModel.cpp —— 目录栏扁平分级模型实现（纯标准库，零 wx）。
#include "TocModel.h"

#include <algorithm>
#include <cstdint>

namespace toc_model {

namespace {

int parent_at(const std::vector<int>& parents, size_t i)
{
    return i < parents.size() ? parents[i] : -1;
}

void dfs(const Model& m, int node, std::vector<Row>& out)
{
    if (node < 0 || node >= static_cast<int>(m.nodes.size())) return;
    const Node& n = m.nodes[static_cast<size_t>(node)];
    out.push_back({node, n.depth});
    if (!n.expanded) return;
    for (int c : n.children) dfs(m, c, out);
}

// 层级编号保留末六段。旧值 3 是为 22 宽编号列定的；编号列改到 68（行号列收口 x=78、
// 11 号字）之后，三段会在同层不同分支之间**撞号**：1.1.1.2 的父级若也是 1.1.2，
// 两者都显示 "1.1.2"。六段既能装下（≈55 px）又不会再撞。
constexpr size_t kMaxNumberSegments = 6;
// 降段显示的编号形式（列宽放不下完整编号时启用）。
constexpr size_t kShortNumberSegments = 2;
// 编号列宽上限：4.5em，且不超过侧栏可用宽的 40%。
constexpr int kColumnMaxEmTenths = 45;
constexpr int kColumnMaxAvailPercent = 40;

std::string join_number(const std::vector<int>& path, size_t max_segments)
{
    const size_t start = path.size() > max_segments
                             ? path.size() - max_segments : 0;
    std::string s;
    for (size_t i = start; i < path.size(); ++i) {
        if (!s.empty()) s += ".";
        s += std::to_string(path[i]);
    }
    return s;
}

void number_dfs(Model& m, int node, int depth, std::vector<int> path)
{
    if (node < 0 || node >= static_cast<int>(m.nodes.size())) return;
    Node& n = m.nodes[static_cast<size_t>(node)];
    n.depth = depth;
    n.number = n.note ? std::string() : join_number(path, kMaxNumberSegments);
    n.number_short = n.note ? std::string() : join_number(path, kShortNumberSegments);
    n.number_tail = n.note ? std::string() : join_number(path, 1);
    int ord = 0;
    for (int c : n.children) {
        if (m.nodes[static_cast<size_t>(c)].note) {
            number_dfs(m, c, depth + 1, {});
            continue;
        }
        path.push_back(++ord);
        number_dfs(m, c, depth + 1, path);
        path.pop_back();
    }
}

} // namespace

void build(Model& m, const std::vector<int>& parents, const std::vector<int>& spines,
           const std::vector<std::string>& labels, const std::vector<std::string>& keys,
           const std::vector<std::string>& hrefs, int spineCount)
{
    m.clear();
    if (spineCount > 0) m.spineFirst.assign(static_cast<size_t>(spineCount), -1);
    std::vector<int> orig2node(parents.size(), -1);
    for (size_t i = 0; i < parents.size(); ++i) {
        const int sp = i < spines.size() ? spines[i] : -1;
        if (sp < 0) continue;   // 解析期未命中 spine，不入模型
        Node n;
        n.spine = sp;
        n.toc_index = static_cast<int>(i);
        n.label = i < labels.size() ? labels[i] : std::string();
        n.key = i < keys.size() ? keys[i] : std::string();
        n.href = i < hrefs.size() ? hrefs[i] : std::string();
        // 父条目被跳过时兜底挂根（与旧整树构建口径一致）。
        const int p = parent_at(parents, i);
        n.parent = (p >= 0 && orig2node[static_cast<size_t>(p)] >= 0)
                       ? orig2node[static_cast<size_t>(p)]
                       : -1;
        const int ni = static_cast<int>(m.nodes.size());
        orig2node[i] = ni;
        if (n.parent >= 0)
            m.nodes[static_cast<size_t>(n.parent)].children.push_back(ni);
        else
            m.roots.push_back(ni);
        if (!n.key.empty()) m.keyFirst.emplace(n.key, ni);
        if (sp >= 0 && sp < static_cast<int>(m.spineFirst.size()) &&
            m.spineFirst[static_cast<size_t>(sp)] < 0)
            m.spineFirst[static_cast<size_t>(sp)] = ni;
        m.nodes.push_back(std::move(n));
    }
}

int add_note(Model& m, const std::string& label)
{
    Node n;
    n.note = true;
    n.label = label;
    const int ni = static_cast<int>(m.nodes.size());
    m.nodes.push_back(std::move(n));
    m.roots.insert(m.roots.begin(), ni);
    return ni;
}

int add_tail_note(Model& m, const std::string& label)
{
    Node n;
    n.note = true;
    n.label = label;
    const int ni = static_cast<int>(m.nodes.size());
    m.nodes.push_back(std::move(n));
    m.roots.push_back(ni);
    return ni;
}

int add_root(Model& m, int spine, const std::string& label, const std::string& key,
             const std::string& href)
{
    Node n;
    n.spine = spine;
    n.label = label;
    n.key = key;
    n.href = href;
    const int ni = static_cast<int>(m.nodes.size());
    m.roots.push_back(ni);
    if (!key.empty()) m.keyFirst.emplace(key, ni);
    if (spine >= 0) {
        if (static_cast<int>(m.spineFirst.size()) <= spine)
            m.spineFirst.resize(static_cast<size_t>(spine) + 1, -1);
        if (m.spineFirst[static_cast<size_t>(spine)] < 0)
            m.spineFirst[static_cast<size_t>(spine)] = ni;
    }
    m.nodes.push_back(std::move(n));
    return ni;
}

void finalize(Model& m)
{
    int ord = 0;
    for (int r : m.roots) {
        if (m.nodes[static_cast<size_t>(r)].note) {
            number_dfs(m, r, 0, {});
            continue;
        }
        number_dfs(m, r, 0, { ++ord });
    }
}

void visible_rows(const Model& m, std::vector<Row>& out)
{
    out.clear();
    for (int r : m.roots) dfs(m, r, out);
}

void set_expanded(Model& m, int node, bool on)
{
    if (node < 0 || node >= static_cast<int>(m.nodes.size())) return;
    m.nodes[static_cast<size_t>(node)].expanded = on;
}

void expand_all(Model& m)
{
    for (auto& n : m.nodes) n.expanded = !n.children.empty();
}

void collapse_all(Model& m)
{
    for (auto& n : m.nodes) n.expanded = false;
}

void reveal(Model& m, int node, bool expandSelf)
{
    if (node < 0 || node >= static_cast<int>(m.nodes.size())) return;
    std::vector<int> chain;
    for (int p = node; p >= 0; p = m.nodes[static_cast<size_t>(p)].parent) chain.push_back(p);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        if (*it == node && !expandSelf) continue;
        m.nodes[static_cast<size_t>(*it)].expanded = true;
    }
}

int first_for_spine(const Model& m, int spine)
{
    if (spine < 0 || spine >= static_cast<int>(m.spineFirst.size())) return -1;
    return m.spineFirst[static_cast<size_t>(spine)];
}

int find_key(const Model& m, const std::string& key)
{
    const auto it = m.keyFirst.find(key);
    return it == m.keyFirst.end() ? -1 : it->second;
}

int top_ancestor(const Model& m, int node)
{
    if (node < 0 || node >= static_cast<int>(m.nodes.size())) return -1;
    int cur = node;
    for (int p = m.nodes[static_cast<size_t>(cur)].parent; p >= 0;
         p = m.nodes[static_cast<size_t>(cur)].parent)
        cur = p;
    return cur;
}

bool has_children(const Model& m, int node)
{
    if (node < 0 || node >= static_cast<int>(m.nodes.size())) return false;
    return !m.nodes[static_cast<size_t>(node)].children.empty();
}

std::vector<std::string> expanded_keys(const Model& m)
{
    std::vector<std::string> out;
    for (const auto& n : m.nodes)
        if (!n.children.empty() && n.expanded && !n.key.empty()) out.push_back(n.key);
    std::sort(out.begin(), out.end());
    return out;
}

void apply_expanded_keys(Model& m, const std::vector<std::string>& keys, size_t maxKeys,
                         int current)
{
    size_t restored = 0;
    for (const auto& k : keys) {
        if (restored++ >= maxKeys) break;
        const int ni = find_key(m, k);
        if (ni >= 0) set_expanded(m, ni, true);
    }
    if (current >= 0) reveal(m, current, true);
}

int row_of_node(const std::vector<Row>& rows, int node)
{
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].node == node) return static_cast<int>(i);
    return -1;
}

ColumnPlan plan_column(int max_number_width, int available_width, int em)
{
    ColumnPlan plan;
    int cap = em > 0 ? em * kColumnMaxEmTenths / 10 : max_number_width;
    if (available_width > 0) cap = std::min(cap, available_width * kColumnMaxAvailPercent / 100);
    plan.width = std::max(0, std::min(max_number_width, cap));
    plan.clipped = max_number_width > plan.width;
    return plan;
}

NumberForm pick_number_form(int column_width, int full_width, int two_width, int tail_width)
{
    if (full_width <= column_width) return NumberForm::full;
    if (two_width <= column_width) return NumberForm::two_segments;
    (void)tail_width;   // 末段已是最短形式，放不下也不再降
    return NumberForm::tail;
}

} // namespace toc_model

// ---- v6 变体 1（单列列表式） -------------------------------------------------

namespace toc_model {

RowLayout row_layout(int width, int pad, int right_pad)
{
    RowLayout out;
    out.title_x = pad;
    out.title_right = std::max(out.title_x, width - right_pad);
    return out;
}

bool label_has_number(const std::string& label)
{
    std::size_t i = 0;
    while (i < label.size() && (label[i] == ' ' || label[i] == '	')) ++i;
    if (i >= label.size()) return false;
    const unsigned char c = static_cast<unsigned char>(label[i]);
    if (c >= '0' && c <= '9') return true;
    // 「第X章 / 第X节 / 第X卷」：标签自带中文编号。U+7B2C「第」的 UTF-8 是三字节
    // E7 AC AC；逐字节比较，避免窄字面量转义在不同编译器下的宽度差异。
    static const char kDi[] = {static_cast<char>(0xE7), static_cast<char>(0xAC),
                               static_cast<char>(0xAC), 0};
    if (label.size() - i < 3) return false;
    return label.compare(i, 3, kDi, 3) == 0;
}

std::string inline_prefix(const Node& n)
{
    if (n.note || n.number.empty() || label_has_number(n.label)) return std::string();
    return n.number;
}

int depth_indent(int depth)
{
    return kIndentStepDip * std::clamp(depth, 0, kIndentCapLevel);
}

RowInk row_ink(int depth)
{
    RowInk ink;
    ink.indent = depth_indent(depth);
    ink.number_drawn = depth < kNumberHiddenLevel;
    ink.number_inline = ink.number_drawn && depth >= kNumberInlineLevel;
    ink.number_x = ink.indent + kNumberColumnDip;
    // 不显示行号时**仍预留编号列**。旧口径把这一列还给标题，结果 L5/L6
    // 的标题回弹到缩进位（18 DIP），看起来比 L1 还靠左——层级在屏幕上崩掉。
    // 现在不管画不画行号，标题起点都落在同一条右缘之后。
    ink.title_x = ink.number_x + kNumberGapDip;
    return ink;
}

// ---- v7：目录内过滤 ---------------------------------------------------------

namespace {

// 只折叠 ASCII 大小写：UTF-8 多字节序列的每个字节都 >= 0x80，逐字节折叠不会
// 把一个汉字拆成两半去比较，也不需要解码（目录标签是 UTF-8）。

void kept_dfs(const Model& m, const std::vector<char>& keep, int node, std::vector<Row>& out)
{
    if (node < 0 || node >= static_cast<int>(m.nodes.size())) return;
    if (node >= static_cast<int>(keep.size()) || !keep[static_cast<size_t>(node)]) return;
    const Node& n = m.nodes[static_cast<size_t>(node)];
    out.push_back({node, n.depth});
    for (int c : n.children) kept_dfs(m, keep, c, out);
}

} // namespace

namespace {

// 过滤归一化用的一小撮码点工具（纯标准库，不引 ICU）：
//   1) 全角 ASCII（U+FF01..U+FF5E）折成半角，`ＦＥＮＧＱＩ` 与 `FENGQI` 视为同一个词；
//   2) ASCII 大写折小写；
//   3) 所有空白（半角空格 / 制表 / 换行 / NBSP U+00A0 / 表意空格 U+3000）直接丢弃，
//      「风 起」与「风起」因此等价。
// 只做这三件——**拼音不在此列**（全拼/首字母要表或库，属新依赖，另议）。
struct NormChar {
    uint32_t cp = 0;
    size_t byte_off = 0;   // 该码点在原串里的字节下标（高亮要用回原串）
};

bool is_space_cp(uint32_t cp)
{
    return cp == 0x20 || cp == 0x09 || cp == 0x0A || cp == 0x0D || cp == 0x0B ||
           cp == 0x0C || cp == 0x00A0 || cp == 0x3000;
}

uint32_t fold_cp(uint32_t cp)
{
    if (cp >= 'A' && cp <= 'Z') return cp - 'A' + 'a';
    if (cp >= 0xFF01 && cp <= 0xFF5E) {
        const uint32_t half = cp - 0xFEE0;
        return (half >= 'A' && half <= 'Z') ? half - 'A' + 'a' : half;
    }
    return cp;
}

// 解一个 UTF-8 码点；非法字节按单字节原样前进（不吞数据、不死循环）。
uint32_t utf8_next(const std::string& s, size_t& i)
{
    const unsigned char c = static_cast<unsigned char>(s[i]);
    auto cont = [&](size_t k) {
        return i + k < s.size() &&
               (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
    };
    if (c < 0x80) { ++i; return c; }
    if ((c & 0xE0) == 0xC0 && cont(1)) {
        const uint32_t cp = ((c & 0x1Fu) << 6) |
                            (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
        i += 2;
        return cp;
    }
    if ((c & 0xF0) == 0xE0 && cont(1) && cont(2)) {
        const uint32_t cp = ((c & 0x0Fu) << 12) |
                            ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                            (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
        i += 3;
        return cp;
    }
    if ((c & 0xF8) == 0xF0 && cont(1) && cont(2) && cont(3)) {
        const uint32_t cp = ((c & 0x07u) << 18) |
                            ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                            ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                            (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
        i += 4;
        return cp;
    }
    ++i;
    return c;
}

void normalize(const std::string& s, std::vector<NormChar>& out)
{
    out.clear();
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        const size_t at = i;
        const uint32_t cp = utf8_next(s, i);
        if (is_space_cp(cp)) continue;
        out.push_back(NormChar{fold_cp(cp), at});
    }
}

} // namespace

size_t find_match(const std::string& label, const std::string& query)
{
    std::vector<NormChar> l, q;
    normalize(label, l);
    normalize(query, q);
    if (q.empty() || q.size() > l.size()) return std::string::npos;
    for (size_t i = 0; i + q.size() <= l.size(); ++i) {
        size_t j = 0;
        while (j < q.size() && l[i + j].cp == q[j].cp) ++j;
        if (j == q.size()) return l[i].byte_off;   // 返回原串字节下标（高亮按原串画）
    }
    return std::string::npos;
}

FilterPlan filter_nodes(const Model& m, const std::string& query, int current_node)
{
    FilterPlan plan;
    plan.keep.assign(m.nodes.size(), 0);
    if (query.empty() || m.nodes.empty()) return plan;

    auto keep_chain = [&](int node) {
        // 父链一定比子项早建（build 先序），但仍加越界与自环保护。
        int guard = 0;
        for (int i = node; i >= 0 && i < static_cast<int>(m.nodes.size()) &&
                            guard <= static_cast<int>(m.nodes.size());
             i = m.nodes[static_cast<size_t>(i)].parent, ++guard)
            plan.keep[static_cast<size_t>(i)] = 1;
    };

    for (size_t i = 0; i < m.nodes.size(); ++i) {
        if (find_match(m.nodes[i].label, query) == std::string::npos) continue;
        ++plan.matches;
        keep_chain(static_cast<int>(i));
    }
    if (current_node >= 0) keep_chain(current_node);

    for (char k : plan.keep)
        if (k) ++plan.kept;
    return plan;
}

void visible_rows_kept(const Model& m, const std::vector<char>& keep, std::vector<Row>& out)
{
    out.clear();
    for (int r : m.roots) kept_dfs(m, keep, r, out);
}

} // namespace toc_model
