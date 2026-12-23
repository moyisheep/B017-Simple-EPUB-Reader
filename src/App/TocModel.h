// TocModel.h —— 目录栏扁平分级模型（纯标准库，零 wx，可无头测试）。
//
// UI 重设计批 6：目录栏不再用 wxTreeCtrl（缩进表示层级，长目录难读），改为
// 自绘扁平列表。本头只负责「一份节点模型 + 可见行计算 + 展开态」，渲染与
// 命中测试在 TocListView。模型一次性持有全部节点（自绘虚拟列表不再需要
// 懒加载补建子项），节点下标即稳定 id。
#pragma once

#include <algorithm>
#include <functional>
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
    std::string number;        // 层级编号：1 / 1.2 / 1.2.3（深层只保留末三段）
    std::string number_short;  // 末两段编号（列宽放不下完整编号时降级）
    std::string number_tail;   // 末段编号（再降一级）
};

// 标题收集上限的展示数字（与 HtmlBook::collect_headings 的 kMaxHeadings 同值）。
// 只用于「仅显示前 N 条」的文案；真正的上限事实以 Book::toc_heading_truncated() 为准。
inline constexpr std::size_t kHeadingCapShown = 200000;

// 单轴编号列规划：全书共用一条编号轴，标题起点恒定，层级不靠缩进表达。
// 列宽 = 最深编号实测宽，上限 min(4.5em, 侧栏可用宽 40%)——超过上限时编号降段显示
// （完整路径由悬浮展开给出），否则 220 DIP 侧栏里「10.10.10」会把标题挤到不足十字。
struct ColumnPlan {
    int width = 0;         // 编号列宽（与度量同单位，本项目为 DIP）
    bool clipped = false;  // 是否有编号放不下完整形式、需要降段
};

// max_number_width：全目录最深编号的实测宽；em：正文字号（DIP）。
ColumnPlan plan_column(int max_number_width, int available_width, int em);

// 固定列宽下的编号显示形式：完整 / 末两段 / 末段。
enum class NumberForm : int { full = 0, two_segments = 1, tail = 2 };

NumberForm pick_number_form(int column_width, int full_width, int two_width, int tail_width);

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

// 追加一行说明到根列表末尾（`add_note` 放最前，用于「本书开头」类提示；
// 目录被上限截断时提示必须落在**末尾**，否则用户读完最后一章才看到它）。
int add_tail_note(Model& m, const std::string& label);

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

// ---- v6 变体 1（单列列表式）的行布局与行内文本 -------------------------------

// 行几何（单位与调用方一致，本项目为 DIP）。v6 的硬要求是「左边界唯一」：
// 标题从左边距起排、吃满整栏宽度（**没有右列**——用户定稿：目录不显示页码/百分比，
// 流式书没有页码，页族书的页码也不通用），超出可用宽时按字符边界截断加省略号。
struct RowLayout {
    int title_x = 0;      // 标题起点（= 左内边距）
    int title_right = 0;  // 标题可用右界（= 侧栏宽 - 右内边距）
    int title_width() const { return std::max(0, title_right - title_x); }
};

// 220 宽侧栏、pad 10、right_pad 24 时：title_right=196、标题可用宽 186。
RowLayout row_layout(int width, int pad, int right_pad);

// 标签自带编号（「第九章 文忠公」「3. 眉山」）时不再叠画层级编号，避免重复。
bool label_has_number(const std::string& label);

// 编号并入标题行时要画的编号前缀；空串 = 不画（说明行 / 无编号 / 标签已带编号）。
std::string inline_prefix(const Node& n);

int row_of_node(const std::vector<Row>& rows, int node);

// ---- v10 行栅格：零缩进 + 编号列（单位 DIP，纯标准库，渲染层只做 DPI 换算）------
// 设计系统 v2 §5（Gemini Helium 定稿，用户硬约束「目录不用缩进」）：
//   **全部层级同一左边界**（缩进恒 0），层级只靠字号/字重/灰度；
//   编号列宽 56（窄窗 48）、右对齐、tabular 数字，列后间距 12（窄窗 10）；
//   行高 32（窄窗 36）；L1 前 +16 上距 + 1 条细线；当前项竖条挂标题左缘 -8/-10。
inline constexpr int kIndentStepDip = 0;
inline constexpr int kIndentCapLevel = 0;
inline constexpr int kNumberColWideDip = 56;
inline constexpr int kNumberColNarrowDip = 48;
inline constexpr int kNumberGapWideDip = 12;
inline constexpr int kNumberGapNarrowDip = 10;
inline constexpr int kRowHWideDip = 32;
inline constexpr int kRowHNarrowDip = 36;
inline constexpr int kGroupGapDip = 16;      // L1 组头上距（spec：12–16）
inline constexpr int kBarInsetWideDip = 10;  // 当前项竖条：标题左缘 -10（窄窗 -8）
inline constexpr int kBarInsetNarrowDip = 8;
inline constexpr int kBarHWideDip = 20;      // 竖条高（窄窗 12）
inline constexpr int kBarHNarrowDip = 12;
inline constexpr int kNumberColumnDip = kNumberColWideDip;   // 兼容旧调用
inline constexpr int kNumberGapDip = kNumberGapWideDip;

// 层级缩进（DIP）：v10 恒 0（保留函数与调用点，栅格口径仍在 toc_model 一处）。
int depth_indent(int depth);

// 一行的墨迹规划（DIP，全部相对行左起点）。
struct RowInk {
    bool number_drawn = false;   // 是否画行号
    bool number_inline = false;  // 编号是否并入标题（而非右对齐进编号列）
    int indent = 0;              // 缩进
    int number_x = 0;            // 编号列右缘（number_inline 时 = 标题起点）
    int title_x = 0;             // 标题起点
};

RowInk row_ink(int depth);

// ---- v7：目录内过滤（面板顶部过滤框）---------------------------------------
// 匹配口径：不区分大小写的子串（只折叠 ASCII 大小写；UTF-8 多字节原样比较，
// CJK 不做拼音、不做归一化）。保留口径三条，单测逐条锁死：
//   1) 标签命中 → 保留（matches +1）；
//   2) 命中项的祖先链 → 保留（否则层级编号断裂、看不出归属）；
//   3) 当前章节所在链 → 保留（过滤后当前章节仍在列表里可见、带选中标记）。
// 过滤串为空时 keep 全 0、matches/kept 全 0（调用方据此回落到完整列表）。
struct FilterPlan {
    std::vector<char> keep;   // 下标 = 节点：该行是否出现在过滤后的列表里
    int matches = 0;          // 标签命中条数（不含仅为祖先链保留的行）
    int kept = 0;             // keep 为真的节点数（= 过滤后的行数）
};

FilterPlan filter_nodes(const Model& m, const std::string& query, int current_node);

// 过滤视图的可见行：先序，只保留 keep 为真的节点，**忽略折叠态**
//（过滤生效时命中的深层项必须看得见，否则等于没找到）。
void visible_rows_kept(const Model& m, const std::vector<char>& keep, std::vector<Row>& out);

// 子串查找，命中返回**原串**的字节偏移（高亮按原串画），未命中 npos。
// 比对前两侧都归一化：ASCII 大小写折叠、全角 ASCII（U+FF01..FF5E）折半角、
// **所有空白一律丢弃**（半角空格/制表/换行/NBSP U+00A0/表意空格 U+3000），
// 所以「风 起」与「风起」等价、「ＦＥＮＧＱＩ」与「fengqi」等价。
// **不做拼音**（全拼/首字母需表或库，属新依赖，未引入）。
// query 为空（或只有空白）恒返回 npos，避免"清空过滤=全部命中"。
size_t find_match(const std::string& label, const std::string& query);

// 浮层揭示的宽度截断（纯函数：只靠传入的 measure，不碰 wx）。
// 超上限时保尾部省略，并保底至少保留 floor_ratio 的字符（与滚动条提示同一口径）。
inline std::string ellipsize_tail(const std::string& text, int max_width,
                                  int ellipsis_width,
                                  const std::function<int(const std::string&)>& measure,
                                  double floor_ratio = 0.6)
{
    if (text.empty() || max_width <= 0 || !measure) return text;
    if (measure(text) <= max_width) return text;
    const std::string ell = "\xE2\x80\xA6";
    const int budget = max_width - ellipsis_width;
    int lo = 1;
    int hi = static_cast<int>(text.size());
    while (lo < hi) {
        const int mid = (lo + hi + 1) / 2;
        if (measure(text.substr(0, static_cast<size_t>(mid))) <= budget) lo = mid;
        else hi = mid - 1;
    }
    const int floor_n = std::max(1, static_cast<int>(text.size() * floor_ratio));
    const int keep = std::min(std::max(lo, floor_n), static_cast<int>(text.size()) - 1);
    return text.substr(0, static_cast<size_t>(keep)) + ell;
}
} // namespace toc_model
