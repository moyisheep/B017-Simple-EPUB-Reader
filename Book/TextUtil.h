#ifndef BOOK_TEXT_UTIL_H
#define BOOK_TEXT_UTIL_H

// 文本类格式共用的编码检测与 HTML 工具（TXT / HTML / XHTML / FB2 …）
// 编码转换收敛到 platform 适配层（plat::utf8_to_utf16 / utf16_to_utf8 /
// acp_to_utf8 / codepage_to_utf8）：纯标准实现 + 平台后端，Windows/Linux 通用
// （batch14 去 Windows 化；语义对齐说明见 docs/reports/batch14-textutil-dewin.md）。

#include "../platform/Platform.h"

#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>

namespace bookutil {

// ---------- 宽字符串 → UTF-8 ----------
// Windows: wchar_t = 16 位（UTF-16 码元）→ 经 u16string 走 plat::utf16_to_utf8；
// POSIX:   wchar_t = 32 位（UCS 码点）→ 逐码点编码（越界/代理区 → U+FFFD）。
inline std::string wide_to_utf8(const std::wstring& w) {
#ifdef _WIN32
    if (w.empty()) return {};
    std::u16string u16(reinterpret_cast<const char16_t*>(w.c_str()), w.size());
    return plat::utf16_to_utf8(u16);
#else
    std::string out;
    out.reserve(w.size() * 3);
    for (wchar_t wc : w) {
        char32_t cp = static_cast<char32_t>(static_cast<uint32_t>(wc));
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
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
    return out;
#endif
}

// UTF-16LE/BE → UTF-8（offset 为载荷起点）。
// 以 u16string 承载码元（不依赖 wchar_t 宽度），代理对合成/孤立代理 → U+FFFD
// 与 plat::utf16_to_utf8 语义一致（原 Win32 路径经 wstring+WideCharToMultiByte）。
inline bool convert_utf16(const std::vector<uint8_t>& raw, size_t offset,
                          bool big_endian, std::string& out) {
    if (raw.size() < offset + 2) return false;
    const size_t n = (raw.size() - offset) / 2;
    std::u16string u16(n, u'\0');
    for (size_t i = 0; i < n; ++i) {
        uint16_t u = static_cast<uint16_t>(raw[offset + i * 2]) |
                     static_cast<uint16_t>(raw[offset + i * 2 + 1] << 8);
        if (big_endian) u = static_cast<uint16_t>((u >> 8) | (u << 8));
        u16[i] = static_cast<char16_t>(u);
    }
    out = plat::utf16_to_utf8(u16);
    return true;
}

// ---------- 路径编码边界（audit：Windows 窄字符文件 API 按 ANSI(ACP) 解释路径，中文路径打不开） ----------
// Book 内部路径统一保存 UTF-8 窄串（与 zip 内部名、OCF href、SQLite 存储、
// get_book_path 消费方的 a2w(CP_UTF8) 同域）。仅在调用 OS 文件 API 的边界
// 互转，全程不经过 ANSI 代码页，转换无信息丢失。

#ifdef _WIN32
// UTF-8 路径 → 宽字符（仅 Windows 需要：供 std::ifstream 宽构造 / fs::path 宽构造 /
// _wfopen 等 OS API；POSIX 文件 API 是字节透传，UTF-8 窄串直接可用）
inline std::wstring utf8_path_to_wide(const std::string& utf8_path) {
    if (utf8_path.empty()) return {};
    const std::u16string u16 = plat::utf8_to_utf16(utf8_path);
    if (u16.empty()) return {};   // 非法 UTF-8（正常路径不发生）：返回空 → 打开必败，不误入 ANSI 域
    return std::wstring(reinterpret_cast<const wchar_t*>(u16.c_str()), u16.size());
}

// OS 文件 API 路径适配：Windows 走宽路径；POSIX 直接用 UTF-8 窄串。
// ifstream / fs::path / fopen_utf8 的路径入参统一经此函数，调用侧无平台分支。
inline std::wstring os_path(const std::string& utf8_path) {
    return utf8_path_to_wide(utf8_path);
}
#else
inline const std::string& os_path(const std::string& utf8_path) {
    return utf8_path;
}
#endif

// 宽字符路径 → UTF-8 窄串（Book::load 宽入参 → 内部 UTF-8 保存；两平台通用）
inline std::string wide_path_to_utf8(const std::wstring& wide_path) {
    return wide_to_utf8(wide_path);
}

// ---------- OS 文件句柄边界（Windows 宽路径 / POSIX 字节透传） ----------
// 打开 UTF-8 路径的文件（mode 为 ASCII："rb" 等）；miniz init_cfile 通道用。
inline FILE* fopen_utf8(const std::string& utf8_path, const char* mode) {
#ifdef _WIN32
    // mode 全 ASCII：逐字符加宽，不依赖 locale
    wchar_t wmode[8] = {};
    size_t m = 0;
    for (; mode && mode[m] != '\0' && m + 1 < sizeof(wmode) / sizeof(wmode[0]); ++m)
        wmode[m] = static_cast<wchar_t>(static_cast<unsigned char>(mode[m]));
    wmode[m] = L'\0';
    const std::wstring w = utf8_path_to_wide(utf8_path);
    if (w.empty()) return nullptr;
    FILE* f = nullptr;
    if (_wfopen_s(&f, w.c_str(), wmode) != 0) return nullptr;
    return f;
#else
    return std::fopen(utf8_path.c_str(), mode);
#endif
}

// 大文件定位统一走 64 位偏移：Windows _fseeki64/_ftelli64；
// POSIX 侧目标平台为 LP64（x86_64/aarch64），long 本身 64 位，std::fseek/ftell 即可
// （fseeko/ftello 是 POSIX 扩展，glibc 在 -std=c++20 严格模式下不暴露，不依赖）
inline int fseek64(FILE* f, long long offset, int origin) {
#ifdef _WIN32
    return _fseeki64(f, offset, origin);
#else
    static_assert(sizeof(long) >= 8, "fseek64 需要 LP64 平台（long >= 8 字节）");
    return std::fseek(f, static_cast<long>(offset), origin);
#endif
}
inline long long ftell64(FILE* f) {
#ifdef _WIN32
    return _ftelli64(f);
#else
    static_assert(sizeof(long) >= 8, "ftell64 需要 LP64 平台（long >= 8 字节）");
    return std::ftell(f);
#endif
}

// 分块降级（audit B-12）：整册严格 UTF-8 校验失败时，不再整体回退 ACP——
// 一个坏字节（下载截断/文件尾截断多字节）会把全书打成 ANSI 乱码。
// 改为按块尝试严格 UTF-8：成功块保持 UTF-8 原样输出，失败块单独按 ACP
// 解码后转 UTF-8，坏字节的影响被限制在它所在的块内，不再放大为全书乱码。
// 块尾最多回退 3 字节，把被切断的 UTF-8 序列（最长 4 字节）整体并入下一块。
inline bool convert_mixed_to_utf8(const std::vector<uint8_t>& raw, std::string& out) {
    constexpr size_t CHUNK = 64 * 1024;
    const char* data = reinterpret_cast<const char*>(raw.data());
    out.clear();
    out.reserve(raw.size());
    for (size_t pos = 0; pos < raw.size(); ) {
        size_t end = pos + CHUNK;
        if (end > raw.size()) end = raw.size();
        // 块尾若切在多字节序列中间（下一字节是延续字节 0x80-0xBF），整体留给下一块
        for (int k = 0; k < 3 && end > pos && end < raw.size() &&
             (static_cast<unsigned char>(raw[end]) & 0xC0) == 0x80; ++k) --end;

        // 成功块：严格 UTF-8 校验通过，字节保持原样。
        // plat::utf8_to_utf16 对非法序列返回空串，与 Win32 CP_UTF8+MB_ERR_INVALID_CHARS
        // 的「非法即失败」对齐；块非空 ⇒ 非空结果即严格合法。
        if (!plat::utf8_to_utf16(data + pos, end - pos).empty()) {
            out.append(data + pos, end - pos);
            pos = end;
            continue;
        }
        // 失败块：按 ACP 解码（坏字节区域）后转 UTF-8 拼接。
        // plat::acp_to_utf8 永不失败（Win=替换符；Linux=locale 字符集 → Latin-1 兜底）。
        out += plat::acp_to_utf8(data + pos, end - pos);
        pos = end;
    }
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
        // 严格 UTF-8 校验（等价 Win32 CP_UTF8 + MB_ERR_INVALID_CHARS 的「非法即失败」；
        // raw 非空 ⇒ plat 返回空串 = 校验失败）
        if (!plat::utf8_to_utf16(reinterpret_cast<const char*>(raw.data()),
                                 raw.size()).empty()) {
            out.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
            return true;
        }
    } else {
        out.clear();
        return true;
    }

    // 无 BOM 且非严格 UTF-8：不再整册降级 ACP（audit B-12），改分块降级——
    // 成功块保持 UTF-8，坏字节所在块按 ACP 解码，影响限制在块内
    return convert_mixed_to_utf8(raw, out);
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

// 有界推进：仅当 pos + step 不越界（且不发生 size_t 回绕）时才累加。
// 解析层多处用 "pos += n" 推进游标，随后用 "size - pos" 计算剩余长度；
// 缺少检查会让 size_t 下溢成接近 SIZE_MAX 的长度，造成越界读。
inline bool checked_advance(size_t& pos, size_t step, size_t size) {
    if (pos > size || step > size - pos) return false;
    pos += step;
    return true;
}

// 书内资源 URL 白名单（安全边界，供 HtmlBook::get_binary 与 resolve_path 共用）。
// 只允许书目录下的相对路径：拒绝协议 URL、绝对路径、盘符与 ".." 穿越。
// 两条消费路径必须共用同一判定，避免策略漂移导致本地文件被越界读取。
inline bool is_unsafe_local_resource(const std::string& url) {
    if (url.empty()) return true;
    if (url.find("://") != std::string::npos) return true;
    if (url[0] == '/' || url[0] == '\\') return true;
    if (url.size() >= 2 && url[1] == ':') return true;
    if (url.find("..") != std::string::npos) return true;
    return false;
}

} // namespace bookutil

#endif // BOOK_TEXT_UTIL_H
