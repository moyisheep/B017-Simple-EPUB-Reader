// 选区 / 链接导航中性模型（清欠 L1-b）：客户区→文档坐标换算、选区归一化、
// 链接目标分类、矩形相交裁剪、跨节点选区文本拼接。纯标准库，零平台 / wx 依赖，
// 可在 CTest 中性目标直编直测；宿主 wx 层只负责事件采集与渲染回写。
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace sel {

struct Point {
    float x = 0.0f;
    float y = 0.0f;
};

// 视图口径：与宿主 on_paint 的 zoom / offset_x_doc / scroll_y 同口径。
// 屏幕 = zoom * doc + offset；docY = 屏幕Y + scroll_y（绘制时 y = -scroll_y）。
struct ViewMapping {
    float zoom = 1.0f;
    float offset_x = 0.0f;
    float scroll_y = 0.0f;
};

// 客户区逻辑像素 → 文档坐标。zoom ≤ 0 时按 1 兜底，避免除零。
Point client_to_doc(float cx, float cy, const ViewMapping& m);

// 文档坐标选区：anchor（按下点）/ focus（拖动当前点）。valid=false 表示无选区。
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

// 跨节点选区文本拼接：段 = (文本, 是否块级元素)。块级段间补单空格；
// 段内连续空白折叠为单空格；首尾空白裁剪。与浏览器选区复制口径一致。
std::string join_selected_text(const std::vector<std::pair<std::string, bool>>& segments);

} // namespace sel
