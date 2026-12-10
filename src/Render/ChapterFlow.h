// E 方案（§3）：全局整数坐标 + 精确高度索引 —— 连续滚动的纯模型（无 wx / litehtml 依赖）。
//
// 动机：旧"三章带"模型用带内相对坐标 + 坐标搬运（cont_promote），窗口深度有限
// （prev/current/next 三章）时后向晋升守卫可能永不可达 → 短章簇永久卡死
// （Directing the Camera 的 FOREWORD↔ACKNOWLEDGMENTS）。本模型把滚动坐标改为
// 全书单一坐标轴 Y，段（章/页）只作为索引，不再搬运坐标。
//
// 不变量（可审查）：
//   1) offset 为前缀和：offset[i+1] - offset[i] == height[i]；
//   2) Y ∈ [0, max(0, total - vh)]，且 Y 的调整不依赖任何段文档是否就绪
//      （未就绪画占位，永不夹 scroll）→ 结构性无死锁；
//   3) 视口相交段集合 P(Y) 由索引直接算出，与段数/段高无关（短章簇不是特例）；
//   4) 坐标真身是锚点 (seg, off)，Y 是派生量——宽度/字号/缩放变化后由锚点重算。
#ifndef SR_CHAPTERFLOW_H
#define SR_CHAPTERFLOW_H

#include <cstdint>
#include <vector>

namespace reading {
namespace flow {

// 全书高度索引：height[i] 为第 i 段高（整数 px，与渲染同环境测得），
// offset 为前缀和（size == height.size() + 1）。
struct Index {
    std::vector<int> height;
    std::vector<int64_t> offset;

    // 由 height 重算 offset（高度修订后调用）。
    void rebuild();
    int size() const { return static_cast<int>(height.size()); }
    bool empty() const { return height.empty(); }
    int64_t total() const { return offset.empty() ? 0 : offset.back(); }
};

// 可滚上限：max(0, total - vh)。
int64_t limit(const Index& ix, int vh);

// 含 y 的段下标（y 落在段边界时取其后的段；空索引返回 -1）。
int segment_at(const Index& ix, int64_t y);

// 视口相交段集合：与视口 [y, y+vh) 相交的段构成连续区间 [first, last]。
struct Span {
    int first = -1;
    int last = -1;
    bool empty() const { return first < 0; }
};
Span visible(const Index& ix, int64_t y, int vh);

// 锚点 ↔ 全局坐标互转。
struct Anchor {
    int seg = -1;
    int64_t off = 0;
    bool valid() const { return seg >= 0; }
};
Anchor to_anchor(const Index& ix, int64_t y);
int64_t to_y(const Index& ix, const Anchor& a);

// 滚动静步：Y ← clamp(Y + dy, 0, limit)。不依赖段文档就绪 → 无死锁。
int64_t scroll_by(const Index& ix, int64_t y, int64_t dy, int vh);

} // namespace flow
} // namespace reading

#endif // SR_CHAPTERFLOW_H
