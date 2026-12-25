#ifndef PDF_CMAP_H
#define PDF_CMAP_H

// PDFCMap.h —— CMap 与 ToUnicode CMap 的解析（§9.7.5 / §9.10.3）。
//
// 解析的语法子集：
//   begincodespacerange … endcodespacerange  <lo> <hi>
//   beginbfchar / endbfchar                   <src> <dst-utf16>
//   beginbfrange / endbfrange                 <lo> <hi> <dst> | <lo> <hi> [<d>…]
//   begincidchar / cifrange                   <src> <int>
// 其它 CMap 关键字忽略。lookup() 返回码→目标值（Unicode 码点或 CID，取决于 CMap 种类）。

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pdfdoc {

class PDFCMap {
 public:
  void parse(const std::string& text);

  // Identity-H/V：2 字节大端码，码 = CID，无 uni 映射。
  static PDFCMap identity(bool vertical);
  void set_identity(bool vertical);

  bool is_vertical() const { return vertical_; }

  // 按 codespace 切分字符串为码序列。
  void split(const std::string& bytes, std::vector<uint32_t>& codes) const;

  bool lookup(uint32_t code, uint32_t& out) const;
  bool has_mapping() const { return !map_.empty() || !ranges_.empty(); }
  bool has_codespace() const { return !codespace_.empty(); }

 private:
  struct Range {
    uint32_t lo = 0;
    uint32_t hi = 0;
    uint32_t dst = 0;
  };
  struct CodeRange {
    uint32_t lo = 0;
    uint32_t hi = 0;
    int len = 1;
  };
  bool identity_ = false;
  bool vertical_ = false;
  std::vector<CodeRange> codespace_;
  std::map<uint32_t, uint32_t> map_;
  std::vector<Range> ranges_;
};

}  // namespace pdfdoc

#endif  // PDF_CMAP_H
