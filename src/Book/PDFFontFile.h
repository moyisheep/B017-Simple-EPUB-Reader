#ifndef PDF_FONT_FILE_H
#define PDF_FONT_FILE_H

// PDFFontFile.h —— 嵌入字体程序（FontFile/FontFile2/FontFile3）→ 字形轮廓（M4）。
//
// 轮廓由 FreeType 经 FT_Outline_Decompose 取出，单位为 em（1 = 一个字号，y 向上），
// 与 PDF 字形空间（1/1000 em）无关；调用方按 font.size 与书写方向缩放到页面坐标。
// 未嵌入字体程序时按 base_font 名回退系统字体（Windows 字体目录），回退失败则 valid()=false。

#include <cstdint>
#include <memory>

#include "PDFDisplayList.h"
#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;
class PDFFont;

class PDFFontFile {
 public:
  ~PDFFontFile();
  PDFFontFile(const PDFFontFile&) = delete;
  PDFFontFile& operator=(const PDFFontFile&) = delete;

  // 取嵌入字体程序 → FreeType face；没有嵌入程序时尝试系统字体回退。
  static std::shared_ptr<PDFFontFile> load(PDFResolver& resolver, const PDFFont& font);

  bool valid() const;
  bool is_fallback() const;
  int units_per_em() const;

  // 字符码 → 字形轮廓（em 单位，y 向上）。false = 无轮廓（空白/缺失/失败）。
  bool outline(const PDFFont& font, uint32_t code, PDFPathCommand& out) const;

  // 字符码 → 字形步进（em 单位）。
  double advance_em(const PDFFont& font, uint32_t code) const;

 private:
  struct Impl;
  PDFFontFile();
  std::unique_ptr<Impl> impl_;
};

}  // namespace pdfdoc

#endif  // PDF_FONT_FILE_H
