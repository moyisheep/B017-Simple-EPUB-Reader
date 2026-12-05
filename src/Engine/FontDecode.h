// FontDecode.h — 内嵌字体容器解码（WOFF/WOFF2 → sfnt/TTF-OTF 字节）
//
// EPUB/MOBI 的包内字体常见 woff/woff2 容器；Skia/DWrite 不解析容器格式，
// 直接注册原始字节会被静默拒绝。此处用 FreeType 的 sfnt 接口完成解压与
// 表重建（freetype 自带 WOFF zlib / WOFF2 brotli 解码），产出标准 sfnt，
// 再交 add_private_font_memory 登记。非容器字体零拷贝跳过。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace srfont {

// 魔数检测：wOFF / wOF2。
bool is_container_font(const uint8_t* data, std::size_t size);

// 仅容器字体有效；成功时 out 为重建的 sfnt（表目录按 tag 升序、4 字节对齐、
// head.checkSumAdjustment 已重算）。失败返回 false 并写 error（可为 null）。
bool decode_container_font(const std::vector<uint8_t>& in,
                           std::vector<uint8_t>& out,
                           std::string* error = nullptr);

} // namespace srfont
