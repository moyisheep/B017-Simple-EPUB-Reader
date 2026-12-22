#pragma once
// golden_diff —— 像素回归的两层判据（替代「md5 逐字节相同」）。
//
// 为什么存在：md5 精确比较把「有意的视觉改动」与「真回归」判成同一件事，
// 结果是每次排版/抗锯齿改动都要重录基线，重录等于放弃回归。这里把判定拆成两层：
//
//   1. 感知层：dHash / aHash 指纹 + 每通道平均差 + 最大差 + 差异像素数与包围盒
//      + 最佳对齐位移。容忍 ≤2 级色差与亚像素级抗锯齿差异；内容位移 ≥2px、
//      整体色调漂移（调暗 ≥3 级）判红。
//   2. 结构层（文字渲染类样本）：行数、每行首尾 x、行高、章高、断行点哈希、
//      单行墨块（列连续性）。它把一次排版改动变成可读的清单——
//      「第 12 行行末右移 4px」「第 3 行缺墨 x=210..224」——而不是「两张图不一样」。
//
// 判定三态（不是二态）：
//   Pass          像素级无实质差异（含抗锯齿/≤2 级色差）
//   LayoutChange  页面确实变了，但变化全部落在「版式改动」语义里（行末移动、行数 ±1、
//                 断行点变化），逐行报出；是否算失败由配置决定（默认只报不拦）
//   Regression    真回归：≥2px 位移、色调整体漂移、整行错位、缺墨/缺字、行数大幅变化
//
// 参数全部来自配置文件（tests/golden/criteria.ini），不硬编码；配置缺项保留默认值
// 并在 load 结果里给出警告，不静默。
//
// 纯标准库 + 纯函数（除 PPM 读取），不依赖渲染栈，任何测试目标都能链接。

#include <cstdint>
#include <string>
#include <vector>

namespace golden {

// RGB8 图像（行优先、无行填充）。
struct Image {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgb;

    bool valid() const {
        return width > 0 && height > 0 &&
               rgb.size() == static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3;
    }
    std::size_t pixels() const { return static_cast<std::size_t>(width) * height; }
    std::size_t bytes() const { return rgb.size(); }
};

// P6 PPM 读取（兼容 CRLF 检出：头部只吞一个空白字符，遇 \r\n 一并吞掉）。
bool load_ppm(const std::string& path, Image& out);
bool write_ppm(const std::string& path, const Image& in);

// 旧判据留档：md5 用于「逐字节相同」对照，报告里与新判据并排给出。
std::string md5_hex(const std::uint8_t* data, std::size_t size);
std::string md5_hex_file(const std::string& path);

// ---- 判据参数（全部可配） ----
struct Criteria {
    // 感知层
    int color_tolerance = 2;      // 每通道色差 ≤ 该值视为「相同」（8 位色阶，1% 级）
    double max_diff_ratio = 0.02; // 差异像素占比超过它才需要看结构层
    int dhash_max_distance = 8;   // 64 位指纹汉明距离上限（仅作辅助信号）
    int ahash_max_distance = 8;
    double tone_median_max = 2.0; // 整帧每像素差的中位数上限：整页调色必动中位数，
                                  // 排版改动只动少数像素（中位数仍 0），两者靠这一条分开
    int large_diff_level = 16;    // 「实质改动」的单像素色差门槛（8 位色阶 6%，肉眼确定可见）
    double large_diff_ratio_max = 0.20; // 实质改动像素占比上限（结构未变时；防「换内容/错配色」）
    int shift_probe_px = 3;       // 对齐搜索半径
    int shift_fail_px = 2;        // 内容位移 ≥ 该值判回归
    // 结构层
    int ink_luma_max = 200;       // 灰度低于它算「有墨」
    double ink_row_min_ratio = 0.002; // 一行里有墨列占比 ≥ 该值才算文字行
    int line_gap_px = 2;          // 连续无墨行 ≥ 该值才算换行
    int run_gap_px = 2;           // 列上连续无墨 ≥ 该值才算两个墨块
    int line_start_tolerance_px = 2;  // 行首 x 变化上限（超过 = 整行错位/缩进变化）
    int line_top_tolerance_px = 2;    // 行顶 y 变化上限（超过 = 该行纵向错位）
    int line_end_tolerance_px = 24;   // 行末 x 变化上限（≈2 个汉字宽，仅用于报告措辞）
    int line_end_change_min_px = 2;   // 行末变化 ≥ 该值才算「版式改动」（≤1px 归抗锯齿/覆盖度）
    int line_count_delta_fail = 2;    // 行数变化 ≥ 该值判回归；=1 报 LayoutChange
    int chapter_height_tolerance_px = 2;
    int missing_ink_min_width_px = 4; // A 有墨 / B 无墨的连续区间 ≥ 该宽判缺墨（缺字）
    int line_shift_probe_px = 8;      // 行内水平对齐搜索半径（先对齐再找「洞」，否则整行推移会误判缺字）
    int ink_run_delta_fail = 2;       // 单行墨块数变化 ≥ 该值判回归
    // 判定
    bool layout_change_is_failure = false; // LayoutChange 是否算失败（发布闸门时开）
};

struct CriteriaLoad {
    Criteria criteria;
    bool loaded = false;              // 配置文件真的读到了
    std::vector<std::string> warnings; // 缺文件/未知键/坏值——必须回显，不静默
};

// 读 ini（缺文件 → 默认值 + 警告；未知键/坏值 → 警告并保留默认值）。
CriteriaLoad load_criteria(const std::string& path);
Criteria default_criteria();
// 配置文件定位：SR_GOLDEN_CRITERIA 环境变量 > SR_GOLDEN_CRITERIA_DIR 编译期目录 > 相对路径。
std::string criteria_path();

// ---- 感知层结果 ----
struct Perceptual {
    std::uint64_t dhash[2] = {0, 0};
    std::uint64_t ahash[2] = {0, 0};
    int dhash_distance = 0;
    int ahash_distance = 0;
    double mean_abs_diff = 0.0;   // 全帧每通道平均绝对差
    double median_abs_diff = 0.0; // 单像素最大通道差的中位数（整页调色 vs 局部改动的分界线）
    double p99_abs_diff = 0.0;    // 单像素最大通道差的 99 分位
    int max_abs_diff = 0;
    long diff_pixels = 0;         // 存在 >color_tolerance 通道差的像素数
    double diff_ratio = 0.0;      // diff_pixels / 像素总数
    double large_diff_ratio = 0.0; // 单像素色差 >large_diff_level 的像素占比（实质改动面积）
    int bbox[4] = {-1, -1, -1, -1}; // x0,y0,x1,y1（含端点，-1 = 无差异）
    int best_dx = 0;              // 最佳对齐位移（A → B）
    int best_dy = 0;
    double mean_abs_at_best = 0.0;
    double mean_abs_at_zero = 0.0;
};

// ---- 结构层结果 ----
struct TextLine {
    int top = 0, bottom = 0;   // 行顶/行底（含端点，设备像素）
    int left = 0, right = 0;   // 该行墨迹首/末列
    int runs = 0;              // 墨块数（列连续性）
    std::vector<std::uint8_t> cols; // 每列是否有墨（1/0），用于缺墨区间比对
};

struct Structure {
    int line_count = 0;
    int chapter_top = -1;      // 首行有墨 y
    int chapter_bottom = -1;   // 末行有墨 y
    int chapter_height = 0;    // chapter_bottom - chapter_top + 1
    int line_height_median = 0;
    std::uint64_t break_hash = 0; // 每行 (left,right) 序列的指纹
    std::vector<TextLine> lines;
};

// 断行点哈希（按字符偏移）：文字通道样本可传入每行累计字符偏移，得到字符级断行指纹。
// 像素通道没有字符信息，退化为 (left,right) 序列指纹（Structure::break_hash）。
std::uint64_t break_hash_from_offsets(const std::vector<std::int64_t>& line_char_offsets);

Structure analyze(const Image& image, const Criteria& criteria);

// ---- 行级差异 ----
struct LineDelta {
    int line = 0;             // A 中的行号（1 起）
    int matched = 0;          // B 中匹配到的行号（1 起；0 = 未匹配）
    int top_dy = 0;
    int start_dx = 0;
    int end_dx = 0;
    int run_delta = 0;
    int missing_ink_width = 0; // A 有墨 / B 无墨的最大区间宽度
    int missing_ink_x = -1;
    int added_ink_width = 0;   // B 有墨 / A 无墨的最大区间宽度
    int added_ink_x = -1;
    bool interesting() const {
        return matched == 0 || top_dy != 0 || start_dx != 0 || end_dx != 0 || run_delta != 0 ||
               missing_ink_width > 0 || added_ink_width > 0;
    }
};

// ---- 判定 ----
struct Verdict {
    enum Kind { Pass = 0, LayoutChange = 1, Regression = 2 };
    Kind kind = Pass;
    std::vector<std::string> reasons;
    const char* label() const;
    bool failed(const Criteria& criteria) const {
        return kind == Regression || (kind == LayoutChange && criteria.layout_change_is_failure);
    }
};

struct Report {
    Perceptual perceptual;
    Structure a;
    Structure b;
    std::vector<LineDelta> line_deltas; // 只含 interesting() 的行
    Verdict verdict;
    bool identical = false; // 逐字节相同（旧 md5 口径）
    std::string md5_a;
    std::string md5_b;
};

// 比对两张图并给出判定。尺寸不同 → Regression。
Report compare(const Image& a, const Image& b, const Criteria& criteria);

// 全量汇总：三个计数 + 一行汇总文本，供集成线写进批次报告。
// 「LAYOUT-CHANGE 有 N 条」必须逐条能对上某个提交的意图——对不上就是回归。
struct Tally {
    int pass = 0;
    int layout_change = 0;
    int regression = 0;
    void record(const Report& report);
    std::string line() const; // "golden: PASS=5 LAYOUT-CHANGE=1 REGRESSION=0"
};

// ---- 版式不变式（可读 JSON golden） ----
// 与「两张图互比」并行的一条通道：把一页的版式摘要落成 JSON 基线，默认**逐字段精确比较**
// （0 容差）。这样「整页挪 1 DIP」「字号改 1px」都会改到行数/行首缩进/行高/墨迹包围盒里的
// 至少一项而报红，而同一页重渲一次是完全相同的。抗锯齿差异只影响像素层，不进这张表。
struct LayoutGolden {
    std::string sample;            // 样本名（也是 JSON 文件名）
    int width = 0;
    int height = 0;
    int line_count = 0;
    int first_indent_px = 0;       // 首行墨迹左边界（版心左边界 + 首行缩进）
    int line_height_px = 0;        // 行高中位
    int ink_bbox[4] = {0, 0, 0, 0};// 墨迹包围盒 x0,y0,x1,y1
    // 逐行块坐标（top/left/right，设备像素，0 容差）。有它才能说「哪一块变了」，
    // 而不是只报「这张图变了」：第 k 行行带 y=…、行首/行末各移动多少。
    struct LineBox { int top = 0; int left = 0; int right = 0; };
    std::vector<LineBox> lines;
    std::uint64_t dhash = 0;
    std::uint64_t ahash = 0;
    std::string md5;
};

LayoutGolden layout_fingerprint(const Image& image, const Criteria& criteria,
                                const std::string& sample);
std::string layout_json(const LayoutGolden& golden);
// 解析失败返回 false 并给出可读原因（不静默）。
bool parse_layout_json(const std::string& text, LayoutGolden& out, std::string& error);

struct LayoutDiff {
    bool equal = true;
    std::vector<std::string> reasons; // 逐字段差异，人话（含逐行块坐标）
    int changed_lines = 0;            // 结构上真正变的行数
    int changed_top = -1;             // 变化行带的 y 范围（定位「哪一块」
    int changed_bottom = -1;
};
LayoutDiff compare_layout(const LayoutGolden& golden, const LayoutGolden& current,
                          const Criteria& criteria);

// 与落盘的 JSON 基线文件比对（缺文件 / 解析失败 → 返回 false 并填 error，不静默）。
bool compare_against_json_file(const std::string& json_path, const Image& current,
                               const Criteria& criteria, LayoutDiff& diff, std::string& error);

// 文本报告（人能读，也便于贴进报告）；max_lines 限制行级清单条数。
std::string format_text(const std::string& name_a, const std::string& name_b, const Report& report,
                        const Criteria& criteria, int max_lines = 12);
// JSON（机器可读，给集成线聚合用）。
std::string format_json(const std::string& name_a, const std::string& name_b, const Report& report,
                        const Criteria& criteria);

} // namespace golden
