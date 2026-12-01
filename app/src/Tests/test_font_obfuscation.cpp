// A5-4：EPUB 字体混淆 XOR 解密回归（IDPF 1040B / Adobe 1024B）
//   1) 两算法 round-trip：明文 → 混淆 → 解密，逐字节还原（哈希/逐字节比对）
//   2) 仅前 N 字节参与 XOR，N 之后原样保留
//   3) 空密钥 / 空数据不改动；魔数识别口径与加载链一致
#include "../Book/FontObfuscation.h"

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

// 确定性伪随机填充（避免依赖随机源，结果可复现）
static std::vector<uint8_t> make_plain(size_t n) {
    std::vector<uint8_t> d(n);
    for (size_t i = 0; i < n; ++i) d[i] = static_cast<uint8_t>((i * 31u + 7u) & 0xFFu);
    d[0] = 'w'; d[1] = 'O'; d[2] = 'F'; d[3] = '2';   // wOF2 魔数
    return d;
}

static bool same(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

int main() {
    // 1) IDPF round-trip（ASCII 标识密钥，倒序循环）
    {
        const std::string key = "urn:uuid:6fa459ea-8ed6-11e1-adc4-00221916862c";
        auto plain = make_plain(2000);
        auto obf = plain;
        obf::deobfuscate(obf, key, true);                 // XOR 对称：调用即混淆
        CHECK(!same(obf, plain));
        CHECK(!obf::looks_font(obf));                     // 魔数已被打乱
        obf::deobfuscate(obf, key, true);                 // 解密还原
        CHECK(same(obf, plain));
        CHECK(obf::looks_font(obf));
    }

    // 2) Adobe round-trip（hex 解码后的 uuid 字节密钥，正序循环）
    {
        const std::string uuidHex = "6fa459ea8ed611e1adc400221916862c";
        std::string key;
        for (size_t i = 0; i + 1 < uuidHex.size(); i += 2) {
            auto hv = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                return -1;
            };
            key.push_back(static_cast<char>((hv(uuidHex[i]) << 4) | hv(uuidHex[i + 1])));
        }
        auto plain = make_plain(1800);
        auto obf = plain;
        obf::deobfuscate(obf, key, false);
        CHECK(!same(obf, plain));
        CHECK(!obf::looks_font(obf));
        obf::deobfuscate(obf, key, false);
        CHECK(same(obf, plain));
    }

    // 3) 仅前 N 字节参与：IDPF 1040 / Adobe 1024，之后原样
    {
        const std::string key = "some-publication-identifier";
        auto plain = make_plain(1400);
        auto idpf = plain;
        obf::deobfuscate(idpf, key, true);
        for (size_t i = obf::IDPF_BYTES; i < plain.size(); ++i) CHECK(idpf[i] == plain[i]);
        auto adobe = plain;
        obf::deobfuscate(adobe, key, false);
        for (size_t i = obf::ADOBE_BYTES; i < plain.size(); ++i) CHECK(adobe[i] == plain[i]);
    }

    // 4) 空密钥 / 空数据 no-op
    {
        auto d = make_plain(64);
        auto copy = d;
        obf::deobfuscate(d, "", true);
        CHECK(same(d, copy));
        std::vector<uint8_t> empty;
        obf::deobfuscate(empty, "k", false);
        CHECK(empty.empty());
    }

    if (g_fail == 0) std::printf("test_font_obfuscation: all passed\n");
    return g_fail ? 1 : 0;
}
