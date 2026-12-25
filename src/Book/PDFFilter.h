#ifndef PDF_FILTER_H
#define PDF_FILTER_H

// PDFFilter.h —— 流过滤器链（Flate / LZW / ASCIIHex / ASCII85 / RunLength + Predictor）。
//
// 解码入口 `pdf_decode_filters()` 接受"已解析过的"过滤名列表与 DecodeParms 字典指针：
//   * Filter 可以是单个 Name 或 Name 数组；DecodeParms 可以缺省、单个字典或数组 —— 这层展开
//     由调用方（PDFResolver）做完，本文件只按顺序逐个应用；
//   * DCT / CCITT / JPX / JBIG2 / Crypt 不在这里解码：本函数把它们留给上层（图像 / 加密），
//     遇到时原样保留剩余数据并返回 true 且 `stopped_at_image` 置位（PDFImage / M5 处理）。
//   * 每个阶段输出有 `max_out` 上限与解压比上限（默认 200:1，与 EPUB 同口径）。

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "PDFObject.h"
#include "PDFDocument.h"

namespace pdfdoc {

struct PDFFilterLimits {
  std::size_t max_out = 256ull << 20;
  std::size_t max_ratio = 200;
};

bool pdf_flate_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out,
                      const PDFFilterLimits& limits, std::string* err);
bool pdf_lzw_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out,
                    const PDFFilterLimits& limits, int early_change, std::string* err);
bool pdf_ascii_hex_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out, std::string* err);
bool pdf_ascii85_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out, std::string* err);
bool pdf_run_length_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out,
                           const PDFFilterLimits& limits, std::string* err);

// Predictor：1=无；2=TIFF；10..15=PNG。`parms` 为 null 时按缺省（无）。
bool pdf_apply_predictor(const PDFValue* parms, std::vector<uint8_t>& data, std::string* err);

// 返回 false 时 err 给出原因。若中途遇到非文本解码器（DCT/CCITT/JPX/JBIG2/Crypt），
// 停止并把 `stopped_at` 置为该名字（data 保留到该阶段为止），返回 true。
bool pdf_decode_filters(const std::vector<std::string>& filters,
                        const std::vector<const PDFValue*>& parms,
                        std::vector<uint8_t>& data,
                        const PDFFilterLimits& limits,
                        std::string* stopped_at,
                        std::string* err);

// 读流对象的原始字节（/Length 未知时按 endstream 扫描）。供 xref 流与解析器共用。
bool pdf_stream_raw_bytes(const PDFSource& src, const PDFValue& stream,
                          std::vector<uint8_t>& raw, std::string* err,
                          std::size_t max_bytes = 256ull << 20);

// 按流字典里的 /Filter 与 /DecodeParms（要求为直接对象）解码。
bool pdf_decode_stream_direct(const PDFSource& src, const PDFValue& stream,
                              const PDFFilterLimits& limits,
                              std::vector<uint8_t>& out, std::string* stopped_at, std::string* err);

}  // namespace pdfdoc

#endif  // PDF_FILTER_H
