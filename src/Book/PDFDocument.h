#ifndef PDF_DOCUMENT_H
#define PDF_DOCUMENT_H

// PDFDocument.h —— pdfdoc 库唯一公有头（宿主 PDFBook 只 include 本文件）。
//
// 本库是"可独立抽出"的解析库（方案 §4.1）：内部不得依赖 Book/Platform/mem/render/App；
// 字节源由宿主实现 PDFSource 传入；可调项（缓存上限、图像上限、口令、页数上限）
// 全部经 PDFOptions 传入，不读环境变量、不用全局单例。

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pdfdoc {

struct PDFDisplayList;
struct PDFTextLineInternal;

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

struct PDFPageSize {
  double width_pt = 0.0;
  double height_pt = 0.0;
  int rotate = 0;
};

struct PDFTextWord {
  float x = 0, y = 0, w = 0, h = 0;   // 归一化 [0,1]，左上原点
  std::string text;
};

struct PDFTextLine {
  float x = 0, y = 0, w = 0, h = 0;   // 归一化 [0,1]，左上原点
  std::string text;
  std::vector<PDFTextWord> words;
};

struct PDFOutlineItem {
  std::string title;
  int depth = 0;
  int page = -1;
};

struct PDFStats {
  uint64_t reads = 0;
  uint64_t read_bytes = 0;
  uint64_t objects_parsed = 0;
  uint64_t streams_decoded = 0;
  uint64_t content_interprets = 0;
  uint64_t image_decodes = 0;
  uint64_t page_errors = 0;
  uint64_t unsupported_ops = 0;  // 解释时遇到的不支持算子/超预算项累计
  uint64_t text_extracts = 0;    // 实际做文本抽取的次数（缓存命中不计）
};

// 页面上的链接（/Annots 里 /Subtype /Link）：外部 URI 或页内跳转。
struct PDFLink {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // 页面坐标（未旋转）
  std::string uri;                        // 外部链接；空表示页内跳转
  int target_page = -1;                   // 0 基目标页；-1 表示未解析或外部链接
};

class PDFDocument {
 public:
  ~PDFDocument();

  // 打开：只读文件尾 + xref + Catalog + 页树根（不遍历页面、不读内容流）。
  // 失败返回空指针并把原因放进 error_detail（如有）；status() 给出分类。
  static std::shared_ptr<PDFDocument> open(std::shared_ptr<PDFSource> src,
                                           const PDFOptions& opt = {},
                                           std::string* error_detail = nullptr);

  PDFStatus status() const;

  int page_count() const;
  PDFPageSize page_size(int page) const;
  std::vector<PDFOutlineItem> outline() const;
  std::string title() const;
  std::string author() const;
  std::string format_version() const;
  bool encrypted() const;
  bool repaired() const;   // 打开时走过修复扫描（坏 xref / 截断文件）
  PDFStats stats() const;

  // 页面层（惰性、库内缓存、线程安全只读）
  std::shared_ptr<const PDFDisplayList> display_list(int page) const;
  std::string page_text(int page) const;   // UTF-8 text, lines separated by LF
  bool page_text_lines(int page, std::vector<PDFTextLine>& out) const;
  // 页面链接（/Annots 中 /Subtype /Link）：URI、页内 /Dest 或 /GoTo 动作；上限 256 个。
  std::vector<PDFLink> page_links(int page) const;

  // 渲染：把页面（或页面上的一个横向 band）光栅化为 RGBA8（不透明，白底）。
  // out_w/out_h 为整页像素尺寸；band_top/band_h 为要输出的行区间。
  bool render_band(int page, int out_w, int out_h, int band_top, int band_h,
                   std::vector<uint8_t>& rgba8) const;

 private:
  struct Impl;
  explicit PDFDocument(std::unique_ptr<Impl> impl);
  // 已抽取且按行归并的文本（带缓存，page_text / page_text_lines 共享）。
  std::shared_ptr<const std::vector<PDFTextLineInternal>> text_lines(int page) const;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pdfdoc

#endif  // PDF_DOCUMENT_H
