#ifndef PDF_RESOLVER_H
#define PDF_RESOLVER_H

// PDFResolver.h —— 对象解析器：对象号 → PDFValue（按需读、库内 LRU、对象流成员）。
//
// 读策略（方案 §5.1）：按 xref 偏移读入一个"窗口"（512 B 起，不够就翻倍到 1 MB）；
// 对象字典解析完即停，stream 数据只记 (offset,len) 不读。坏 /Length 走 endstream 扫描。
// 所有访问都在本对象锁之外做解析（解析是幂等的），只有统计与对象流单槽快照在锁内。

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "PDFCache.h"
#include "PDFDocument.h"
#include "PDFFilter.h"
#include "PDFObject.h"
#include "PDFXref.h"

namespace pdfdoc {

class PDFObjectStream;

class PDFSecurityHandler;

class PDFResolver {
 public:
  PDFResolver(std::shared_ptr<const PDFSource> src, PDFXref xref, std::size_t cache_bytes);

  // 取对象（0 基对象号；无效返回 nullptr）。
  std::shared_ptr<const PDFValue> get(int objnum);

  // 解引用：若是 Ref 则 get；否则原样返回（非 Ref 时返回的 shared_ptr 与入参无关，
  // 调用方需保证入参 PDFValue 的生命周期不短于返回值的使用期）。
  std::shared_ptr<const PDFValue> deref(const PDFValue* v);

  // 按流字典的 /Filter /DecodeParms 解码（支持间接引用）。
  bool decode_stream(const PDFValue& stream, std::vector<uint8_t>& out,
                     std::string* stopped_at, std::string* err);

  bool read_range(uint64_t off, std::size_t len, std::vector<uint8_t>& out);

  // 加密：设置安全处理器后，解析到的对象的字符串与流数据按对象号解密。
  // encrypt_objnum 为 /Encrypt 字典对象号（其自身内容不加密）。
  void set_security(std::shared_ptr<PDFSecurityHandler> sec, int encrypt_objnum) {
    sec_ = std::move(sec);
    encrypt_objnum_ = encrypt_objnum;
  }

  struct Stats {
    uint64_t reads = 0;
    uint64_t read_bytes = 0;
    uint64_t objects_parsed = 0;
    uint64_t streams_decoded = 0;
  };
  Stats stats() const;

  const PDFXref& xref() const { return xref_; }
  const PDFSource& source() const { return *src_; }

 private:
  std::shared_ptr<const PDFValue> parse_at(uint64_t offset);
  std::shared_ptr<const PDFValue> parse_objstm_member(int container, int index);
  bool load_objstm(int container, std::shared_ptr<const std::vector<uint8_t>>& data,
                   std::shared_ptr<const PDFObjectStream>& table, int& first);

  std::shared_ptr<const PDFSource> src_;
  PDFXref xref_;
  PDFCache<int, std::shared_ptr<const PDFValue>> cache_;
  std::shared_ptr<PDFSecurityHandler> sec_;
  int encrypt_objnum_ = 0;
  PDFFilterLimits limits_;
  mutable std::mutex mtx_;
  Stats stats_;
  int last_objstm_num_ = -1;
  std::shared_ptr<const std::vector<uint8_t>> last_objstm_data_;
  std::shared_ptr<const PDFObjectStream> last_objstm_table_;  // 已解析的对象流表（避免每成员重解析）
  int last_objstm_first_ = 0;
};

}  // namespace pdfdoc

#endif  // PDF_RESOLVER_H
