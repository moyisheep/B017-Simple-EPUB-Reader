#ifndef PDF_OUTLINE_H
#define PDF_OUTLINE_H

// PDFOutline.h —— 书签大纲（§12.3.3）与命名目标（/Names /Dests、/Dests）。
//
// 输出顺序 = 先序遍历（与阅读顺序一致）；每个条目给出 depth（0 = 顶层）与 page（0 基页下标，
// 解析不到为 -1）。环/深度/条目数都有上限。

#include <memory>
#include <vector>

#include "PDFDocument.h"
#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;
class PDFPages;

class PDFOutline {
 public:
  std::vector<PDFOutlineItem> read(PDFResolver& resolver,
                                   const std::shared_ptr<const PDFValue>& catalog,
                                   PDFPages& pages);
};

}  // namespace pdfdoc

#endif  // PDF_OUTLINE_H
