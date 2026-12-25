#include "PDFCrypt.h"

#include <algorithm>
#include <cstring>

namespace pdfdoc {

namespace {

// ---------------- MD5 ----------------

struct Md5Ctx {
    uint32_t a = 0x67452301u, b = 0xefcdab89u, c = 0x98badcfeu, d = 0x10325476u;
    uint64_t total = 0;
    uint8_t buf[64];
    std::size_t used = 0;
};

uint32_t rotl32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void md5_block(Md5Ctx& s, const uint8_t* p) {
    static const uint32_t k[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u,
        0xfd469501u, 0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u,
        0xa679438eu, 0x49b40821u, 0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du,
        0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u, 0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u,
        0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u, 0x289b7ec6u, 0xeaa127fau,
        0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u, 0xf4292244u,
        0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu,
        0xeb86d391u};
    uint32_t m[16];
    for (int i = 0; i < 16; ++i) {
        m[i] = static_cast<uint32_t>(p[i * 4]) | (static_cast<uint32_t>(p[i * 4 + 1]) << 8) |
               (static_cast<uint32_t>(p[i * 4 + 2]) << 16) | (static_cast<uint32_t>(p[i * 4 + 3]) << 24);
    }
    uint32_t a = s.a, b = s.b, c = s.c, d = s.d;
    static const int shifts[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    for (int i = 0; i < 64; ++i) {
        uint32_t f;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) % 16;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) % 16;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) % 16;
        }
        const uint32_t tmp = d;
        d = c;
        c = b;
        const int sh = shifts[i];
        b = b + rotl32(a + f + k[i] + m[g], sh);
        a = tmp;
    }
    s.a += a;
    s.b += b;
    s.c += c;
    s.d += d;
}

void md5_update(Md5Ctx& s, const uint8_t* data, std::size_t n) {
    s.total += n;
    while (n > 0) {
        const std::size_t take = std::min<std::size_t>(64 - s.used, n);
        std::memcpy(s.buf + s.used, data, take);
        s.used += take;
        data += take;
        n -= take;
        if (s.used == 64) {
            md5_block(s, s.buf);
            s.used = 0;
        }
    }
}

void md5_final(Md5Ctx& s, uint8_t out[16]) {
    const uint64_t bits = s.total * 8;
    const uint8_t one = 0x80;
    md5_update(s, &one, 1);
    const uint8_t zero = 0;
    while (s.used != 56) md5_update(s, &zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(bits >> (8 * i));
    md5_update(s, len, 8);
    for (int i = 0; i < 4; ++i) {
        out[i] = static_cast<uint8_t>(s.a >> (8 * i));
        out[4 + i] = static_cast<uint8_t>(s.b >> (8 * i));
        out[8 + i] = static_cast<uint8_t>(s.c >> (8 * i));
        out[12 + i] = static_cast<uint8_t>(s.d >> (8 * i));
    }
}

// ---------------- SHA-256 / SHA-512 共用 ----------------

const uint32_t kSha256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

struct Sha256Ctx {
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu,
                     0x1f83d9abu, 0x5be0cd19u};
    uint64_t total = 0;
    uint8_t buf[64];
    std::size_t used = 0;
};

void sha256_block(Sha256Ctx& s, const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(p[i * 4]) << 24) | (static_cast<uint32_t>(p[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(p[i * 4 + 2]) << 8) | static_cast<uint32_t>(p[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s.h[0], b = s.h[1], c = s.h[2], d = s.h[3], e = s.h[4], f = s.h[5], g = s.h[6],
             h = s.h[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t ch = (e & f) ^ (~e & g);
        const uint32_t t1 = h + S1 + ch + kSha256[i] + w[i];
        const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s.h[0] += a;
    s.h[1] += b;
    s.h[2] += c;
    s.h[3] += d;
    s.h[4] += e;
    s.h[5] += f;
    s.h[6] += g;
    s.h[7] += h;
}

void sha256_update(Sha256Ctx& s, const uint8_t* data, std::size_t n) {
    s.total += n;
    while (n > 0) {
        const std::size_t take = std::min<std::size_t>(64 - s.used, n);
        std::memcpy(s.buf + s.used, data, take);
        s.used += take;
        data += take;
        n -= take;
        if (s.used == 64) {
            sha256_block(s, s.buf);
            s.used = 0;
        }
    }
}

void sha256_digest(Sha256Ctx s, uint8_t out[32]) {
    const uint64_t bits = s.total * 8;
    const uint8_t one = 0x80;
    sha256_update(s, &one, 1);
    const uint8_t zero = 0;
    while (s.used != 56) sha256_update(s, &zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    sha256_update(s, len, 8);
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<uint8_t>(s.h[i] >> (24 - 8 * j));
    }
}

const uint64_t kSha512[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
    0x3956c25bf348b538ull, 0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
    0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
    0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
    0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
    0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull, 0x06ca6351e003826full, 0x142929670a0e6e70ull,
    0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
    0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
    0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
    0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
    0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
    0xca273eceea26619cull, 0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
    0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
    0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull};

struct Sha512Ctx {
    uint64_t h[8] = {0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull,
                     0xa54ff53a5f1d36f1ull, 0x510e527fade682d1ull, 0x9b05688c2b3e6c1full,
                     0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull};
    uint64_t total = 0;
    uint8_t buf[128];
    std::size_t used = 0;
};

uint64_t rotr64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

void sha512_block(Sha512Ctx& s, const uint8_t* p) {
    uint64_t w[80];
    for (int i = 0; i < 16; ++i) {
        uint64_t v = 0;
        for (int j = 0; j < 8; ++j) v = (v << 8) | p[i * 8 + j];
        w[i] = v;
    }
    for (int i = 16; i < 80; ++i) {
        const uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        const uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = s.h[0], b = s.h[1], c = s.h[2], d = s.h[3], e = s.h[4], f = s.h[5], g = s.h[6],
             h = s.h[7];
    for (int i = 0; i < 80; ++i) {
        const uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        const uint64_t ch = (e & f) ^ (~e & g);
        const uint64_t t1 = h + S1 + ch + kSha512[i] + w[i];
        const uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint64_t t2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s.h[0] += a;
    s.h[1] += b;
    s.h[2] += c;
    s.h[3] += d;
    s.h[4] += e;
    s.h[5] += f;
    s.h[6] += g;
    s.h[7] += h;
}

void sha512_update(Sha512Ctx& s, const uint8_t* data, std::size_t n) {
    s.total += n;
    while (n > 0) {
        const std::size_t take = std::min<std::size_t>(128 - s.used, n);
        std::memcpy(s.buf + s.used, data, take);
        s.used += take;
        data += take;
        n -= take;
        if (s.used == 128) {
            sha512_block(s, s.buf);
            s.used = 0;
        }
    }
}

void sha512_digest(Sha512Ctx s, uint8_t* out, std::size_t out_len) {
    const uint64_t bits = s.total * 8;
    const uint8_t one = 0x80;
    sha512_update(s, &one, 1);
    const uint8_t zero = 0;
    while (s.used != 112) sha512_update(s, &zero, 1);
    uint8_t len[16] = {};
    for (int i = 0; i < 8; ++i) len[8 + i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    sha512_update(s, len, 16);
    uint8_t full[64];
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j) full[i * 8 + j] = static_cast<uint8_t>(s.h[i] >> (56 - 8 * j));
    std::memcpy(out, full, out_len);
}

// ---------------- AES ----------------

const uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

const uint8_t kInvSbox[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d};

uint8_t xtime(uint8_t x) { return static_cast<uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return r;
}

struct AesKey {
    uint8_t rk[240];
    int nr = 10;
    int nk = 4;
};

void aes_expand(const uint8_t* key, std::size_t keylen, AesKey& k) {
    k.nk = static_cast<int>(keylen / 4);
    k.nr = k.nk + 6;
    std::memcpy(k.rk, key, keylen);
    const int total = 4 * (k.nr + 1);
    uint8_t rcon = 1;
    for (int i = k.nk; i < total; ++i) {
        uint8_t t[4];
        std::memcpy(t, k.rk + (i - 1) * 4, 4);
        if (i % k.nk == 0) {
            const uint8_t tmp = t[0];
            t[0] = kSbox[t[1]] ^ rcon;
            t[1] = kSbox[t[2]];
            t[2] = kSbox[t[3]];
            t[3] = kSbox[tmp];
            rcon = xtime(rcon);
        } else if (k.nk > 6 && i % k.nk == 4) {
            t[0] = kSbox[t[0]];
            t[1] = kSbox[t[1]];
            t[2] = kSbox[t[2]];
            t[3] = kSbox[t[3]];
        }
        for (int j = 0; j < 4; ++j) k.rk[i * 4 + j] = k.rk[(i - k.nk) * 4 + j] ^ t[j];
    }
}

void add_round_key(uint8_t st[16], const uint8_t* rk) {
    for (int i = 0; i < 16; ++i) st[i] ^= rk[i];
}

void aes_encrypt_core(const AesKey& k, const uint8_t in[16], uint8_t out[16]) {
    uint8_t st[16];
    std::memcpy(st, in, 16);
    add_round_key(st, k.rk);
    for (int r = 1; r <= k.nr; ++r) {
        for (int i = 0; i < 16; ++i) st[i] = kSbox[st[i]];
        // ShiftRows（列主序：st[4*c + r]）
        uint8_t t[16];
        for (int c = 0; c < 4; ++c)
            for (int r2 = 0; r2 < 4; ++r2) t[c * 4 + r2] = st[((c + r2) % 4) * 4 + r2];
        std::memcpy(st, t, 16);
        if (r != k.nr) {
            for (int c = 0; c < 4; ++c) {
                const uint8_t a0 = st[c * 4], a1 = st[c * 4 + 1], a2 = st[c * 4 + 2],
                              a3 = st[c * 4 + 3];
                st[c * 4] = gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3;
                st[c * 4 + 1] = a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3;
                st[c * 4 + 2] = a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3);
                st[c * 4 + 3] = gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2);
            }
        }
        add_round_key(st, k.rk + r * 16);
    }
    std::memcpy(out, st, 16);
}

void aes_decrypt_core(const AesKey& k, const uint8_t in[16], uint8_t out[16]) {
    uint8_t st[16];
    std::memcpy(st, in, 16);
    add_round_key(st, k.rk + k.nr * 16);
    for (int r = k.nr - 1; r >= 0; --r) {
        // InvShiftRows
        uint8_t t[16];
        for (int c = 0; c < 4; ++c)
            for (int r2 = 0; r2 < 4; ++r2) t[((c + r2) % 4) * 4 + r2] = st[c * 4 + r2];
        std::memcpy(st, t, 16);
        for (int i = 0; i < 16; ++i) st[i] = kInvSbox[st[i]];
        add_round_key(st, k.rk + r * 16);
        if (r != 0) {
            for (int c = 0; c < 4; ++c) {
                const uint8_t a0 = st[c * 4], a1 = st[c * 4 + 1], a2 = st[c * 4 + 2],
                              a3 = st[c * 4 + 3];
                st[c * 4] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
                st[c * 4 + 1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
                st[c * 4 + 2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
                st[c * 4 + 3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
            }
        }
    }
    std::memcpy(out, st, 16);
}

}  // namespace

void pdf_md5(const uint8_t* data, std::size_t n, uint8_t out[16]) {
    Md5Ctx s;
    md5_update(s, data, n);
    md5_final(s, out);
}

void pdf_sha256(const uint8_t* data, std::size_t n, uint8_t out[32]) {
    Sha256Ctx s;
    sha256_update(s, data, n);
    sha256_digest(s, out);
}

void pdf_sha384(const uint8_t* data, std::size_t n, uint8_t out[48]) {
    Sha512Ctx s;
    s.h[0] = 0xcbbb9d5dc1059ed8ull;
    s.h[1] = 0x629a292a367cd507ull;
    s.h[2] = 0x9159015a3070dd17ull;
    s.h[3] = 0x152fecd8f70e5939ull;
    s.h[4] = 0x67332667ffc00b31ull;
    s.h[5] = 0x8eb44a8768581511ull;
    s.h[6] = 0xdb0c2e0d64f98fa7ull;
    s.h[7] = 0x47b5481dbefa4fa4ull;
    sha512_update(s, data, n);
    sha512_digest(s, out, 48);
}

void pdf_sha512(const uint8_t* data, std::size_t n, uint8_t out[64]) {
    Sha512Ctx s;
    sha512_update(s, data, n);
    sha512_digest(s, out, 64);
}

void pdf_rc4(const uint8_t* key, std::size_t keylen, const uint8_t* in, std::size_t n, uint8_t* out) {
    if (keylen == 0) {
        std::memcpy(out, in, n);
        return;
    }
    uint8_t s[256];
    for (int i = 0; i < 256; ++i) s[i] = static_cast<uint8_t>(i);
    uint32_t j = 0;
    for (uint32_t i = 0; i < 256; ++i) {
        j = (j + s[i] + key[i % keylen]) & 0xFF;
        std::swap(s[i], s[j]);
    }
    uint32_t a = 0, b = 0;
    for (std::size_t k = 0; k < n; ++k) {
        a = (a + 1) & 0xFF;
        b = (b + s[a]) & 0xFF;
        std::swap(s[a], s[b]);
        out[k] = in[k] ^ s[(s[a] + s[b]) & 0xFF];
    }
}

void pdf_aes_encrypt_block(const uint8_t* key, std::size_t keylen, const uint8_t in[16], uint8_t out[16]) {
    AesKey k;
    aes_expand(key, keylen, k);
    aes_encrypt_core(k, in, out);
}

void pdf_aes_decrypt_block(const uint8_t* key, std::size_t keylen, const uint8_t in[16], uint8_t out[16]) {
    AesKey k;
    aes_expand(key, keylen, k);
    aes_decrypt_core(k, in, out);
}

bool pdf_aes_cbc_decrypt(const uint8_t* key, std::size_t keylen, const uint8_t iv[16],
                         const uint8_t* in, std::size_t in_len, std::vector<uint8_t>& out,
                         bool unpad) {
    if (keylen != 16 && keylen != 24 && keylen != 32) return false;
    if (in_len == 0 || (in_len % 16) != 0) return false;
    AesKey k;
    aes_expand(key, keylen, k);
    out.resize(in_len);
    uint8_t prev[16];
    std::memcpy(prev, iv, 16);
    for (std::size_t off = 0; off < in_len; off += 16) {
        uint8_t blk[16];
        aes_decrypt_core(k, in + off, blk);
        for (int i = 0; i < 16; ++i) out[off + i] = blk[i] ^ prev[i];
        std::memcpy(prev, in + off, 16);
    }
    if (unpad) {
        const uint8_t pad = out.back();
        if (pad == 0 || pad > 16 || pad > out.size()) {
            out.clear();
            return false;
        }
        // 完整校验：末尾 pad 个字节必须都等于 pad（只查最后一个字节会让坏密文被当成明文）。
        for (std::size_t i = out.size() - pad; i < out.size(); ++i) {
            if (out[i] != pad) {
                out.clear();
                return false;
            }
        }
        out.resize(out.size() - pad);
    }
    return true;
}

bool pdf_aes_cbc_encrypt(const uint8_t* key, std::size_t keylen, const uint8_t iv[16],
                         const uint8_t* in, std::size_t in_len, bool pad, std::vector<uint8_t>& out) {
    if (keylen != 16 && keylen != 24 && keylen != 32) return false;
    AesKey k;
    aes_expand(key, keylen, k);
    out.clear();
    out.reserve(in_len + 16);
    uint8_t prev[16];
    std::memcpy(prev, iv, 16);
    std::vector<uint8_t> data(in, in + in_len);
    if (pad) {
        const uint8_t p = static_cast<uint8_t>(16 - (in_len % 16));
        data.insert(data.end(), p, p);
    } else if (in_len % 16 != 0) {
        return false;
    }
    for (std::size_t off = 0; off < data.size(); off += 16) {
        uint8_t x[16], blk[16];
        for (int i = 0; i < 16; ++i) x[i] = data[off + i] ^ prev[i];
        aes_encrypt_core(k, x, blk);
        out.insert(out.end(), blk, blk + 16);
        std::memcpy(prev, blk, 16);
    }
    return true;
}

void pdf_secure_zero(void* p, std::size_t n) {
    volatile uint8_t* v = static_cast<volatile uint8_t*>(p);
    for (std::size_t i = 0; i < n; ++i) v[i] = 0;
}

}  // namespace pdfdoc
