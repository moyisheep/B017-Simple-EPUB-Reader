// 选区 / 链接导航中性模型（清欠 L1-b）：客户区→文档坐标换算、选区归一化、
// 链接目标分类、矩形相交裁剪、跨节点选区文本拼接。纯标准库，零平台 / wx 依赖，
// 可在 CTest 中性目标直编直测；宿主 wx 层只负责事件采集与渲染回写。
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace sel {

struct Point {
    float x = 0.0f;
    float y = 0.0f;
};

// 视图口径：与宿主 on_paint 的 zoom / offset_x_doc / scroll_y / offset_y_doc 同口径。
// 四个量均为文档单位（offset 已除 zoom）——on_paint 在 zoom 变换下调用
// doc->draw(0, offset_x_doc, -scroll_y + offset_y_doc)，故：
//   屏幕X = zoom * (docX + offset_x)
//   屏幕Y = zoom * (docY - scroll_y + offset_y)
struct ViewMapping {
    float zoom = 1.0f;
    float offset_x = 0.0f;   // 版心水平居中偏移（文档单位，已除 zoom）
    float scroll_y = 0.0f;   // 滚动量（文档单位）
    float offset_y = 0.0f;   // 单页垂直居中偏移（文档单位，已除 zoom）；其余模式恒 0
};

// 客户区逻辑像素 → 文档坐标。zoom ≤ 0 时按 1 兜底，避免除零。
// C1：offset 是文档单位，必须先除 zoom 再减；纵向补 offset_y_doc。
Point client_to_doc(float cx, float cy, const ViewMapping& m);

// 文档坐标 → 客户区逻辑像素（on_paint zoom 变换的逆换算，与 client_to_doc 互逆）。
// C2：overlay 高亮矩形用它把文档盒映射到屏幕，与 doc->draw 口径统一。
Point doc_to_client(float dx, float dy, const ViewMapping& m);

// 文档坐标选区：anchor（按下点）/ focus（拖动当前点）。valid=false 表示无选区。
// 仅用于矩形语义路径（DjVu 页图 zone 划选、spread 槽位反算）；正文文本走 TextRange。
struct Range {
    Point anchor;
    Point focus;
    bool valid = false;
    bool dragging = false;

    void clear();
    void begin(Point p);   // 按下：锚点 = 焦点 = p，进入拖动态
    void update(Point p);  // 拖动：更新焦点
    void end();            // 抬起：结束拖动态（保留选区供复制 / 高亮）

    Point top_left() const;
    Point bottom_right() const;
    bool empty() const;    // 零长度（锚 / 焦点重合）
};

// 字符级文本选区：begin/end 是章节扁平文本的字节偏移，恒有 begin <= end。
// 扁平文本 = 全章文本项的绘制串按文档序拼接（块边界就地插 '\n'），见 ChapterTextIndex。
// 用两个整数而不是 (元素, 偏移) 对：复制 = 子串、方向 = 整数比较、键盘扩展 = ±1，
// 跨项 / 跨行 / 跨段不需要任何特殊分支。
struct TextRange {
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
    bool valid = false;
    bool dragging = false;

    void clear()
    {
        begin = 0;
        end = 0;
        valid = false;
        dragging = false;
    }
    bool empty() const { return !valid || begin >= end; }
    // 按方向无关地写入：b/e 任意先后。
    void set(std::uint32_t b, std::uint32_t e)
    {
        begin = std::min(b, e);
        end = std::max(b, e);
        valid = true;
    }
};

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    bool valid = false;

    Rect() = default;
    Rect(float x_, float y_, float w_, float h_)
        : x(x_), y(y_), w(w_), h(h_), valid(true) {}
};

// 元素盒与选区矩形相交裁剪（文档坐标）；不相交返回 valid=false。
Rect intersect_box(const Rect& box, const Range& r);

enum class LinkKind { Internal, AnchorOnly, External, None };

struct LinkTarget {
    LinkKind kind = LinkKind::None;
    std::string path;       // 去 fragment 后的相对路径
    std::string fragment;   // '#' 后锚点名（可空）
    std::string raw;        // 原始 href
};

// 是否外部 scheme：http/https/ftp/mailto/tel/javascript、协议相对 "//"。
bool is_external_scheme(const std::string& href);

// 解析 href：拆分路径 / 锚点，分类为书内相对链接 / 仅锚点 / 外部链接。
LinkTarget parse_link(const std::string& href);

// ---- C 批：页族书（DjVu）划选接入 ----
// 页面文本行（TXT zone）：矩形为归一化页面坐标（左上原点，[0,1]），无单位。
struct PageTextWord {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    std::string text;
};
struct PageTextLine {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    std::string text;
    std::vector<PageTextWord> words;   // 词级区域（可选，DjVu TXTa/TXTz 有 WORD 子区时填充）
};

// 选区（归一化页面矩形 nx/ny/nw/nh）与行矩形求交提取文本：
// y 优先命中行，按阅读序（y 升序）排列；行内按 words 的 x 区间取词
//（拉丁词间补空格），无词级数据时按 x 区间比例截取字符；行间 \n 连接。
std::string extract_zone_text(const std::vector<PageTextLine>& lines,
                              float nx, float ny, float nw, float nh);

} // namespace sel
