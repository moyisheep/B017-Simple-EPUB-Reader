#ifndef BOOK_TEXT_UTIL_H
#define BOOK_TEXT_UTIL_H

// 文本类格式共用的编码检测与 HTML 工具（TXT / HTML / XHTML / FB2 …）
// 编码转换收敛到 platform 适配层（plat::utf8_to_utf16 / utf16_to_utf8 /
// acp_to_utf8 / codepage_to_utf8）：纯标准实现 + 平台后端，Windows/Linux 通用
// （batch14 去 Windows 化；语义对齐说明见 docs/reports/batch14-textutil-dewin.md）。
// 路径边界统一 UTF-8 窄串；wstring 旧助手已随 Book::load 收窄移除。

#include <cstring>
#include "../Core/TextUtil.h"
#include "../Platform/Platform.h"

#include <cctype>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
#include <algorithm>

namespace bookutil {

// 按几何关系推断相邻两个文本项之间的分隔符（'\0' = 直接相连）。
// 用途：DjVu 隐藏文字层是逐词绝对定位的 span，源码里没有空白文本节点，
// 按 DOM 顺序直接拼接会把整段粘成一串（复制丢空格、丢换行）。规则：
//   · 下一项顶边比上一项底边低半个行高以上 → 换行；
//   · 同一行、上一项右边缘与下一项左边缘之间有可见间隙 → 空格；
//   · 上一字符已是空白，或两项紧贴 → 不加分隔。
inline char item_separator(float prev_x, float prev_y, float prev_w, float prev_h,
                           float x, float y, float /*w*/, float h,
                           char last_char) {
    if (last_char == '\0' || last_char == '\n' || last_char == ' ' ||
        last_char == '\t')
        return '\0';
    const float row = prev_h > 0.0f ? prev_h : (h > 0.0f ? h : 0.0f);
    if (row <= 0.0f) return '\0';
    if (y > prev_y + row * 0.6f) return '\n';
    if (y < prev_y - row * 0.6f) return '\0';
    const float gap = x - (prev_x + prev_w);
    if (gap > row * 0.25f) return ' ';
    return '\0';
}

// UTF-16LE/BE → UTF-8（offset 为载荷起点）。
// 码元拆装与代理项处理收敛在 plat::utf16_bytes_to_utf8（孤立代理 → U+FFFD），
// Book 侧不接触平台宽字符类型。
inline bool convert_utf16(const std::vector<uint8_t>& raw, size_t offset,
                          bool big_endian, std::string& out) {
    if (raw.size() < offset + 2) return false;
    out = plat::utf16_bytes_to_utf8(raw.data() + offset, raw.size() - offset, big_endian);
    return true;
}

// ---------- 路径编码边界（audit：Windows 窄字符文件 API 按 ANSI(ACP) 解释路径，中文路径打不开） ----------
// Book 内部路径统一保存 UTF-8 窄串（与 zip 内部名、OCF href、SQLite 存储、
// get_book_path 消费方的 a2w(CP_UTF8) 同域）。仅在调用 OS 文件 API 的边界
// 互转，全程不经过 ANSI 代码页，转换无信息丢失。

// OS 文件 API 路径适配：原生 fs::path（Win=宽路径构造；POSIX=UTF-8 字节透传）。
// ifstream / fs::path / fopen_utf8 的路径入参统一经此函数，调用侧无平台分支。
  inline std::filesystem::path os_path(const std::string& utf8_path) {
      return plat::fs_path_from_utf8(utf8_path);
  }

  // 按字节预算截断 UTF-8，结果停在完整字符边界：预算恰好落在多字节序列中间时
  // 回退到该序列起点，绝不产出半截字符（否则目录标签会带非法 UTF-8，wxString::
  // FromUTF8 转换失败或显示替换符）。与 convert_mixed_to_utf8 的块尾回退同口径。
  inline std::string utf8_clip(const std::string& s, size_t max_bytes) {
      if (s.size() <= max_bytes) return s;
      size_t end = max_bytes;   // s.size() > max_bytes ⇒ s[end] 必在串内
      while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) --end;
      return s.substr(0, end);
  }

// ---------- OS 文件句柄边界（平台后端转原生宽/窄形式） ----------
// 打开 UTF-8 路径的文件（mode 为 ASCII："rb" 等）；miniz init_cfile 通道用。
inline FILE* fopen_utf8(const std::string& utf8_path, const char* mode) {
    return plat::fopen_utf8(utf8_path, mode);
}

// 大文件定位统一走 64 位偏移（Win: _fseeki64/_ftelli64；POSIX: LP64 fseek/ftell）。
inline int fseek64(FILE* f, long long offset, int origin) {
    return plat::fseek64(f, offset, origin);
}
inline long long ftell64(FILE* f) {
    return plat::ftell64(f);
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
        // 块头残留的 1–3 个延续字节（上一 UTF-8 块尾回退下来的）不是合法 ACP 字符，
        // 先剥掉再解码，避免被 ACP 解码器当成独立字符产生零星乱码。
        // 关键不变量：只在 pos > 0 时剥块头延续字节，首块一个都不许剥。
        // 缘由：0x81–0xBF 既是 UTF-8 延续字节，也是合法的 GBK/Big5 首字节，
        // 「第」= B5 DA，剥掉 B5 会让全书第一个汉字变乱码（实测解出「谝徽?」），
        // 用户只会以为「这本书编码怪」。首块没有上游残留，没有任何要丢的东西；
        // 只有后续块的块头才可能是上一块主动让出的 UTF-8 延续字节。
        // 不要"顺手优化"成无条件剥——那正是这条注释要挡住的回归。
        size_t acp_start = pos;
        for (int k = 0; pos > 0 && k < 3 && acp_start < end &&
             (static_cast<unsigned char>(raw[acp_start]) & 0xC0) == 0x80; ++k)
            ++acp_start;
        out += plat::acp_to_utf8(data + acp_start, end - acp_start);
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

// F6：把 s 就地转义后追加到 out，避免每行产生 seg/esc 两个中间副本与反复扩容。
// 调用方通常已为 out 预留容量；转义只在 & < > 三处膨胀，额外预留由调用方决定。
inline void append_escaped_html(std::string& out, const std::string& s) {
    textutil::append_escaped_html(out, s, textutil::HtmlEscape::Markup);
}

inline std::string escape_html_txt(const std::string& s) {
    return textutil::escape_html(s, textutil::HtmlEscape::Markup);
}

// 百分号 URL 解码（仅处理 %HH；非法/不完整序列原样保留）。
// F8 纵深防御：路径穿越/协议判定前先解码，使 %2e%2e%2f、%5c 等编码形态
// 无法绕过字面 ".." / 盘符 / 协议匹配。当前书内资源均为内存归档条目查找、
// 不落盘；本函数为后续若出现解码后落盘/外部拼接链路固化前置防线。
inline std::string url_decode(const std::string& in) {
    auto hex_val = [](unsigned char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        if (in[i] == '%' && i + 2 < in.size()) {
            const int hi = hex_val(static_cast<unsigned char>(in[i + 1]));
            const int lo = hex_val(static_cast<unsigned char>(in[i + 2]));
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 3;
                continue;
            }
        }
        out.push_back(in[i]);
        ++i;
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

// 大小写不敏感的原地查找（ASCII 折叠）：用于在整份 HTML 里找 "<body" 这类标签，
// 避免为了比较而先拷一份全文再逐字符小写（21 MB 文档上那是 25 MB 冷分配 + 2400 万次
// 调用，在大堆的 GUI 进程里实测 1.6 s）。首字符用 memchr 加速，其余按字节折叠比较。
inline std::size_t ascii_find_ci(const std::string& hay, const char* needle, std::size_t from = 0) {
    const std::size_t nlen = std::strlen(needle);
    const std::size_t n = hay.size();
    if (nlen == 0) return from <= n ? from : std::string::npos;
    if (n < nlen || from > n - nlen) return std::string::npos;
    const char* d = hay.data();
    // P4-h（审阅第 12 轮）：memchr 首字节精确匹配 → 改成两次 memchr（大小写各一次），
    // 剩余字节不变（仍走 ASCII 折叠循环）。
    const char first = needle[0];
    const char first_folded = (first >= 'A' && first <= 'Z') ? static_cast<char>(first - 'A' + 'a') : first;
    std::size_t pos = from;
    while (pos + nlen <= n) {
        const void* hit = std::memchr(d + pos, first, n - nlen + 1 - pos);
        const void* hit2 = std::memchr(d + pos, first_folded, n - nlen + 1 - pos);
        std::size_t at;
        if (hit && hit2) {
            const auto a = static_cast<std::size_t>(static_cast<const char*>(hit) - d);
            const auto b = static_cast<std::size_t>(static_cast<const char*>(hit2) - d);
            at = a < b ? a : b;
        } else if (hit) {
            at = static_cast<std::size_t>(static_cast<const char*>(hit) - d);
        } else if (hit2) {
            at = static_cast<std::size_t>(static_cast<const char*>(hit2) - d);
        } else {
            return std::string::npos;
        }
        bool same = true;
        for (std::size_t k = 1; k < nlen; ++k) {
            char a = d[at + k];
            char b = needle[k];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) {
                same = false;
                break;
            }
        }
        if (same) return at;
        pos = at + 1;
    }
    return std::string::npos;
}

// 有界推进：仅当 pos + step 不越界（且不发生 size_t 下溢）时才累加。
// 解析层多处用 "pos += n" 推进游标，随后用 "size - pos" 计算剩余长度；
// 缺少检查会让 size_t 下溢成接近 SIZE_MAX 的长度，造成越界读。
inline bool checked_advance(size_t& pos, size_t step, size_t size) {
    if (pos > size || step > size - pos) return false;
    pos += step;
    return true;
}

// ---------- 图像条目判定（漫画页 / 归档内部图片资源共用） ----------
// 扩展名只用于"快速筛选"：容器里 .jpg 实际是 webp、扫描页没有扩展名都很常见，
// 所以命中的条目仍要按魔数确认类型（image_magic_ext），两处消费共用同一集合，
// 避免 CBZ/CBR/EPUB 各自维护白名单导致同一本书改名后行为不同。
inline bool is_image_entry_name(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".jpg" || ext == ".jpeg" || ext == ".jpe" || ext == ".jfif" ||
           ext == ".png" || ext == ".gif" || ext == ".bmp" || ext == ".webp" ||
           ext == ".tif" || ext == ".tiff";
}

// 魔数判型：返回 "jpg"/"png"/"gif"/"bmp"/"webp"/"tif"/"avif"，未识别返回 nullptr。
// 只读前 32 字节，不依赖扩展名。
inline const char* image_magic_ext(const uint8_t* d, size_t n) {
    if (!d || n < 12) return nullptr;
    if (d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return "jpg";
    if (d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') return "png";
    if (d[0] == 'G' && d[1] == 'I' && d[2] == 'F' && d[3] == '8') return "gif";
    if (d[0] == 'B' && d[1] == 'M') return "bmp";
    if (d[0] == 'R' && d[1] == 'I' && d[2] == 'F' && d[3] == 'F' &&
        d[8] == 'W' && d[9] == 'E' && d[10] == 'B' && d[11] == 'P') return "webp";
    if ((d[0] == 'I' && d[1] == 'I' && d[2] == 0x2A && d[3] == 0x00) ||
        (d[0] == 'M' && d[1] == 'M' && d[2] == 0x00 && d[3] == 0x2A)) return "tif";
    if (n >= 16 && d[4] == 'f' && d[5] == 't' && d[6] == 'y' && d[7] == 'p' &&
        d[8] == 'a' && d[9] == 'v' && d[10] == 'i' && (d[11] == 'f' || d[11] == 's'))
        return "avif";
    return nullptr;
}

// 外部资源 scheme 判定：显式小表（不靠前缀字符串拼接猜），供 EPUB 等归档格式
// 在包内路径拼接前拦下「根本不是包内相对路径」的引用。
// 表内 scheme 指向设备/系统/网络资源，zip 条目表里不可能命中；不拦的话它们会
// 被当成相对路径去查表（白做一次查找），并污染 escaped_refs 这个安全边界指标
// ——噪声和真正的越界混在一起，真越界就没人看了。
// 表外一律按包内引用处理，所以 '../images/x.png'、'/favicon.ico'、
// 'OEBPS/Fonts/X.ttf'、'data.json' 都不得判成外部（反向用例见
// tests/unit/test_url_scheme.cpp）。
// 调用方传入已百分号解码的 url（与 url_decode 的 F8 口径一致）。
inline bool is_external_scheme(const std::string& url) {
    const std::size_t colon = url.find(':');
    if (colon == std::string::npos || colon == 0) return false;
    if (url.find('/') < colon) return false;   // 'a/b:c' 是路径不是 scheme
    static const char* const kSchemes[] = {
        "http:",       // 网络
        "https:",      // 网络
        "mailto:",     // 邮件
        "javascript:", // 脚本（不执行，直接丢弃引用）
        "data:",       // 内联 base64 资源
        "res:",        // Sony/Adobe Reader 设备资源（res:///…），见艺术的故事样本
        "file:",       // 宿主文件系统（file:///…）
        "ms-its:",     // Windows 单文件帮助归档（CHM 自身 scheme）
        "mhtml:",      // MIME HTML 归档
        "jar:",        // Java 归档（早期阅读器把资源打进 jar）
    };
    std::string head;
    head.reserve(colon + 1);
    for (std::size_t i = 0; i <= colon; ++i)
        head += static_cast<char>(std::tolower(static_cast<unsigned char>(url[i])));
    for (const char* scheme : kSchemes)
        if (head == scheme) return true;
    return false;
}

// 书内资源 URL 白名单（安全边界，供 HtmlBook::get_binary 与 resolve_path 共用）。
// 只允许书目录下的相对路径：拒绝协议 URL、绝对路径、盘符与 ".." 穿越。
// 两条消费路径必须共用同一判定，避免策略漂移导致本地文件被越界读取。
inline bool is_unsafe_local_resource(const std::string& url) {
    if (url.empty()) return true;
    // F8 纵深防御：先百分号解码再跑字面白/黑名单，避免 %2e%2e%2f、%5c、%3a 等
    // 编码形态绕过 ".." / 盘符 / 协议 / 绝对路径匹配。解码仅用于安全判定，
    // 不改变调用方实际使用的原始 url（内存归档条目查找，不落盘）。
    const std::string decoded = url_decode(url);
    if (decoded.empty()) return true;   // P4-j：url_decode 保证非空（url 非空 ⇒ ≥1 字符），但显式守卫防将来变更
    if (decoded.find("://") != std::string::npos) return true;
    if (decoded[0] == '/' || decoded[0] == '\\') return true;
    if (decoded.size() >= 2 && decoded[1] == ':') return true;
    // P4-j：按路径段判定 ".."，避免 a..b.png 这类正常名误伤
    // （与 ArchiveGuard.h:is_unsafe_archive_entry 同口径）。
    size_t i = 0;
    while (i < decoded.size()) {
        size_t j = decoded.find_first_of("/\\", i);
        if (j == std::string::npos) j = decoded.size();
        if (j - i == 2 && decoded[i] == '.' && decoded[i + 1] == '.') return true;
        i = j + 1;
    }
    return false;
}

// 目录标题归一化：去首尾空白、折叠连续空白，覆盖 ASCII 与 Unicode 空白
// （NBSP、全角空格 U+3000、en/em 空格 U+2000–200A、U+202F、U+205F 等）。
// 源 NCX/nav/CNCX/NAVM 常用缩进或全角空格排版，原样入库会让目录树出现
// 前导空白造成的“假缩进”，看起来像层级错乱。
inline std::string normalize_toc_label(const std::string& in) {
    auto is_ws = [](unsigned long cp) {
        return cp == 0x20 || (cp >= 0x09 && cp <= 0x0D) ||
               cp == 0x85 || cp == 0xA0 || cp == 0x1680 ||
               (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 ||
               cp == 0x202F || cp == 0x205F || cp == 0x3000;
    };
    std::string out;
    out.reserve(in.size());
    bool prev_space = true;
    for (size_t i = 0; i < in.size();) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        size_t len = 1;
        unsigned long cp = c;
        auto cont = [&](size_t k) {
            return i + k < in.size() &&
                   (static_cast<unsigned char>(in[i + k]) & 0xC0) == 0x80;
        };
        if (c >= 0xF0 && cont(1) && cont(2) && cont(3)) {
            cp = (unsigned long(c & 0x07) << 18) | (unsigned long(in[i + 1] & 0x3F) << 12) |
                 (unsigned long(in[i + 2] & 0x3F) << 6) | unsigned long(in[i + 3] & 0x3F);
            len = 4;
        } else if (c >= 0xE0 && cont(1) && cont(2)) {
            cp = (unsigned long(c & 0x0F) << 12) | (unsigned long(in[i + 1] & 0x3F) << 6) |
                 unsigned long(in[i + 2] & 0x3F);
            len = 3;
        } else if (c >= 0xC0 && cont(1)) {
            cp = (unsigned long(c & 0x1F) << 6) | unsigned long(in[i + 1] & 0x3F);
            len = 2;
        }
        if (is_ws(cp)) {
            if (!prev_space && !out.empty()) { out += ' '; prev_space = true; }
        } else {
            out.append(in, i, len);
            prev_space = false;
        }
        i += len;
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

} // namespace bookutil

#endif // BOOK_TEXT_UTIL_H
