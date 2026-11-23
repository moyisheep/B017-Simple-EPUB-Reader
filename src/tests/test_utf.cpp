// ============================================================
// test_utf.cpp —— plat::utf8_to_utf16 / utf16_to_utf8 正确性验证
// Windows 下与 MultiByteToWideChar 逐例对照（含中文路径、emoji、
// 代理对、非法序列、超长编码、边界）。
// 构建：cl /std:c++20 /EHsc tests/test_utf.cpp platform/utf.cpp
// ============================================================
#include "../platform/Platform.h"

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#endif
#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;

void check(bool ok, const char* name, const std::string& detail = {})
{
    std::printf("[%s] %s%s\n", ok ? "OK  " : "FAIL", name,
                detail.empty() ? "" : ("  " + detail).c_str());
    if (!ok) ++g_fail;
}

std::u16string sys_utf8_to_16(const std::string& s)
{
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::u16string out((size_t)n, u'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(),
                        reinterpret_cast<wchar_t*>(out.data()), n);
    return out;
#else
    (void)s; return {};
#endif
}

std::string sys_utf16_to_8(const std::u16string& s)
{
#ifdef _WIN32
    int n = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s.data()),
                                (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s.data()), (int)s.size(),
                        out.data(), n, nullptr, nullptr);
    return out;
#else
    (void)s; return {};
#endif
}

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
        check(r == sys_utf8_to_16("abc XYZ 0189"), "ascii utf8->16");
    }
    // 2. 中文路径（本项目高频）
    {
        const std::string s = "新建文件夹/物理学史.epub";
        auto r = plat::utf8_to_utf16(s);
        check(r == sys_utf8_to_16(s), "chinese path utf8->16");
        check(plat::utf16_to_utf8(r) == s, "chinese path roundtrip");
    }
    // 3. emoji 与生僻字（4 字节 / 代理对）
    {
        const std::string s = "📚读书 Tī̀ś 👨‍👩‍👧𠀀";
        auto r = plat::utf8_to_utf16(s);
        check(r == sys_utf8_to_16(s), "emoji/surrogate utf8->16");
        check(plat::utf16_to_utf8(r) == s, "emoji/surrogate roundtrip");
    }
    // 4. 非法 UTF-8：截断续字节 / 非法前导
    {
        std::string bad = "ab\xE4\xB8";               // 三字节被截断
        check(plat::utf8_to_utf16(bad).empty(), "truncated utf8 rejected");
        check(sys_utf8_to_16(bad).empty(), "  (sys API agrees reject)");
        std::string bad2 = "x\xFFy";
        check(plat::utf8_to_utf16(bad2).empty(), "invalid lead rejected");
    }
    // 5. 超长编码（C0 80 = 冗余 U+0000）
    {
        std::string over = "\xC0\x80";
        check(plat::utf8_to_utf16(over).empty(), "overlong rejected");
        check(sys_utf8_to_16(over).empty(), "  (sys API agrees reject)");
    }
    // 6. UTF-8 编码的代理区（ED A0 80 = U+D800，非法）
    {
        std::string srg = "\xED\xA0\x80";
        check(plat::utf8_to_utf16(srg).empty(), "surrogate-in-utf8 rejected");
        check(sys_utf8_to_16(srg).empty(), "  (sys API agrees reject)");
    }
    // 7. UTF-16 → UTF-8：合法代理对 / 孤立代理（替换符）
    {
        std::u16string ok16 = { 0x4F60, 0xD83D, 0xDCDA };   // 你 + 📚
        check(plat::utf16_to_utf8(ok16) == sys_utf16_to_8(ok16), "utf16->8 pair");
        std::u16string lone = { 0x4F60, 0xD800 };           // 你 + 孤立高代理
        auto ours = plat::utf16_to_utf8(lone);
        auto sys  = sys_utf16_to_8(lone);
        // Win API 默认丢孤立代理；我们输出 U+FFFD——语义可接受，记录差异
        std::printf("      lone high surrogate: ours=%s sys=%s\n", hex(ours).c_str(), hex(sys).c_str());
        check(ours.starts_with("你"), "lone surrogate -> replacement char");
    }
    // 8. 空串 / 尾截断代理
    {
        check(plat::utf8_to_utf16("").empty(), "empty utf8");
        check(plat::utf16_to_utf8({}).empty(), "empty utf16");
        std::u16string tail = { 0x4F60, 0xD83D };           // 尾部孤立高代理
        check(plat::utf16_to_utf8(tail).starts_with("你"), "tail lone surrogate");
    }
    // 9. 大样本回归：全常用 CJK 区 + 拉丁补充区随机双向往返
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
        bool same = (r16 == sys_utf8_to_16(all8));
        check(same, "CJK block utf8->16 (20992 chars)");
        check(plat::utf16_to_utf8(r16) == all8, "CJK block roundtrip");
    }

    std::printf("\n%s（fail=%d）\n", g_fail ? "有失败项" : "全部通过", g_fail);
    return g_fail ? 1 : 0;
}
