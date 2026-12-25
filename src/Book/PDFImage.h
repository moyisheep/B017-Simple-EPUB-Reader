#ifndef PDF_IMAGE_H
#define PDF_IMAGE_H

// PDFImage.h —— 图像 XObject 解码（M4）：DCT（stb_image）/ CCITT G4（djc::mmr_decode）/
// 未压缩·Flate 样本（经 PDFResolver::decode_stream）→ RGBA8。
//
// 色彩空间：DeviceGray / DeviceRGB / DeviceCMYK / Indexed / ICCBased(N)。
// /Decode 支持反相；/ImageMask 走 1-bit 模板（1 = 涂色）；/SMask 灰度 alpha 乘到 alpha。
// JPX / JBIG2 / Crypt 未实现：返回 false 并置 err = "unsupported:<filter>"，调用方画空白。

#include <cstdint>
#include <string>
#include <vector>

#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;
struct PDFOptions;

struct PDFImageData {
  int width = 0, height = 0;
  bool is_mask = false;
  std::vector<uint8_t> rgba;  // width*height*4，行 0 = 顶行，直通 alpha
};

bool pdf_decode_image(PDFResolver& resolver, const PDFValue& stream, const PDFOptions& opt,
                      PDFImageData& out, std::string* err);

// 内联图像（BI）入口：dict 为已归一的图像字典，raw 为 ID…EI 之间的原始字节。
bool pdf_decode_image_mem(const PDFValue& dict, const std::vector<uint8_t>& raw,
                          const PDFOptions& opt, PDFImageData& out, std::string* err);

}  // namespace pdfdoc

#endif  // PDF_IMAGE_H
