#ifndef PDF_LEXER_H
#define PDF_LEXER_H

// PDFLexer.h —— PDF 对象记号器 + 单对象解析（PDFObject 的语法层）。
//
// 设计：
//   * 只在内存视图上跑（`data_` 指向调用方已读进来的窗口），不分配 token 数组；
//   * 解析到缓冲区末尾才失败的，置 `truncated()`，供 PDFResolver 加大读取窗口重试；
//   * 递归深度上限 64（防畸形嵌套）。

#include <cstddef>
#include <cstdint>
#include <string>

#include "PDFObject.h"

namespace pdfdoc {

class PDFLexer {
 public:
  PDFLexer() = default;
  PDFLexer(const uint8_t* data, std::size_t size, std::size_t pos = 0, uint64_t base_offset = 0) {
    reset(data, size, pos, base_offset);
  }

  void reset(const uint8_t* data, std::size_t size, std::size_t pos = 0, uint64_t base_offset = 0) {
    data_ = data;
    size_ = size;
    pos_ = pos;
    base_offset_ = base_offset;
    truncated_ = false;
    depth_exceeded_ = false;
  }

  bool eof() const { return pos_ >= size_; }
  std::size_t pos() const { return pos_; }
  void set_pos(std::size_t p) { pos_ = p; }
  bool truncated() const { return truncated_; }
  bool depth_exceeded() const { return depth_exceeded_; }

  // 跳过空白与注释（`%` 到行尾）。
  void skip_space();

  // 读下一个值（数字/字符串/名字/数组/字典/true/false/null/间接引用）。深度上限 64。
  bool parse_value(PDFValue& out, int depth = 0);

  // `n g obj <value>`：成功后 out 为该对象的值；若其后紧跟 stream 关键字，
  // out 的 type 变为 Stream 并记下 stream_offset（相对文件）。
  bool parse_indirect(PDFValue& out, int* objnum, int* gen);

  // 匹配关键字（要求后面是空白/分隔符/EOF）。
  bool consume(const char* kw);

  // 读一个整数（允许前导 +/-）。
  bool read_int64(int64_t& out);

 private:
  static bool is_space(uint8_t c);
  static bool is_delim(uint8_t c);
  bool parse_name(std::string& out);
  bool parse_literal_string(std::string& out);
  bool parse_hex_string(std::string& out);
  bool parse_array(PDFValue& out, int depth);
  bool parse_dict(PDFValue& out, int depth);
  bool parse_number(PDFValue& out, bool& is_int, int64_t& iv);
  bool try_parse_ref(PDFValue& out);

  const uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t pos_ = 0;
  uint64_t base_offset_ = 0;
  bool truncated_ = false;
  bool depth_exceeded_ = false;
};

}  // namespace pdfdoc

#endif  // PDF_LEXER_H
