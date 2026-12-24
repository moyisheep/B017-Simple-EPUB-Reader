// 选区 / 链接导航中性模型（清欠 L1-b）：客户区→文档坐标换算、选区归一化、
// 链接目标分类、矩形相交裁剪、跨节点选区文本拼接。纯标准库，零平台 / wx 依赖，
// 可在 CTest 中性目标直编直测；宿主 wx 层只负责事件采集与渲染回写。
#pragma once
#include "../Book/PageTextTypes.h"   // sel::PageTextWord/PageTextLine（Book 域纯数据）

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
//
// 主轴（axis）决定「滚动量落在哪根轴」：
//   横排（Horizontal）：文字沿 +x 推进，滚动 = docY - scroll_y（上式）
//   竖排（Vertical）  ：列沿 -x 排布、字沿 +y 推进，滚动 = docX - scroll_x：
//       屏幕X = zoom * (docX - scroll_x + offset_x)
//       屏幕Y = zoom * (docY + offset_y)
//
// 这些字段**刻意不给默认值**：新增字段后所有聚合初始化点必须显式补全，漏改一处
// 就编译失败。历史上「offset 是文档单位却当屏幕像素用」（SIMP-19 §C1）正是默认值
// 掩盖漏改的产物——别再给它们加 `= 0.0f`。
enum class Axis { Horizontal, Vertical };

struct ViewMapping {
    // 只有具名构造能建映射（不是聚合体）：聚合初始化「少给几个字段」时会静默
    // 把值塞进相邻字段（实测过 4 个 float 初始化 6 字段 → axis 落到 Horizontal），
    // 那正是本类缺陷的来源。限制成具名入口后，漏填/错位在编译期就没有写法。
    ViewMapping(float zoom_value, float offset_x_value, float scroll_x_value,
                float scroll_y_value, float offset_y_value, Axis axis_value)
        : zoom(zoom_value), offset_x(offset_x_value), scroll_x(scroll_x_value),
          scroll_y(scroll_y_value), offset_y(offset_y_value), axis(axis_value) {}

    float zoom;              // 缩放（>0；≤0.05 时换算按 1 兜底）
    float offset_x;          // 版心水平偏移（文档单位，已除 zoom）
    float scroll_x;          // 竖排列轴滚动量（文档单位）；横排恒 0
    float scroll_y;          // 横排行轴滚动量（文档单位）；竖排恒 0
    float offset_y;          // 单页/竖排垂直偏移（文档单位，已除 zoom）
    Axis axis;               // 主轴：滚动量作用在哪根轴上
};

// 具名构造：5 个 float 的位置参数极易写错轴，而错轴是静默错误（编译器不报）。
inline ViewMapping horizontal_mapping(float zoom, float offset_x, float scroll_y, float offset_y) {
    return ViewMapping{ zoom, offset_x, 0.0f, scroll_y, offset_y, Axis::Horizontal };
}
inline ViewMapping vertical_mapping(float zoom, float offset_x, float scroll_x, float offset_y) {
    return ViewMapping{ zoom, offset_x, scroll_x, 0.0f, offset_y, Axis::Vertical };
}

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
    union { float w = 0.0f; float width; };
    union { float h = 0.0f; float height; };
    bool valid = false;

    Rect() = default;
    Rect(float x_, float y_, float w_, float h_)
        : x(x_), y(y_), w(w_), h(h_), valid(true) {}
};

// 元素盒与选区矩形相交裁剪（文档坐标）；不相交返回 valid=false。
Rect intersect_box(const Rect& box, const Range& r);

// 选区高亮块装配的输入：一个「文本项」已裁好左右边缘的盒 + 它在扁平文本里的字节区间。
// hidden = 参与字节顺序但不画高亮的项（空白文字层等），只用来接续 prev_end。
struct RunPiece {
    Rect box;
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
    bool hidden = false;
};

// 选区高亮块装配（纯函数，App 层与单测共用同一份判据）：
//   · 同一行 = 两块纵向重叠超过较矮者的 50%（行内上下标 / 混排字体项高不同也算同行）；
//   · 相邻两项之间的扁平文本字节只有空白 ⇒ 合成一块。两端对齐把行内余量摊在项与项
//     之间（实测 568 px 行宽下每处 1.29 px），项盒不含这段余量，逐项画就是「竖条缝」；
//     字节里出现 '\n'（block 边界）时不合并，表格列 / 不同段落因此不会被粘起来。
// legacy_tolerance = 旧判据（同行等高 + 1 px 容差），只给反向取证用。
std::vector<Rect> merge_run_rects(const std::vector<RunPiece>& pieces,
                                  const std::string& flat, bool legacy_tolerance);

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

// 页面文本行类型位于 Book 域（PageTextTypes.h），SelectionModel 聚合使用。

// 选区（归一化页面矩形 nx/ny/nw/nh）与行矩形求交提取文本：
// y 优先命中行，按阅读序（y 升序）排列；行内按 words 的 x 区间取词
//（拉丁词间补空格），无词级数据时按 x 区间比例截取字符；行间 \n 连接。
std::string extract_zone_text(const std::vector<PageTextLine>& lines,
                              float nx, float ny, float nw, float nh);

} // namespace sel
