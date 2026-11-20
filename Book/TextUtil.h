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

// ---------- 路径编码边界（audit：MSVC 窄字符文件 API 按 ANSI(GBK) 解释路径，中文路径打不开） ----------
// Book 内部路径统一保存 UTF-8 窄串（与 zip 内部名、OCF href、SQLite 存储、
// get_book_path 消费方的 a2w(CP_UTF8) 同域）。仅在调用 OS 文件 API 的边界
// 用 CP_UTF8 显式互转，全程不经过 ANSI 代码页，转换无信息丢失。

// UTF-8 路径 → 宽字符（供 std::ifstream 宽构造 / _wfopen 等 OS API 使用）
inline std::wstring utf8_path_to_wide(const std::string& utf8_path) {
    if (utf8_path.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8_path.data(),
                                      static_cast<int>(utf8_path.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    if (n > 0)
        MultiByteToWideChar(CP_UTF8, 0, utf8_path.data(),
                            static_cast<int>(utf8_path.size()), w.data(), n);
    return w;
}

// 宽字符路径 → UTF-8 窄串（Book::load 宽入参 → 内部 UTF-8 保存）
inline std::string wide_path_to_utf8(const std::wstring& wide_path) {
    if (wide_path.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide_path.data(),
                                      static_cast<int>(wide_path.size()),
                                      nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, wide_path.data(),
                            static_cast<int>(wide_path.size()),
                            s.data(), n, nullptr, nullptr);
    return s;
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

        // 成功块：严格 UTF-8 校验通过，字节保持原样
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data + pos,
                                static_cast<int>(end - pos), nullptr, 0) > 0) {
            out.append(data + pos, end - pos);
            pos = end;
            continue;
        }
        // 失败块：按 ACP 解码（坏字节区域）后转 UTF-8 拼接
        const int wl = MultiByteToWideChar(CP_ACP, 0, data + pos,
                                           static_cast<int>(end - pos), nullptr, 0);
        if (wl <= 0) return false;
        std::wstring w(static_cast<size_t>(wl), L'\0');
        MultiByteToWideChar(CP_ACP, 0, data + pos,
                            static_cast<int>(end - pos), w.data(), wl);
        out += wide_to_utf8(w);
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
