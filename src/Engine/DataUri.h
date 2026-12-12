#pragma once
// DataUri.h —— base64 / data URI 工具（从 MathLayout.h 提取，打破 Render→Engine 循环依赖）。
// HeadlessRenderer 等需要解码 data URI 但不依赖完整 MathLayout 的模块包含本头。

#include <cstdint>
#include <string>
#include <vector>

namespace srmath {

// base64 解码（忽略空白；非法字符跳过）；返回解码字节。供图片通道解析 data: URI。
std::vector<std::uint8_t> b64_decode(const std::string& in);

// 若 url 形如 data:<mediatype>;base64,<payload>，解码 payload 写入 out 并返回 true；
// 非 data: URI 或解析失败返回 false（out 保持空）。
bool decode_data_uri(const std::string& url, std::vector<std::uint8_t>& out);

} // namespace srmath
