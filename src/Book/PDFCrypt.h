#ifndef PDF_CRYPT_H
#define PDF_CRYPT_H

// PDFCrypt.h —— 加密原语（ISO 32000-1 §7.6 所需的全部底层算法，自带实现，无新依赖）：
//   * MD5 / SHA-256 / SHA-384 / SHA-512（FIPS 180-4）
//   * RC4（对称流密码，密钥 1..256 字节）
//   * AES-128/192/256 单块与 CBC（NIST FIPS 197 / SP 800-38A）
// 只关心字节流，不涉及 PDF 语义（那条在 PDFSecurityHandler）。

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pdfdoc {

void pdf_md5(const uint8_t* data, std::size_t n, uint8_t out[16]);
void pdf_sha256(const uint8_t* data, std::size_t n, uint8_t out[32]);
void pdf_sha384(const uint8_t* data, std::size_t n, uint8_t out[48]);
void pdf_sha512(const uint8_t* data, std::size_t n, uint8_t out[64]);

void pdf_rc4(const uint8_t* key, std::size_t keylen, const uint8_t* in, std::size_t n, uint8_t* out);

// AES 单块（16 字节）；keylen ∈ {16, 24, 32}。
void pdf_aes_encrypt_block(const uint8_t* key, std::size_t keylen, const uint8_t in[16], uint8_t out[16]);
void pdf_aes_decrypt_block(const uint8_t* key, std::size_t keylen, const uint8_t in[16], uint8_t out[16]);

// CBC 整段（in_len 必须是 16 的倍数）。解密时去掉 PKCS#7 填充；pad=false 保留原始块。
bool pdf_aes_cbc_decrypt(const uint8_t* key, std::size_t keylen, const uint8_t iv[16],
                         const uint8_t* in, std::size_t in_len, std::vector<uint8_t>& out,
                         bool unpad);
bool pdf_aes_cbc_encrypt(const uint8_t* key, std::size_t keylen, const uint8_t iv[16],
                         const uint8_t* in, std::size_t in_len, bool pad, std::vector<uint8_t>& out);

// 安全清零（编译期无法优化掉的 volatile 写）：用于口令/密钥等敏感缓冲。
void pdf_secure_zero(void* p, std::size_t n);

}  // namespace pdfdoc

#endif  // PDF_CRYPT_H
