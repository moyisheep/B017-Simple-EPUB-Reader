#ifndef PDF_DOCUMENT_H
#define PDF_DOCUMENT_H

// PDFDocument.h —— pdfdoc 库唯一公有头（宿主 PDFBook 只 include 本文件）。
//
// 本库是"可独立抽出"的解析库（方案 §4.1）：内部不得依赖 Book/Platform/mem/render/App；
// 字节源由宿主实现 PDFSource 传入；可调项（缓存上限、图像上限、口令、页数上限）
// 全部经 PDFOptions 传入，不读环境变量、不用全局单例。

#include <cstddef>
#include <cstdint>
#include <string>

namespace pdfdoc {

// 最小字节源：宿主把 bookutil::RandomAccessFile 之类包一层即可；库内不读文件。
class PDFSource {
 public:
  virtual ~PDFSource() = default;
  virtual uint64_t size() const = 0;
  virtual bool read_at(uint64_t offset, void* out, size_t n) const = 0;
};

struct PDFOptions {
  std::string password;                            // 空 = 尝试空口令（M5 加密）
  size_t object_cache_bytes = 32u << 20;           // 库内 LRU 上限（0 = 不缓存）
  size_t display_list_cache_bytes = 32u << 20;
  size_t image_cache_bytes = 32u << 20;
  size_t max_image_pixels = 80ull * 1024 * 1024;   // 宿主可填 ImageBudget 的同值
  int    max_pages = 20000;
  size_t max_stream_bytes = 256ull << 20;          // 单流解压输出上限
  size_t max_stream_ratio = 200;                   // 解压比上限
};

enum class PDFStatus : int {
  Ok = 0, Io, BadHeader, BadXref, NoCatalog, NoPages, BadObject,
  UnsupportedFilter, UnsupportedFeature, Encrypted, PasswordRequired,
  Limit, Truncated
};

}  // namespace pdfdoc

#endif  // PDF_DOCUMENT_H
