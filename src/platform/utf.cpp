// ============================================================
// utf.cpp —— UTF-8 ↔ UTF-16 纯标准 C++ 实现（三平台共用）
//
// 取代散布各处的 MultiByteToWideChar/WideCharToMultiByte（core 层
// 的最后一块 Windows 依赖）。语义对齐 Win32 API：
//   - 非法 UTF-8（代理半/超长/越界）→ 返回空串（调用方回退 ACP 路径）
//   - 孤立代理项在 UTF-16 输入 → 输出 U+FFFD 并继续（不整段失败）
// 参考：Unicode 15.0 §3.9 / RFC 3629
// ============================================================
#include "Platform.h"

#include <cstdint>
#include <vector>

namespace plat {

namespace {

// 返回码：字节数（1-4），0 = 非法前导字节
inline int utf8_lead_len(unsigned char c)
{
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 0;
}

inline bool utf8_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

} // namespace

// 指针零拷贝版本（声明提前：string 重载委托到此）
std::u16string utf8_to_utf16(const char* raw_data, size_t n);
std::string     utf16_to_utf8(const char16_t* raw_data, size_t n);

std::u16string utf8_to_utf16(const std::string& utf8)
{
    return utf8_to_utf16(utf8.data(), utf8.size());
}

std::string utf16_to_utf8(const std::u16string& utf16)
{
    return utf16_to_utf8(utf16.data(), utf16.size());
}

std::u16string utf8_to_utf16(const char* raw_data, size_t n)
{
    std::u16string out;
    if (!raw_data || n == 0) return out;
    out.reserve(n);

    const auto* p   = reinterpret_cast<const unsigned char*>(raw_data);
    size_t i = 0;

    while (i < n)
    {
        const int len = utf8_lead_len(p[i]);
        if (len == 0 || i + len > n) return {};          // 非法前导/截断

        // 组装码点并检查续字节
        char32_t cp = 0;
        if (len == 1) { cp = p[i]; }
        else
        {
            cp = p[i] & (0xFF >> (len + 1));
            for (int k = 1; k < len; ++k)
            {
                if (!utf8_cont(p[i + k])) return {};     // 非法续字节
                cp = (cp << 6) | (p[i + k] & 0x3F);
            }
            // 超长编码 / 代理区 / 越界
            if ((len == 2 && cp < 0x80)   || (len == 3 && cp < 0x800) ||
                (len == 4 && cp < 0x10000) || cp > 0x10FFFF ||
                (cp >= 0xD800 && cp <= 0xDFFF))
                return {};
        }

        if (cp < 0x10000)
        {
            out.push_back(static_cast<char16_t>(cp));
        }
        else
        {
            cp -= 0x10000;
            out.push_back(static_cast<char16_t>(0xD800 | (cp >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00 | (cp & 0x3FF)));
        }
        i += static_cast<size_t>(len);
    }
    return out;
}

std::string utf16_to_utf8(const char16_t* raw_data, size_t n)
{
    std::string out;
    if (!raw_data || n == 0) return out;
    out.reserve(n * 2);

    size_t i = 0;
    while (i < n)
    {
        char32_t cp;
        const char16_t u = static_cast<char16_t>(raw_data[i]);
        if (u >= 0xD800 && u <= 0xDBFF)                  // 高代理
        {
            if (i + 1 >= n) { out += "\xEF\xBF\xBD"; break; }   // 尾部孤立高代理
            const char16_t lo = static_cast<char16_t>(raw_data[i + 1]);
            if (lo < 0xDC00 || lo > 0xDFFF)
            {
                out += "\xEF\xBF\xBD";                   // 非配对：替换符，继续
                ++i;
                continue;
            }
            cp = 0x10000 + ((char32_t(u) - 0xD800) << 10) + (char32_t(lo) - 0xDC00);
            i += 2;
        }
        else if (u >= 0xDC00 && u <= 0xDFFF)             // 孤立低代理
        {
            out += "\xEF\xBF\xBD";
            ++i;
            continue;
        }
        else
        {
            cp = u;
            ++i;
        }

        if (cp < 0x80)
        {
            out.push_back(static_cast<char>(cp));
        }
        else if (cp < 0x800)
        {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else if (cp < 0x10000)
        {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else
        {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string utf16_bytes_to_utf8(const unsigned char* data, size_t bytes, bool big_endian)
{
    std::string out;
    if (!data || bytes < 2) return out;
    const size_t n = bytes / 2;
    std::vector<char16_t> units(n);
    for (size_t i = 0; i < n; ++i)
    {
        const unsigned char hi = big_endian ? data[i * 2] : data[i * 2 + 1];
        const unsigned char lo = big_endian ? data[i * 2 + 1] : data[i * 2];
        units[i] = static_cast<char16_t>((static_cast<unsigned>(hi) << 8) | lo);
    }
    return utf16_to_utf8(units.data(), units.size());
}

} // namespace plat