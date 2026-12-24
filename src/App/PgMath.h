#pragma once
// ============================================================================
// pg_math.height —— 分页模式视口/页映射的中性计算面（std-only，header-only）。
//
// 对齐 D3 坐标模型：scroll_y / doc_h 为文档 CSS 逻辑 px；zoom 为文档→视口缩放比。
// 可见文档高 vh_doc = 物理视口红高 / zoom。页边界按文档 px 划分，避免分页模式在
// zoom≠1 时混用物理 px 导致页数 / 当前页 / 跳转错位。
// 抽到本中性头便于 CTest 直编断言；生产 wx 路径仅经头访问，不引入新 TU。
// ============================================================================

#include <algorithm>
#include <cmath>

namespace pgmath {

// 可见文档高（文档 px）。vh_px 为物理视口红高（DIP）；zoom 钳到 ≥0.25 防空除。
inline float view_h_doc(float vh_px, float zoom)
{
    return std::max(1.0f, vh_px / std::max(0.25f, zoom));
}

// 总页数（1 基计数，0 基页索引 [0, count-1]）。
inline int page_count(float doc_h, float vh_doc)
{
    vh_doc = std::max(1.0f, vh_doc);
    return std::max(1, static_cast<int>(std::ceil(std::max(0.0f, doc_h) / vh_doc)));
}

// 翻页键/点击翻页的整页步进：按方向移动恰好 ±1 页并钳到 [0,count-1]；
// delta 只取符号，避免一次按键跳多页（分页设计 B：Single 严格 ±1 页）。
inline int page_step(int page, int delta, int count)
{
    if (count <= 0) return 0;
    const int d = (delta > 0) ? 1 : ((delta < 0) ? -1 : 0);
    return std::clamp(page + d, 0, count - 1);
}

// 第 n 页顶部对应的 scroll_y（文档 px），钳到末尾可达位置。
// 末页页顶被钳成 doc_h-vh：当 (count-1)*vh > doc_h-vh（末页不满一屏，几乎总是）时，它早于整齐边界 (count-1)*vh。page_for 必须用同一组页顶判页。
inline float page_top(int n, float vh_doc, float doc_h)
{
    vh_doc = std::max(1.0f, vh_doc);
    n = std::clamp(n, 0, std::max(0, page_count(doc_h, vh_doc) - 1));
    return std::min(static_cast<float>(n) * vh_doc,
                    std::max(0.0f, doc_h - vh_doc));
}

// scroll_y（文档 px）落在第几页（0 基）。与 page_top **严格互逆**：
//   page_for(page_top(i, vh, doc_h), vh, doc_h, count) == i  对每个 i ∈ [0, count-1] 成立。
// 旧实现只用 floor(scroll/vh)，末页因页顶被钳到 doc_h-vh 会被判回上一页
// （实测 doc_h=1267.47 / vh=720：page_top(1)=547.47 → floor(0.760)=0，翻到末页页码不动）。
// 现在改为「按页顶判页」：一段 scroll 一旦到达第 i 页页顶，就属于第 i 页。
inline int page_for(float scroll_y, float vh_doc, float doc_h, int count)
{
    vh_doc = std::max(1.0f, vh_doc);
    count = std::max(1, count);
    const float s = std::max(0.0f, scroll_y);
    int p = std::clamp(static_cast<int>(std::floor(s / vh_doc)), 0, count - 1);
    while (p + 1 < count && s >= page_top(p + 1, vh_doc, doc_h) - 1.0e-3f) ++p;
    return p;
}

} // namespace pgmath
