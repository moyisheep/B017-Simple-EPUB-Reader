// ============================================================
// FontObfuscation.h —— EPUB 字体混淆（obfuscation）XOR 解密中性算法
//
// 两种 OPF/encryption.xml 声明的字体混淆（非加密 DRM，密钥来自书籍唯一标识）：
//   IDPF  : http://www.idpf.org/2008/embedding
//           前 1040 字节与密钥逐字节 XOR；密钥字节按倒序循环取用。
//   Adobe : http://ns.adobe.com/pdf/enc#RC（adobe.com/2002）
//           前 1024 字节与密钥逐字节 XOR；密钥字节按正序循环取用。
//
// XOR 对称：同一算法/密钥重复调用即还原。本模块纯算法、无平台依赖，供
// EPUBBook 加载链与单测共用。密钥形态（ASCII 直用 / 去 urn:uuid:/连字符 /
// hex 解码字节）由调用方按字体魔数自选，不在本模块内决策。
// ============================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace obf {

inline constexpr size_t IDPF_BYTES = 1040;
inline constexpr size_t ADOBE_BYTES = 1024;

// 在 data 前 N 字节上原地 XOR（解密/加密同构）。key 为空或 data 为空时原样返回。
inline void deobfuscate(std::vector<uint8_t>& data, const std::string& key, bool idpf) {
    if (key.empty() || data.empty()) return;
    const size_t N = idpf ? IDPF_BYTES : ADOBE_BYTES;
    const size_t n = (N < data.size()) ? N : data.size();
    const size_t klen = key.size();
    for (size_t i = 0; i < n; ++i) {
        const size_t ki = idpf ? (klen - 1 - (i % klen)) : (i % klen);
        data[i] ^= static_cast<uint8_t>(key[ki]);
    }
}

// sfnt 表目录合理性：只验 4 字节魔数时，两个候选密钥若尾部相同（去 urn:uuid: /
// 连字符得到的形态）会同时通过，错密钥会把 1040 字节里的后续内容解成乱码。
inline bool plausible_sfnt(const std::vector<uint8_t>& d) {
    if (d.size() < 12) return false;
    const unsigned nt = (unsigned(d[4]) << 8) | d[5];
    if (nt == 0 || nt > 512) return false;
    if (12ull + 16ull * nt > d.size()) return false;
    for (unsigned i = 0; i < nt; ++i) {
        const size_t r = 12 + size_t(i) * 16;
        for (int k = 0; k < 4; ++k) {
            const unsigned char c = d[r + k];
            if (c < 0x20 || c > 0x7E) return false;
        }
        const uint32_t off = (uint32_t(d[r + 8]) << 24) | (uint32_t(d[r + 9]) << 16) |
                             (uint32_t(d[r + 10]) << 8) | uint32_t(d[r + 11]);
        const uint32_t len = (uint32_t(d[r + 12]) << 24) | (uint32_t(d[r + 13]) << 16) |
                             (uint32_t(d[r + 14]) << 8) | uint32_t(d[r + 15]);
        if (off > d.size() || len > d.size() - off) return false;
    }
    return true;
}

// 字体魔数识别：OTTO / TrueType(0x00010000) / true / ttc / wOFF / wOF2。
inline bool looks_font(const std::vector<uint8_t>& d) {
    if (d.size() < 4) return false;
    const bool sfnt = (d[0] == 'O' && d[1] == 'T' && d[2] == 'T' && d[3] == 'O')
        || (d[0] == 0 && d[1] == 1 && d[2] == 0 && d[3] == 0)
        || (d[0] == 't' && d[1] == 'r' && d[2] == 'u' && d[3] == 'e');
    if (sfnt) return plausible_sfnt(d);
    return (d[0] == 't' && d[1] == 't' && d[2] == 'c' && d[3] == 'f')
        || (d[0] == 'w' && d[1] == 'O' && d[2] == 'F' && d[3] == 'F')
        || (d[0] == 'w' && d[1] == 'O' && d[2] == 'F' && d[3] == '2');
}

} // namespace obf
