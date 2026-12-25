#ifndef PDF_TEXT_H
#define PDF_TEXT_H

// PDFText.h —— DisplayList → 文本层（字形 → 行 → 词；阅读顺序）。M3 只做横排。
//
// 输出坐标：内部行为页面坐标（pt，y 向上）；公有 PDFTextLine 为归一化 [0,1] 左上原点。

#include <string>
#include <vector>

#include "PDFDisplayList.h"
#include "PDFDocument.h"

namespace pdfdoc {

struct PDFTextSpan {
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  std::string text;
};

struct PDFTextLineInternal {
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  std::string text;
  std::vector<PDFTextSpan> words;
};

std::string pdf_utf8_from_codepoint(uint32_t cp);

// 行按阅读顺序（页面坐标，y 向上）：先自上而下，再自左向右。
std::vector<PDFTextLineInternal> pdf_extract_text_lines(const PDFDisplayList& dl);

// 页面坐标 → 归一化 [0,1]（左上原点）。
std::vector<PDFTextLine> pdf_normalize_text_lines(const std::vector<PDFTextLineInternal>& lines,
                                                  const PDFDisplayList& dl);

std::string pdf_lines_to_text(const std::vector<PDFTextLineInternal>& lines);

}  // namespace pdfdoc

#endif  // PDF_TEXT_H
