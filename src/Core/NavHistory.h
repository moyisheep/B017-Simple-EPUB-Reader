#pragma once
// ============================================================================
// NavHistory —— 阅读返回栈（SIMP-9 阅读体验第 9 条：内部链接跳转 + 返回栈）。
//
// 口径：正文里点到一条书内链接（同文件片段或其他 spine）之前，把**当前**阅读点
// 压栈；「返回上一步」弹栈后要回到跳转前那一点，而不是章首。
//
// 为什么带上比例与片段：跨章返回时目标章要重新排版，滚动量（像素）只在"同一份
// 版式"下有意义；比例 + 上下文片段是跨排版仍可找回的量（与 BookPosition.h 的
// 位置模型同口径）。同章返回则直接用像素量，逐像素相同。
//
// 纯模型、只依赖标准库：可在 CTest 直编，不碰 wx / litehtml。
// ============================================================================
#include <cstdint>
#include <string>
#include <vector>

namespace navhist {

struct Point {
    int spine = 0;            // 章节下标
    float ratio = -1.0f;      // 章内比例 0..1（跨排版找回；<0 = 未知）
    int64_t charOffset = -1;  // 章内纯文本字符偏移（旁证，口径见 Book/BookPosition.h）
    int pixelOffset = 0;      // 跳转前滚动量（同章返回逐像素复用）
    float docHeight = 0.0f;   // 跳转前章高：与 pixelOffset 配对，跨章返回时判定「同一排版」
    std::string snippet;      // 锚点上下文纯文本窗口
    std::string fingerprint;  // 锚点纯文本 blake16
};

// 同一阅读点：章号相同、比例差 < 1e-4、滚动量相同。
// 用于"同一条链接被重复点击/回调重入"时去重，避免返回栈里塞满同一个点。
inline bool same_point(const Point& a, const Point& b)
{
    const float diff = a.ratio - b.ratio;
    return a.spine == b.spine && diff < 1e-4f && diff > -1e-4f &&
           a.pixelOffset == b.pixelOffset;
}

class Stack {
public:
    static constexpr int kMaxDepth = 32;

    // 压栈；与栈顶是同一阅读点时忽略并返回 false。超过 kMaxDepth 丢最旧的一条。
    bool push(const Point& point)
    {
        if (!items_.empty() && same_point(items_.back(), point)) return false;
        if (static_cast<int>(items_.size()) >= kMaxDepth) items_.erase(items_.begin());
        items_.push_back(point);
        return true;
    }

    // 弹栈；空栈返回 false（调用方据此给出"没有可返回的位置"）。
    bool pop(Point& out)
    {
        if (items_.empty()) return false;
        out = items_.back();
        items_.pop_back();
        return true;
    }

    int  size() const { return static_cast<int>(items_.size()); }
    bool empty() const { return items_.empty(); }
    void clear() { items_.clear(); }
    // 仅在 !empty() 时调用（返回栈顶但不弹）。
    const Point& top() const { return items_.back(); }

private:
    std::vector<Point> items_;   // 末尾 = 最近压入
};

} // namespace navhist
