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

}  // namespace pdfdoc

#endif  // PDF_SHADING_H
