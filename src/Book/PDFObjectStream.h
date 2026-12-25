#ifndef PDF_OBJECT_STREAM_H
#define PDF_OBJECT_STREAM_H

// PDFObjectStream.h —— 对象流（/Type /ObjStm）的头部索引（§7.5.7）。
//
// 解压后的正文头：`/N` 对 `对象号 偏移`（十进制文本）；偏移相对 `/First`。
// 只负责索引，不解析对象本体（解析归 PDFResolver）。

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pdfdoc {

class PDFObjectStream {
 public:
  // data 为解压后的对象流字节；n/first 来自对象流字典（/N /First）。
  bool parse(const std::vector<uint8_t>& data, int n, int first, std::string* err);

  int count() const { return static_cast<int>(entries_.size()); }

  // 按序号取：对象号与相对 /First 的偏移。
  bool at(int index, int& objnum, uint64_t& offset) const;

  // 按对象号找序号（找不到返回 -1）。
  int index_of(int objnum) const;

  int first() const { return first_; }

 private:
  int first_ = 0;
  std::vector<std::pair<int, uint64_t>> entries_;
};

}  // namespace pdfdoc

#endif  // PDF_OBJECT_STREAM_H
