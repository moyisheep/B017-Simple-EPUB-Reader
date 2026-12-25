#ifndef PDF_CONTENT_H
#define PDF_CONTENT_H

// PDFContent.h —— 内容流解释器：记号 → PDFDisplayList（页坐标 pt，y 向上）。
//
// M3 覆盖：图形状态（q/Q/cm/w）、颜色（g/rg/k 等）、路径（m/l/c/v/y/h/re）与绘制
// （S/f/B/…/n）、裁剪标记（W/W*）、文本（BT/ET/Tf/Td/TD/Tm/T*/Tc/Tw/Tz/TL/Ts/Tr/
// Tj/TJ/'/"）、XObject 图像（Do → PDFImageDraw）、内联图像（BI/ID/EI）、标记内容忽略；
// Form XObject 递归（/Matrix 并入 CTM，深度上限 12；/BBox 裁剪未做）；
// 渐变（sh → PDFShadingDraw）、ExtGState 透明度（ca/CA）。
// 单页绘制项与 Form 进入次数有预算（超限计 unsupported_ops）；Pattern 填充与 Type3 属后置。

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "PDFDisplayList.h"
#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;
class PDFPages;
class PDFFont;

class PDFContent {
 public:
  PDFContent(PDFResolver& resolver, PDFPages& pages);

  // 解释第 page 页（0 基）。空页（无 /Contents）成功返回 true 且 out 为空。
  bool interpret(int page, PDFDisplayList& out, std::string* err);

  int unsupported_ops() const { return unsupported_ops_; }

 private:
  PDFResolver& resolver_;
  PDFPages& pages_;
  int unsupported_ops_ = 0;
};

}  // namespace pdfdoc

#endif  // PDF_CONTENT_H
