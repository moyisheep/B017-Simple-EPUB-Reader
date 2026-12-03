// ============================================================
// test_utf.cpp —— plat::utf8_to_utf16 / utf16_to_utf8 正确性验证
// B7：不再依赖 Windows 系统 API 做参照；测试内自带一份独立的纯标准参照编码器
// （严格 UTF-8 校验 + UTF-16 代理对译码），双平台同口径对照。
// 构建：cmake 目标 test_utf（链接 platform）
// ============================================================
#include "../Platform/Platform.h"

#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

static int g_fail = 0;

void check(bool ok, const char* name, const std::string& detail = {})
{
    std::printf("[%s] %s%s\n", ok ? "OK  " : "FAIL", name,
                detail.empty() ? "" : ("  " + detail).c_str());
    if (!ok) ++g_fail;
}

namespace ref {

// 参照：UTF-8 严格解码为码点序列；非法序列（截断/超长/代理区/越界）返回空。
inline std::vector<char32_t> decode_u8(const std::string& s)
{
    std::vector<char32_t> out;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
    const size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        size_t len = 0;
        char32_t cp = 0;
        if (p[i] < 0x80) { len = 1; cp = p[i]; }
        else if ((p[i] & 0xE0) == 0xC0) { len = 2; cp = p[i] & 0x1F; }
        else if ((p[i] & 0xF0) == 0xE0) { len = 3; cp = p[i] & 0x0F; }
        else if ((p[i] & 0xF8) == 0xF0) { len = 4; cp = p[i] & 0x07; }
        else return {};
        if (i + len > n) return {};
        for (size_t k = 1; k < len; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) return {};
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        const bool overlong = (len == 2 && cp < 0x80) || (len == 3 && cp < 0x800)
                           || (len == 4 && cp < 0x10000);
        if (overlong || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return {};
        out.push_back(cp);
        i += len;
    }
    return out;
}

inline std::u16string u8_to_u16(const std::string& s)
{
    const auto cps = decode_u8(s);
    if (s.size() > 0 && cps.empty()) return {};
    std::u16string out;
    for (char32_t cp : cps) {
        if (cp < 0x10000) out.push_back(static_cast<char16_t>(cp));
        else {
            cp -= 0x10000;
            out.push_back(static_cast<char16_t>(0xD800 | (cp >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00 | (cp & 0x3FF)));
        }
    }
    return out;
}

inline void append_u8(std::string& out, char32_t cp)
{
    if (cp < 0x80) out.push_back(static_cast<char>(cp));
    else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

inline std::string u16_to_u8(const std::u16string& s)
{
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        char32_t cp;
        const char16_t u = s[i];
        if (u >= 0xD800 && u <= 0xDBFF) {
            // 高代理：必须紧跟有效低代理；尾部孤高 / 非配对 → 替换符
            if (i + 1 < s.size()) {
                const char16_t lo = s[i + 1];
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((char32_t(u) - 0xD800) << 10) + (char32_t(lo) - 0xDC00);
                    i += 2;
                    append_u8(out, cp);
                    continue;
                }
            }
            cp = 0xFFFD; ++i;
        } else if (u >= 0xDC00 && u <= 0xDFFF) { cp = 0xFFFD; ++i; }
        else { cp = u; ++i; }
        append_u8(out, cp);
    }
    return out;
}

} // namespace ref

// 十六进制摘要（差异定位用）
std::string hex(std::string_view s)
{
    static const char* d = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) { o += d[c >> 4]; o += d[c & 15]; o += ' '; }
    return o;
}

int main()
{
    // 1. ASCII
    {
        auto r = plat::utf8_to_utf16("abc XYZ 0189");
        check(r == ref::u8_to_u16("abc XYZ 0189"), "ascii utf8->16");
    }
    // 2. 中文路径（本项目高频）
    {
        const std::string s = "新建文件夹/物理学史.epub";
        auto r = plat::utf8_to_utf16(s);
        check(r == ref::u8_to_u16(s), "chinese path utf8->16");
        check(plat::utf16_to_utf8(r) == s, "chinese path roundtrip");
    }
    // 3. emoji 与生僻字（4 字节 / 代理对）
    {
        const std::string s = "📚读书 Tī̀ś 👨‍👩‍👧𠀀";
        auto r = plat::utf8_to_utf16(s);
        check(r == ref::u8_to_u16(s), "emoji/surrogate utf8->16");
        check(plat::utf16_to_utf8(r) == s, "emoji/surrogate roundtrip");
    }
    // 4. 非法 UTF-8：截断续字节 / 非法前导
    {
        std::string bad = "ab\xE4\xB8";               // 三字节被截断
        check(plat::utf8_to_utf16(bad).empty(), "truncated utf8 rejected");
        check(ref::u8_to_u16(bad).empty(), "  (ref agrees reject)");
        std::string bad2 = "x\xFFy";
        check(plat::utf8_to_utf16(bad2).empty(), "invalid lead rejected");
    }
    // 5. 超长编码（C0 80 = 冗余 U+0000）
    {
        std::string over = "\xC0\x80";
        check(plat::utf8_to_utf16(over).empty(), "overlong rejected");
        check(ref::u8_to_u16(over).empty(), "  (ref agrees reject)");
    }
    // 6. UTF-8 编码的代理区（ED A0 80 = U+D800，非法）
    {
        std::string srg = "\xED\xA0\x80";
        check(plat::utf8_to_utf16(srg).empty(), "surrogate-in-utf8 rejected");
        check(ref::u8_to_u16(srg).empty(), "  (ref agrees reject)");
    }
    // 7. UTF-16 → UTF-8：合法代理对 / 孤立代理（替换符）
    {
        std::u16string ok16 = { 0x4F60, 0xD83D, 0xDCDA };   // 你 + 📚
        check(plat::utf16_to_utf8(ok16) == ref::u16_to_u8(ok16), "utf16->8 pair");
        std::u16string lone = { 0x4F60, 0xD800 };           // 你 + 孤立高代理
        auto ours = plat::utf16_to_utf8(lone);
        auto sys  = ref::u16_to_u8(lone);
        std::printf("      lone high surrogate: ours=%s ref=%s\n",
                    hex(ours).c_str(), hex(sys).c_str());
        check(ours == sys, "lone surrogate -> replacement char");
        check(((ours).compare(0, 3, "你") == 0), "lone surrogate prefix kept");
    }
    // 8. 空串 / 尾截断代理
    {
        check(plat::utf8_to_utf16("").empty(), "empty utf8");
        check(plat::utf16_to_utf8({}).empty(), "empty utf16");
        std::u16string tail = { 0x4F60, 0xD83D };           // 尾部孤立高代理
        check(plat::utf16_to_utf8(tail) == ref::u16_to_u8(tail), "tail lone surrogate");
    }
    // 9. 大样本回归：全常用 CJK 区双向往返
    {
        std::string all8;
        for (char32_t cp = 0x4E00; cp < 0x9FFF; ++cp) {
            char b[4];
            if (cp < 0x80) b[0] = (char)cp;
            else if (cp < 0x800) { b[0]=(char)(0xC0|(cp>>6)); b[1]=(char)(0x80|(cp&0x3F)); }
            else { b[0]=(char)(0xE0|(cp>>12)); b[1]=(char)(0x80|((cp>>6)&0x3F)); b[2]=(char)(0x80|(cp&0x3F)); }
            all8.append(b, cp < 0x80 ? 1 : (cp < 0x800 ? 2 : 3));
        }
        auto r16 = plat::utf8_to_utf16(all8);
        check(r16 == ref::u8_to_u16(all8), "CJK block utf8->16 (20992 chars)");
        check(plat::utf16_to_utf8(r16) == all8, "CJK block roundtrip");
    }

    std::printf("\n%s（fail=%d）\n", g_fail ? "有失败项" : "全部通过", g_fail);
    return g_fail ? 1 : 0;
}
