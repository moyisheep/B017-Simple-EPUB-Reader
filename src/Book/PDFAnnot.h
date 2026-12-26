#pragma once

// PDFAnnot.h —— 注解外观（/Annots 的 /AP /N 表单流）收集。
// 这里只负责把每个外观解码并按 /BBox -> /Rect 算出变换矩阵，解释仍由调用方的同一套解释器完成。

#include <cstdint>
#include <memory>
#include <vector>

#include "PDFDocument.h"
#include "PDFObject.h"
#include "PDFPattern.h"

namespace pdfdoc {

class PDFPages;
class PDFResolver;

struct PDFAnnotAppearance {
    std::vector<uint8_t> content;              // 已解码的外观流内容
    std::shared_ptr<const PDFValue> resources; // 外观自带的 /Resources（可能为空）
    PDFMat ctm;                                // 外观空间 -> 页面空间
};

// 收集一页的注解外观（/Annots 上限 256 个）：只取 /AP /N 是表单流的注解，
// /BBox 与 /Rect 必须都存在且非退化。没有可用外观时返回空表。
std::vector<PDFAnnotAppearance> pdf_collect_annot_appearances(const PDFValue* page_dict,
                                                              PDFResolver& resolver);

// 收集一页的链接注解（/Subtype /Link）：URI 或页内目标页（/Dest、/A /GoTo、命名目标），上限 256 个。
std::vector<PDFLink> pdf_collect_page_links(const PDFValue* page_dict, PDFPages& pages,
                                            PDFResolver& resolver);

}  // namespace pdfdoc
