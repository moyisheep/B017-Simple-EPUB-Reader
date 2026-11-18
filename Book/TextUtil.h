#ifndef BOOK_TEXT_UTIL_H
#define BOOK_TEXT_UTIL_H

// 文本类格式共用的编码检测与 HTML 工具（TXT / HTML / XHTML / FB2 …）
// 仅依赖 Win32 转换 API 与标准库，保持零第三方依赖。

#include <windows.h>
#include <string>
#include <vector>
#include <algorithm>

namespace bookutil {

inline std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                            out.data(), n, nullptr, nullptr);
    return out;
}

// UTF-16LE/BE → UTF-8（offset 为载荷起点）
inline bool convert_utf16(const std::vector<uint8_t>& raw, size_t offset,
                          bool big_endian, std::string& out) {
    if (raw.size() < offset + 2) return false;
    const size_t n = (raw.size() - offset) / 2;
    std::wstring w(n, L'\0');
    for (size_t i = 0; i < n; ++i) {
        uint16_t u = static_cast<uint16_t>(raw[offset + i * 2]) |
                     static_cast<uint16_t>(raw[offset + i * 2 + 1] << 8);
        if (big_endian) u = static_cast<uint16_t>((u >> 8) | (u << 8));
        w[i] = static_cast<wchar_t>(u);
    }
    out = wide_to_utf8(w);
    return true;
}

// 编码探测：BOM（UTF-8/UTF-16LE/BE）→ UTF-8 严格校验 → ANSI(ACP) 回退。
// 统一转出 UTF-8。
inline bool detect_and_convert(const std::vector<uint8_t>& raw, std::string& out) {
    if (raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        out.assign(raw.begin() + 3, raw.end());
        return true;
    }
    if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE)
        return convert_utf16(raw, 2, false, out);
    if (raw.size() >= 2 && raw[0] == 0xFE && raw[1] == 0xFF)
        return convert_utf16(raw, 2, true, out);

    if (!raw.empty()) {
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                          reinterpret_cast<const char*>(raw.data()),
                                          static_cast<int>(raw.size()), nullptr, 0);
        if (n > 0) {
            out.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
            return true;
        }
    } else {
        out.clear();
        return true;
    }

    const int wl = MultiByteToWideChar(CP_ACP, 0,
                                       reinterpret_cast<const char*>(raw.data()),
                                       static_cast<int>(raw.size()), nullptr, 0);
    if (wl <= 0) return false;
    std::wstring w(static_cast<size_t>(wl), L'\0');
    MultiByteToWideChar(CP_ACP, 0,
                        reinterpret_cast<const char*>(raw.data()),
                        static_cast<int>(raw.size()), w.data(), wl);
    out = wide_to_utf8(w);
    return true;
}

inline std::string escape_html_txt(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char ch : s) {
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default: out += ch;
        }
    }
    return out;
}

inline std::string trim_str(const std::string& s) {
    const auto is_ws = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    size_t b = 0, e = s.size();
    while (b < e && is_ws(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && is_ws(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

// 仅 ASCII 小写化（长度不变，不影响后续按索引提取原串）
inline std::string ascii_lower(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

} // namespace bookutil

#endif // BOOK_TEXT_UTIL_H
