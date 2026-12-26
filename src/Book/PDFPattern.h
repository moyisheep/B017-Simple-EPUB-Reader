#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;

// 2x3 仿射矩阵：[a b c d e f]，与 PDF 书写顺序一致（x' = ax + cy + e, y' = bx + dy + f）。
struct PDFMat {
    float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};

inline PDFMat mul(const PDFMat& m, const PDFMat& n) {
    return PDFMat{m.a * n.a + m.b * n.c, m.a * n.b + m.b * n.d,
                  m.c * n.a + m.d * n.c, m.c * n.b + m.d * n.d,
                  m.e * n.a + m.f * n.c + n.e, m.e * n.b + m.f * n.d + n.f};
}

inline PDFMat translate_mat(float tx, float ty) {
    PDFMat m;
    m.e = tx;
    m.f = ty;
    return m;
}

// 解释单个 tile 内容流的回调：完整内容字节、tile 自己的资源（可能为空 -> 用外层资源）、tile 的 CTM。
using PDFTileRunner = std::function<bool(const std::vector<uint8_t>&, const PDFValue*, const PDFMat&)>;

// 平铺图案（PatternType 1）铺排：按 /XStep /YStep /Matrix 把 tile 铺满用户空间范围
// [ux0,uy0,ux1,uy1]（路径 bbox，光栅只有矩形 clip，故不做路径形状裁剪）。
// 返回 true 表示已铺排（调用方不再常规填充）；false 表示未处理（调用方计 unsupported）。
bool pdf_expand_tiling_pattern(const std::shared_ptr<const PDFValue>& pat, float ux0, float uy0,
                               float ux1, float uy1, const PDFMat& ctm, PDFResolver& resolver,
                               const PDFTileRunner& run_tile,
                               const std::function<bool()>& can_add_item);

}  // namespace pdfdoc
