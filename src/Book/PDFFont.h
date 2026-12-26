#ifndef PDF_FONT_H
#define PDF_FONT_H

// PDFFont.h —— 字体字典 → 度量 / 编码 / ToUnicode / 码切分（§9.6–§9.10）。
//
// M3 覆盖：简单字体（Type1/TrueType 的 Widths）+ Type0（Identity-H/V 的 DW/W + ToUnicode）。
// 回退优先级：ToUnicode →（复合且 CIDSystemInfo.Ordering=="UCS2" 时直接用码）→
// 简单字体 ASCII 区（32..126）→ U+FFFD。其余编码/AGL/嵌入 CMap 属 M5。
// 字体程序（FontFile*）的轮廓加载在 M4 的 PDFFontFile。

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "PDFCMap.h"
#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;
struct PDFPathCommand;

class PDFFont {
 public:
  bool init(PDFResolver& resolver, int objnum, const std::shared_ptr<const PDFValue>& dict);

  int object_num() const { return objnum_; }
  bool is_composite() const { return composite_; }
  bool is_vertical() const { return vertical_; }
  const std::string& base_font() const { return base_font_; }

  // 字形宽度（1/1000 文本空间单位）。
  double width_1000(uint32_t code) const;
  // 竖排步进（正数，向下）；M5 用 W2，当前回退为 width_1000。
  double vertical_advance_1000(uint32_t code) const { return width_1000(code); }

  // 按字体码空间切分字符串为码序列。
  void split(const std::string& bytes, std::vector<uint32_t>& codes) const;

  // 字符码 → Unicode（映射不到 = 0xFFFD）。
  uint32_t to_unicode(uint32_t code) const;

  // 码 → 字形索引（M4 由 PDFFontFile 填；当前：复合 Identity 返回码本身）。
  int glyph_id(uint32_t code) const;

  const PDFValue* cid_font_dict() const { return cid_font_.get(); }
  const PDFValue* font_dict() const { return dict_.get(); }

  // Type3（字形由 /CharProcs 内容流描述，而非嵌入字体程序）。
  bool is_type3() const { return type3_; }
  const float* type3_matrix() const { return t3_matrix_; }
  std::string type3_glyph_name(uint32_t code) const;
  const PDFValue* type3_charproc(const std::string& glyph_name) const;

 private:
  void parse_w(const PDFValue& w);

  int objnum_ = 0;
  std::shared_ptr<const PDFValue> dict_;
  std::shared_ptr<const PDFValue> cid_font_;
  bool composite_ = false;
  bool vertical_ = false;
  std::string base_font_;
  int first_char_ = 0;
  std::vector<double> widths_;
  double missing_width_ = 0;
  double default_width_ = 1000;
  std::map<uint32_t, double> cid_widths_;
  PDFCMap to_unicode_;
  PDFCMap encoding_cmap_;
  bool has_to_unicode_ = false;
  bool has_encoding_cmap_ = false;
  bool cid_ordering_ucs2_ = false;
  bool predefined_unicode_cmap_ = false;  // UniGB/UniJIS/UniCNS/UniKS 的 UCS2/UTF16 预定义 CMap
  bool predefined_utf16_ = false;         // UTF16 变体（可含代理对）
  bool type3_ = false;
  float t3_matrix_[6] = {0.001f, 0.f, 0.f, 0.001f, 0.f, 0.f};
  std::map<std::string, PDFValue> type3_charprocs_;
  std::map<int, std::string> type3_encoding_;  // 码 → 字形名（/Encoding /Differences）
};

// Type3 字形轮廓：解释该码的 /CharProcs 内容流并用 /FontMatrix 映射到文本空间 em 单位。
bool pdf_type3_outline(PDFResolver& resolver, const PDFFont& font, uint32_t code,
                       PDFPathCommand& out);

}  // namespace pdfdoc

#endif  // PDF_FONT_H
