#ifndef PDF_SHADING_H
#define PDF_SHADING_H

// PDFShading.h —— 渐变（sh）的函数求值：FunctionType 2（C0/C1/N）与 3（Bounds/Encode/Functions 拼接）。

#include <vector>

#include "PDFDisplayList.h"
#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;

// 求 f(t) 的分量值（0..1 归一，分量数由函数决定：1 灰 / 3 RGB / 4 CMYK）。
bool pdf_eval_shading_func(PDFResolver& r, const PDFValue* fn, double t, std::vector<double>& out,
                           int depth);

// 分量值 → PDFColor（4 分量按 DeviceCMYK 转 RGB）。
PDFColor pdf_shading_color(const std::vector<double>& v);

// 构建一个可光栅的渐变绘制项：读 /ShadingType 2/3、/Coords、/Extend、/Function 并求 256 级色带。
// ctm 为渐变空间 -> 页坐标的 6 元仿射矩阵；不支持的着色类型或函数失败时返回 false。
bool pdf_build_shading_draw(PDFResolver& r, const PDFValue* shading, const float ctm[6], float alpha,
                            PDFShadingDraw& out);

}  // namespace pdfdoc

#endif  // PDF_SHADING_H
