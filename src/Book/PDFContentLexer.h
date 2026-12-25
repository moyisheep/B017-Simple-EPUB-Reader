#ifndef PDF_CONTENT_LEXER_H
#define PDF_CONTENT_LEXER_H

// PDFContentLexer.h —— 内容流的记号器（操作数 / 操作符）。
//
// 操作数复用 PDFLexer（数字、字符串、名字、数组、字典）；操作符是连续的常规字符
// （如 `Tj`、`TJ`、`re`、`f*`）。`BI … ID … EI` 内联图像用 skip_inline_image() 整块跳过。

#include <cstddef>
#include <cstdint>
#include <string>

#include "PDFLexer.h"
#include "PDFObject.h"

namespace pdfdoc {

struct PDFContentToken {
  enum class Kind { Value, Op, End, Error } kind = Kind::End;
  PDFValue value;
  std::string op;
};

class PDFContentLexer {
 public:
  PDFContentLexer(const uint8_t* data, std::size_t size) : lex_(data, size, 0, 0), base_(data), size_(size) {}

  bool next(PDFContentToken& t);

  // 进入时刚读到 `BI`；跳到 `EI` 之后。失败置 failed()。
  bool skip_inline_image();

  bool failed() const { return failed_; }

 private:
  PDFLexer lex_;
  const uint8_t* base_ = nullptr;
  std::size_t size_ = 0;
  bool failed_ = false;
};

}  // namespace pdfdoc

#endif  // PDF_CONTENT_LEXER_H
