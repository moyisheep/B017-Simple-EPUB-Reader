#ifndef PDF_XREF_H
#define PDF_XREF_H

// PDFXref.h —— 交叉引用（经典 xref 表 / xref 流 / 混合 /Prev 链）与坏文件修复扫描。
//
// 合并口径（§2.2）：从文件尾 startxref 起，新→旧依次处理；**新条目优先**。
// 同一段的 /XRefStm（混合引用）流优先于经典表。`/Prev` 环与深度有上限（64）。

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "PDFDocument.h"
#include "PDFObject.h"

namespace pdfdoc {

struct PDFXrefEntry {
  enum class Kind : uint8_t { Free = 0, Offset = 1, InObjStm = 2 };
  Kind kind = Kind::Free;
  uint64_t offset = 0;   // Offset：对象头在文件中的字节偏移
  int gen = 0;           // Offset：代际号
  int container = 0;     // InObjStm：所在对象流对象号
  int index = 0;         // InObjStm：在对象流内的序号
};

class PDFXref {
 public:
  bool load(const PDFSource& src, std::string* err = nullptr);

  const PDFXrefEntry* find(int objnum) const;
  int size() const { return static_cast<int>(entries_.size()); }
  std::size_t entry_count() const { return count_; }
  const PDFValue* trailer(const std::string& key) const;
  const std::map<std::string, PDFValue>& trailer_dict() const { return trailer_; }
  bool repaired() const { return repaired_; }
  uint64_t startxref() const { return startxref_; }

 private:
  bool parse_section(const PDFSource& src, uint64_t offset, uint64_t* prev_out,
                     bool* has_prev_out, std::string* err);
  bool parse_classic(const PDFSource& src, uint64_t offset, uint64_t* prev_out,
                     bool* has_prev_out, std::string* err);
  bool parse_xref_stream(const PDFSource& src, uint64_t offset, bool overwrite,
                         uint64_t* prev_out, bool* has_prev_out, std::string* err);
  bool parse_xref_stream_data(const std::vector<uint8_t>& data, const PDFValue& dict,
                              bool overwrite, std::string* err);
  bool rebuild_by_scan(const PDFSource& src, std::string* err);

  void set_entry(int idx, const PDFXrefEntry& e, bool overwrite);
  void merge_trailer(const std::map<std::string, PDFValue>& t);

  std::vector<PDFXrefEntry> entries_;
  std::vector<uint8_t> present_;
  std::map<std::string, PDFValue> trailer_;
  std::size_t count_ = 0;
  bool repaired_ = false;
  uint64_t startxref_ = 0;
};

}  // namespace pdfdoc

#endif  // PDF_XREF_H
