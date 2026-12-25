#ifndef PDF_METADATA_H
#define PDF_METADATA_H

// PDFMetadata.h —— 文档元数据（Info 字典 §14.3.2 + XMP 后备 §14.3.3）与文本串解码。
//
// 文本串编码（§7.9.2）：`FE FF` → UTF-16BE；`EF BB BF` → UTF-8（PDF 2.0）；
// 否则 PDFDocEncoding（实现：ASCII 原样 + 高半区按 Latin-1 近似）。

#include <memory>
#include <string>

#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;
class PDFXref;

struct PDFMetadata {
  std::string title;
  std::string author;
  std::string subject;
  std::string creator;
  std::string producer;
  bool has_xmp = false;
};

std::string pdf_decode_string_bytes(const std::string& s);
std::string pdf_decode_text_string(const PDFValue& v);

// 从 Info（trailer /Info）读，缺的字段用 XMP（catalog /Metadata）补。
void pdf_read_metadata(PDFResolver& resolver, const PDFXref& xref, const PDFValue* catalog,
                       PDFMetadata& out);

}  // namespace pdfdoc

#endif  // PDF_METADATA_H
