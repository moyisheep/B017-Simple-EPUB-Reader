#include "TxtBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "../Platform/CachePolicy.h"
#include "TextUtil.h"
#include "OnDemand.h"
#include "WordCount.h"
#include <fstream>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <mutex>

// ==================== 内部实现 ====================
//
// 按需加载改造（2026-12-01，F6 + 全格式按需口径）：
// 旧实现 load() 一次性读入整文件、detect_and_convert 整册转码、build_chunks 再把
// 全部 HTML 片段驻留 impl->chunks，大 TXT 内存偏高且逐行多次字符串拷贝。
// 新实现：
//   1. load() 仅流式扫描文件建立“块字节区间 + 目录标签”索引（O(块数) 内存，
//      不保留正文），取消 64MB 整文件上限，任意大小 TXT 均可打开；
//   2. get_string("#cN") 时按区间 seek 读取该块、按需转码、就地转义渲染，
//      渲染结果进有界 LRU（默认 16MB / 12 块），章节惰性解析；
//   3. 转义直接写入输出串（append_escaped_html），消除 seg/esc 中间副本（F6）。
//
// 章节识别改造（SIMP-15）：
//   旧实现只在每个 128KB 块的首行探测「第…章」，40MB 网文约 320 块，
//   绝大多数章节落在块中间 → 目录退化成「第 N 部分」清单。
//   改为先扫全文识别标题行、再在标题行处切块，块与章节一一对应，
//   长章超过软上限时按行切成「续块」，续块沿用同一章节标题；
//   误判闸（条数 / 单调性）不通过时退回定长分块，行为与旧版一致。
//
// 开书耗时改造（SIMP-6，38MB 单本 load 2.3–3.2 s → 0.4–0.6 s）：
//   旧实现是两遍扫描，两遍都要把整文件读一遍：第一遍逐行解码（38MB 全量解码 +
//   每行 trim/数码点），第二遍按字节逐位找行尾（39MB 单本约 1.7–1.9 s，占 3/4）。
//   现在只有一遍：
//   ① 扫行按原始字节走，单字节编码用 memchr；
//   ② 只有「行首落在候选字符集、行尾不是句读」的行才解码并跑完整判定
//      （match_heading 的每个分支都以固定字符开头、都拒绝句读收尾，闸只做排除，
//      通过闸的行仍走完整判定，所以不会漏判）；
//   ③ 命中的标题行直接记下**行首绝对字节偏移**，切块不再需要按行号换算，
//      第二遍整文件读被取消；
//   ④ 续块切点改为「按需读切点附近的窗口找行尾」（LineCutter），
//      切点数量是 O(块数)≈300，取代了整文件扫描。

namespace {

    constexpr size_t TXT_READ_BLOCK = 256 * 1024;      // 扫描读块
    constexpr size_t TXT_CHUNK_TARGET = 128 * 1024;    // 每块目标原始字节（软上限）
    constexpr size_t TXT_CHUNK_MIN = 512;              // 章节切分的最小块（防印刷版目录碎块）
    constexpr size_t TXT_CHUNK_HARD_CAP = 512 * 1024;  // 无换行超长行的强制切分上限
    constexpr size_t TXT_CACHE_ENTRIES = 12;
    constexpr size_t TXT_MAX_CHAPTERS = 20000;         // 目录条数上限
    constexpr size_t TXT_MIN_CHAPTERS = 5;             // 长文件的条数兜底（见 chapter_toc_trusted）
    constexpr size_t TXT_MAX_HEADING_CHARS = 40;       // 标题行最多码点数
    constexpr size_t TXT_LABEL_CLIP_BYTES = 60;        // 目录标签字节预算
    constexpr size_t TXT_LONG_LINE_BYTES = 1024 * 1024; // 单行字节上限：超过即不可能 ≤40 码点标题
    constexpr uint64_t kNoCut = ~uint64_t(0);          // LineCutter：区间内没有行尾

    enum class TxtEnc { Utf8, Utf16Le, Utf16Be, Acp };

    // ---- 行/编码工具 ----

    // UTF-16 的换行只有从码元的偶数字节起算才是行尾：按 0x0A 所在奇数字节定位
    // 会让 i + 2 越过实际换行一个字节。
    inline bool even_offset(uint64_t abs, uint64_t base) { return ((abs - base) & 1u) == 0; }

    // p 处是行尾时返回换行符字节数（1 = LF；2 = UTF-16 的 0A 00 / 00 0A），否则 0。
    size_t newline_len_at(const uint8_t* p, size_t avail, TxtEnc enc, bool even) {
        if (enc == TxtEnc::Utf16Le)
            return (even && avail >= 2 && p[0] == 0x0A && p[1] == 0x00) ? 2 : 0;
        if (enc == TxtEnc::Utf16Be)
            return (even && avail >= 2 && p[0] == 0x00 && p[1] == 0x0A) ? 2 : 0;
        return avail >= 1 && p[0] == 0x0A ? 1 : 0;
    }

    // 从 p[0..n) 里找行尾起点；无则 npos。
    // 单字节编码走 memchr：开书热路径要在 38MB 正文上扫行，逐字节调函数比这慢一个量级。
    size_t find_newline(const uint8_t* p, size_t n, TxtEnc enc, bool even) {
        if (enc == TxtEnc::Utf8 || enc == TxtEnc::Acp) {
            if (n == 0) return std::string::npos;
            const void* hit = std::memchr(p, 0x0A, n);
            return hit ? static_cast<size_t>(static_cast<const uint8_t*>(hit) - p)
                       : std::string::npos;
        }
        for (size_t i = 0; i < n; ++i) {
            const bool at_even = (i & 1u) == 0 ? even : !even;
            if (newline_len_at(p + i, n - i, enc, at_even) > 0) return i;
        }
        return std::string::npos;
    }

    // 解码一段原始字节为 UTF-8（按检测到的编码）。
    std::string decode_range(const std::vector<uint8_t>& raw, TxtEnc enc) {
        std::string out;
        if (enc == TxtEnc::Utf16Le) {
            bookutil::convert_utf16(raw, 0, false, out);
        } else if (enc == TxtEnc::Utf16Be) {
            bookutil::convert_utf16(raw, 0, true, out);
        } else {
            // UTF-8 / ACP：无 BOM 时严格 UTF-8 校验，失败分块回退 ACP（text_util）。
            bookutil::detect_and_convert(raw, out);
        }
        return out;
    }

    // ---- 切点对齐：只读切点附近的一小段字节 ----
    //
    // 旧实现的第二遍要把整个文件再读一遍、逐字节比对行尾（38MB 单本约 1.7–1.9 s，
    // 占开书总耗时 3/4），而真正需要的只是「几个块切点各自落在哪一行」。切点数量
    // 是 O(块数)≈300 个，每个切点读 8KB 窗口即可定位行边界，第二遍整文件读就此消失。
    // 源字节读取：内存来源直接用缓冲，路径来源仍按需 seek/read。切片、扫标题、取块
    // 三处共用同一口径，避免「内存来源」与「文件来源」两条路径各写一套逻辑而慢慢分叉。
    class ByteSource {
    public:
        ByteSource(std::shared_ptr<const std::vector<std::uint8_t>> mem, const std::string& path8)
            : m_mem(std::move(mem)) {
            if (!m_mem) m_file.open(bookutil::os_path(path8), std::ios::binary);
        }
        bool ok() const { return m_mem ? true : static_cast<bool>(m_file); }
        bool from_memory() const { return static_cast<bool>(m_mem); }
        // 从 pos 读至多 want 字节；返回实际读到的字节数（越界返回 0）。
        size_t read(uint64_t pos, void* dst, size_t want) {
            if (want == 0) return 0;
            if (m_mem) {
                if (pos >= m_mem->size()) return 0;
                const size_t avail = static_cast<size_t>(m_mem->size() - pos);
                const size_t n = want < avail ? want : avail;
                std::memcpy(dst, m_mem->data() + pos, n);
                return n;
            }
            m_file.clear();
            m_file.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
            m_file.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(want));
            return static_cast<size_t>(m_file.gcount());
        }
    private:
        std::shared_ptr<const std::vector<std::uint8_t>> m_mem;
        std::ifstream m_file;
    };
    class LineCutter {
    public:
        LineCutter(ByteSource& src, uint64_t file_size, uint64_t base, TxtEnc enc)
            : m_src(src), m_file_size(file_size), m_base(base), m_enc(enc) {}

        // [from, limit) 内第一个行尾（换行之后的位置）；区间内没有换行时返回 kNoCut。
        uint64_t line_end_after(uint64_t from, uint64_t limit) {
            constexpr size_t kWindow = 8 * 1024;
            const bool wide = m_enc == TxtEnc::Utf16Le || m_enc == TxtEnc::Utf16Be;
            uint64_t pos = from;
            while (pos < limit && pos < m_file_size) {
                // +2：UTF-16 的行尾可能横跨窗口边界
                const size_t want = static_cast<size_t>(
                    std::min<uint64_t>(kWindow + 2, std::min(limit, m_file_size) - pos));
                if (!read_at(pos, want)) return kNoCut;
                const size_t hit = find_newline(m_window.data(), m_window.size(), m_enc,
                                               even_offset(pos, m_base));
                if (hit != std::string::npos) {
                    const size_t nl = newline_len_at(m_window.data() + hit,
                                                    m_window.size() - hit, m_enc,
                                                    even_offset(pos + hit, m_base));
                    return pos + hit + (nl ? nl : 1);
                }
                // 窗口整段读完也没行尾：前进但保留 2 字节（宽字符可能横跨窗口），
                // 且保持 UTF-16 的码元对齐。
                size_t step = m_window.size();
                if (wide) step = step >= 4 ? (step - 2) & ~size_t(1) : 0;
                if (step == 0) return kNoCut;
                pos += step;
            }
            return kNoCut;
        }

        // 无行尾可切时的强制切点：回退到 UTF-8 字符起点 / UTF-16 码元边界，
        // 避免切出半个字符（5MB 单行这类输入走这里）。
        uint64_t aligned_cut(uint64_t at) {
            const bool wide = m_enc == TxtEnc::Utf16Le || m_enc == TxtEnc::Utf16Be;
            uint64_t cut = std::min(at, m_file_size);
            if (wide) return cut & ~uint64_t(1);
            if (cut <= m_base) return cut;
            // 切点落在多字节字符中间时回退到该字符起点（与旧 aligned_force_cut 同口径）
            constexpr size_t kProbe = 8;
            const uint64_t probe_at = cut - std::min<uint64_t>(kProbe, cut - m_base);
            const uint64_t probe_to = std::min<uint64_t>(cut + kProbe, m_file_size);
            if (!read_at(probe_at, static_cast<size_t>(probe_to - probe_at))) return cut;
            size_t index = static_cast<size_t>(cut - probe_at);
            while (index > 0 && index < m_window.size() && (m_window[index] & 0xC0) == 0x80) {
                --index;
                --cut;
            }
            return cut;
        }

    private:
        bool read_at(uint64_t pos, size_t want) {
            m_window.resize(want);
            const size_t got = m_src.read(pos, m_window.data(), want);
            m_window.resize(got);
            return !m_window.empty();
        }

        ByteSource& m_src;
        uint64_t m_file_size;
        uint64_t m_base;
        TxtEnc m_enc;
        std::vector<uint8_t> m_window;
    };

    // ---- 章节标题识别 ----

    // UTF-8 解码一个码点，返回码点并推进 pos；非法序列按单字节。
    unsigned long utf8_next(const std::string& s, size_t& pos) {
        const unsigned char c = static_cast<unsigned char>(s[pos]);
        auto cont = [&](size_t k) {
            return pos + k < s.size() &&
                   (static_cast<unsigned char>(s[pos + k]) & 0xC0) == 0x80;
        };
        if (c >= 0xF0 && cont(1) && cont(2) && cont(3)) {
            const unsigned long cp = (unsigned long(c & 0x07) << 18) |
                (unsigned long(static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 12) |
                (unsigned long(static_cast<unsigned char>(s[pos + 2]) & 0x3F) << 6) |
                unsigned long(static_cast<unsigned char>(s[pos + 3]) & 0x3F);
            pos += 4;
            return cp;
        }
        if (c >= 0xE0 && cont(1) && cont(2)) {
            const unsigned long cp = (unsigned long(c & 0x0F) << 12) |
                (unsigned long(static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 6) |
                unsigned long(static_cast<unsigned char>(s[pos + 2]) & 0x3F);
            pos += 3;
            return cp;
        }
        if (c >= 0xC0 && cont(1)) {
            const unsigned long cp = (unsigned long(c & 0x1F) << 6) |
                unsigned long(static_cast<unsigned char>(s[pos + 1]) & 0x3F);
            pos += 2;
            return cp;
        }
        pos += 1;
        return c;
    }

    size_t count_codepoints(const std::string& s) {
        size_t n = 0;
        for (size_t i = 0; i < s.size();) { utf8_next(s, i); ++n; }
        return n;
    }

    // 去首尾空白（ASCII 空白 + 全角空格 U+3000）。
    std::string trim_line(const std::string& s) {
        size_t b = 0, e = s.size();
        auto is_ws = [](unsigned long cp) {
            return cp == 0x20 || (cp >= 0x09 && cp <= 0x0D) || cp == 0xA0 ||
                   cp == 0x3000 || cp == 0x2002 || cp == 0x2003;
        };
        while (b < e) {
            size_t p = b;
            const unsigned long cp = utf8_next(s, p);
            if (!is_ws(cp)) break;
            b = p;
        }
        while (e > b) {
            // 回退到上一个字符起点再解码
            size_t p = e - 1;
            while (p > b && (static_cast<unsigned char>(s[p]) & 0xC0) == 0x80) --p;
            size_t q = p;
            if (!is_ws(utf8_next(s, q))) break;
            e = p;
        }
        return s.substr(b, e - b);
    }

    // 中文数字/阿拉伯数字解析（从 pos 起），失败返回 -1。
    long parse_cjk_number(const std::string& s, size_t& pos) {
        if (pos >= s.size()) return -1;
        // 阿拉伯数字
        if (s[pos] >= '0' && s[pos] <= '9') {
            long v = 0;
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
                v = v * 10 + (s[pos] - '0');
                if (v > 100000000) return -1;
                ++pos;
            }
            return v;
        }
        long total = 0, cur = 0;
        bool any = false;
        while (pos < s.size()) {
            const size_t at = pos;
            const unsigned long cp = utf8_next(s, pos);
            long digit = -1, unit = 0;
            switch (cp) {
                case 0x96F6: case 0x3007: digit = 0; break;      // 零 〇
                case 0x4E00: digit = 1; break;                    // 一
                case 0x4E8C: case 0x4E24: case 0x5169: digit = 2; break;  // 二 两 兩
                case 0x4E09: digit = 3; break;                    // 三
                case 0x56DB: digit = 4; break;                    // 四
                case 0x4E94: digit = 5; break;                    // 五
                case 0x516D: digit = 6; break;                    // 六
                case 0x4E03: digit = 7; break;                    // 七
                case 0x516B: digit = 8; break;                    // 八
                case 0x4E5D: digit = 9; break;                    // 九
                case 0x5341: unit = 10; break;                    // 十
                case 0x767E: unit = 100; break;                   // 百
                case 0x5343: unit = 1000; break;                  // 千
                default: break;
            }
            if (digit >= 0) {
                cur = digit;
                any = true;
                continue;
            }
            if (unit > 0) {
                // 首位单位（十二 / 十五）：隐含 1
                total += (cur == 0 ? 1 : cur) * unit;
                cur = 0;
                any = true;
                continue;
            }
            pos = at;   // 回退到未消费的字符
            break;
        }
        if (!any) return -1;
        return total + cur;
    }

    long parse_roman(const std::string& s, size_t& pos) {
        auto digit_of = [](char c) -> long {
            switch (c) {
                case 'I': case 'i': return 1;
                case 'V': case 'v': return 5;
                case 'X': case 'x': return 10;
                case 'L': case 'l': return 50;
                case 'C': case 'c': return 100;
                case 'D': case 'd': return 500;
                case 'M': case 'm': return 1000;
                default: return 0;
            }
        };
        long total = 0, prev = 0;
        size_t n = 0;
        while (pos < s.size()) {
            const long d = digit_of(s[pos]);
            if (d == 0) break;
            total += (d > prev) ? (d - 2 * prev) : d;   // 减法对（IV/IX/XL…）
            prev = d;
            ++pos;
            ++n;
        }
        if (n == 0) return -1;
        return total;
    }

    struct HeadingMatch {
        bool hit = false;
        int level = 1;        // 0 = 卷/部/篇/序章类；1 = 章/节/回
        long number = 0;      // 0 = 无编号
        std::string title;    // 已按字节预算截断
    };

    // 章节标题行判定。规则（与「用户可关/可改」口径一致）：
    //   * 行首无空白、行尾无句读标点、整行 ≤ 40 码点；
    //   * 中文族：第 + 数字 + 章/节/回/卷/篇/集/话/折/部/幕；或序章/楔子/前言/后记/尾声/番外…
    //   * 英文族：Chapter N / Ch. N / Part N / Prologue / Epilogue / Afterword / Foreword。
    HeadingMatch match_heading(const std::string& raw) {
        HeadingMatch m;
        const std::string line = raw;
        if (line.empty()) return m;
        if (count_codepoints(line) > TXT_MAX_HEADING_CHARS) return m;

        // 行尾标点 = 正文被硬换行拆出的句子，不是标题
        static const char* const kBadTail[] = {
            "。", "！", "？", "，", "；", "：", "…", "、", "」", "”", "』", ")",
        };
        for (const char* tail : kBadTail) {
            const size_t n = std::strlen(tail);
            if (line.size() >= n && line.compare(line.size() - n, n, tail) == 0) return m;
        }

        // 中文编号族
        if (line.size() >= 3 && line.compare(0, 3, "第") == 0) {   // 「第」3 字节
            size_t pos = 3;
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
            const long num = parse_cjk_number(line, pos);
            if (num < 0) return m;
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
            static const struct { const char* unit; int level; } kUnits[] = {
                { "卷", 0 }, { "部", 0 }, { "篇", 0 }, { "集", 0 }, { "幕", 0 },
                { "章", 1 }, { "节", 1 }, { "回", 1 }, { "话", 1 }, { "話", 1 }, { "折", 1 },
            };
            for (const auto& u : kUnits) {
                const size_t n = std::strlen(u.unit);
                if (pos + n <= line.size() && line.compare(pos, n, u.unit) == 0) {
                    m.hit = true;
                    m.level = u.level;
                    m.number = num;
                    m.title = bookutil::utf8_clip(line, TXT_LABEL_CLIP_BYTES);
                    return m;
                }
            }
            return m;
        }

        // 「卷一」「卷 1」「部一」「篇1」「集一」：卷/部/篇/集 + 编号，没有「第」。
        // 只在单元字紧跟编号时成立，所以「卷曲的头发」「音乐会现场」这类正文
        // 因为紧跟的不是数字而直接落回正文（上面的行尾句读校验也仍然生效）。
        {
            static const struct { const char* unit; int level; } kPrefixUnits[] = {
                { "\xE5\x8D\xB7", 0 },   // 卷
                { "\xE9\x83\xA8", 0 },   // 部
                { "\xE7\xAF\x87", 0 },   // 篇
                { "\xE9\x9B\x86", 0 },   // 集
            };
            for (const auto& u : kPrefixUnits) {
                const size_t n = std::strlen(u.unit);
                if (line.size() < n || line.compare(0, n, u.unit) != 0) continue;
                size_t pos = n;
                while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
                const long num = parse_cjk_number(line, pos);
                if (num < 0) return m;
                m.hit = true;
                m.level = u.level;
                m.number = num;
                m.title = bookutil::utf8_clip(line, TXT_LABEL_CLIP_BYTES);
                return m;
            }
        }

        // 中文序章族（无编号）
        static const char* const kCjkSpecials[] = {
            "序章", "序言", "序幕", "楔子", "引子", "前言", "后记", "後記", "尾声",
            "尾聲", "终章", "終章", "番外", "结局", "結局", "大结局",
        };
        for (const char* s : kCjkSpecials) {
            const size_t n = std::strlen(s);
            if (line.compare(0, n, s) == 0) {
                m.hit = true;
                m.level = 0;
                m.title = bookutil::utf8_clip(line, TXT_LABEL_CLIP_BYTES);
                return m;
            }
        }

        // 英文族
        const std::string low = bookutil::ascii_lower(line);
        auto starts = [&](const char* w) {
            const size_t n = std::strlen(w);
            return low.size() >= n && low.compare(0, n, w) == 0;
        };
        auto word_end = [&](size_t from) {
            while (from < low.size() &&
                   (std::isalpha(static_cast<unsigned char>(low[from])) || low[from] == '.'))
                ++from;
            return from;
        };
        if (starts("chapter") || starts("ch.")) {
            size_t pos = word_end(0);
            while (pos < low.size() && (low[pos] == ' ' || low[pos] == '\t')) ++pos;
            long num = parse_cjk_number(line, pos);
            if (num < 0) num = parse_roman(line, pos);
            if (num <= 0) return m;   // 无编号（"Chapter of my life"）判正文
            m.hit = true;
            m.level = 1;
            m.number = num < 0 ? 0 : num;
            m.title = bookutil::utf8_clip(line, TXT_LABEL_CLIP_BYTES);
            return m;
        }
        if (starts("part ") || starts("book ")) {
            size_t pos = word_end(0);
            while (pos < low.size() && (low[pos] == ' ' || low[pos] == '\t')) ++pos;
            long num = parse_cjk_number(line, pos);
            if (num < 0) num = parse_roman(line, pos);
            m.hit = true;
            m.level = 0;
            m.number = num < 0 ? 0 : num;
            m.title = bookutil::utf8_clip(line, TXT_LABEL_CLIP_BYTES);
            return m;
        }
        static const char* const kEnSpecials[] = {
            "prologue", "epilogue", "afterword", "foreword", "interlude", "preface",
        };
        for (const char* w : kEnSpecials) {
            if (starts(w)) {
                m.hit = true;
                m.level = 0;
                m.title = bookutil::utf8_clip(line, TXT_LABEL_CLIP_BYTES);
                return m;
            }
        }
        return m;
    }

    // ---- 标题候选闸（第一遍把绝大多数正文行挡在解码之外） ----
    //
    // match_heading 的每个接受分支都有两条共同特征：行首（去掉空白后）是固定字符
    // ——「第」/ 卷部篇集 / 序章族首字 / 英文族首字母；行尾不是句读标点。这两条
    // 用几个原始字节就能判定，省掉整行解码 + trim + 码点计数：38MB 正文有几十万行，
    // 逐行解码是旧实现开书耗时里除第二遍整文件读之外的第二块开销。
    // 闸只做「排除」——通过闸的行仍走完整 match_heading 判定，所以闸偏宽只会慢，不会漏判。
    // 字节表同时给 UTF-8 与 GBK 两套：混合编码文件（坏字节块降级 ACP）两种编码可能并存。

    // 首字符候选的两字节前缀（UTF-8 / GBK）
    static const uint16_t kHeadPrefix[] = {
        0xE7AC, 0xB5DA,   // 第
        0xE58D, 0xBEED,   // 卷
        0xE983, 0xB2BF,   // 部
        0xE7AF, 0xC6AA,   // 篇
        0xE99B, 0xBCAF,   // 集
        0xE5BA, 0xD0F2,   // 序
        0xE6A5, 0xD0A8,   // 楔
        0xE5BC, 0xD2FD,   // 引
        0xE589, 0xC7B0,   // 前
        0xE590, 0xBAF3,   // 后
        0xE5BE, 0xE1E1,   // 後
        0xE5B0, 0xCEB2,   // 尾
        0xE7BB, 0xD6D5,   // 终
        0xE7B5, 0xBD4B,   // 終
        0xE795, 0xB7AC,   // 番
        0xE7BB, 0xBDE1,   // 结
        0xE7B5, 0xBD59,   // 結
        0xE5A4, 0xB4F3,   // 大
    };

    // 首字符候选的 UTF-16 码元
    static const uint16_t kHeadUnit[] = {
        0x7B2C, 0x5377, 0x90E8, 0x7BC7, 0x96C6, 0x5E8F, 0x6954, 0x5F15, 0x524D,
        0x540E, 0x5F8C, 0x5C3E, 0x7EC8, 0x7D42, 0x756A, 0x7ED3, 0x7D50, 0x5927,
    };

    // 行尾句读（标题不会以这些收尾）的字节形态：a,b,c 三字节，c = 0 表示两字节，
    // b = 0 表示单字节。
    struct TailBytes { unsigned char a, b, c; };
    static const TailBytes kBadTailBytes[] = {
        {0xE3, 0x80, 0x82}, {0xA1, 0xA3, 0x00},   // 。 
        {0xEF, 0xBC, 0x81}, {0xA3, 0xA1, 0x00},   // ！
        {0xEF, 0xBC, 0x9F}, {0xA3, 0xBF, 0x00},   // ？
        {0xEF, 0xBC, 0x8C}, {0xA3, 0xAC, 0x00},   // ，
        {0xEF, 0xBC, 0x9B}, {0xA3, 0xBB, 0x00},   // ；
        {0xEF, 0xBC, 0x9A}, {0xA3, 0xBA, 0x00},   // ：
        {0xE2, 0x80, 0xA6}, {0xA1, 0xAD, 0x00},   // …
        {0xE3, 0x80, 0x81}, {0xA1, 0xA2, 0x00},   // 、
        {0xE3, 0x80, 0x8D}, {0xA1, 0xB9, 0x00},   // 」
        {0xE2, 0x80, 0x9D}, {0xA1, 0xB1, 0x00},   // ”
        {0xE3, 0x80, 0x8F}, {0xA1, 0xBB, 0x00},   // 』
        {0x29, 0x00, 0x00},                       // )
    };

    static const uint16_t kBadTailUnit[] = {
        0x3002, 0xFF01, 0xFF1F, 0xFF0C, 0xFF1B, 0xFF1A, 0x2026,
        0x3001, 0x300D, 0x201D, 0x300F, 0x0029,
    };

    inline bool ws_unit(uint16_t unit) {
        return unit == 0x0020 || (unit >= 0x0009 && unit <= 0x000D) || unit == 0x00A0 ||
               unit == 0x3000 || unit == 0x2002 || unit == 0x2003;
    }

    inline uint16_t read_unit(const uint8_t* p, TxtEnc enc) {
        return enc == TxtEnc::Utf16Le ? static_cast<uint16_t>(p[0] | (p[1] << 8))
                                      : static_cast<uint16_t>((p[0] << 8) | p[1]);
    }

    inline bool head_prefix_allowed(unsigned char a, unsigned char b) {
        const uint16_t key = static_cast<uint16_t>((a << 8) | b);
        for (uint16_t v : kHeadPrefix)
            if (v == key) return true;
        return false;
    }

    inline bool head_unit_allowed(uint16_t unit) {
        for (uint16_t v : kHeadUnit)
            if (v == unit) return true;
        return false;
    }

    // 英文族（chapter / part / book / prologue / epilogue / afterword / foreword /
    // interlude / preface）的首字母，大小写都认。
    inline bool en_head_allowed(unsigned char c) {
        return c == 'c' || c == 'C' || c == 'p' || c == 'P' || c == 'b' || c == 'B' ||
               c == 'e' || c == 'E' || c == 'a' || c == 'A' || c == 'f' || c == 'F' ||
               c == 'i' || c == 'I';
    }

    // 行首（去空白后）是否落在候选集内。
    bool heading_prefix_allowed(const uint8_t* p, size_t n, TxtEnc enc) {
        if (enc == TxtEnc::Utf16Le || enc == TxtEnc::Utf16Be) {
            size_t i = 0;
            while (i + 1 < n) {
                const uint16_t unit = read_unit(p + i, enc);
                if (!ws_unit(unit)) {
                    if (unit < 0x80) return en_head_allowed(static_cast<unsigned char>(unit));
                    return head_unit_allowed(unit);
                }
                i += 2;
            }
            return false;
        }
        size_t i = 0;
        while (i < n) {
            const unsigned char c = p[i];
            if (c == 0x20 || (c >= 0x09 && c <= 0x0D)) { ++i; continue; }
            if (c == 0xA1 && i + 1 < n && p[i + 1] == 0xA1) { i += 2; continue; }   // GBK 全角空格
            if (c == 0xE3 && i + 2 < n && p[i + 1] == 0x80 && p[i + 2] == 0x80) { i += 3; continue; }
            if (c == 0xC2 && i + 1 < n && p[i + 1] == 0xA0) { i += 2; continue; }
            if (c == 0xE2 && i + 2 < n && p[i + 1] == 0x80 &&
                (p[i + 2] == 0x82 || p[i + 2] == 0x83)) { i += 3; continue; }
            if (c < 0x80) return en_head_allowed(c);
            if (i + 1 >= n) return false;
            return head_prefix_allowed(c, p[i + 1]);
        }
        return false;
    }

    // 行尾（去空白后）是否不是句读。
    bool heading_tail_allowed(const uint8_t* p, size_t n, TxtEnc enc) {
        if (enc == TxtEnc::Utf16Le || enc == TxtEnc::Utf16Be) {
            size_t end = n & ~size_t(1);
            while (end >= 2 && ws_unit(read_unit(p + end - 2, enc))) end -= 2;
            if (end < 2) return true;
            const uint16_t unit = read_unit(p + end - 2, enc);
            for (uint16_t bad : kBadTailUnit)
                if (unit == bad) return false;
            return true;
        }
        size_t end = n;
        while (end > 0 && (p[end - 1] == 0x20 || (p[end - 1] >= 0x09 && p[end - 1] <= 0x0D)))
            --end;
        for (const TailBytes& t : kBadTailBytes) {
            const size_t len = t.c != 0 ? 3 : (t.b != 0 ? 2 : 1);
            if (end < len) continue;
            const uint8_t* tail = p + end - len;
            const uint8_t want[3] = {t.a, t.b, t.c};
            bool same = true;
            for (size_t k = 0; k < len; ++k) {
                if (tail[k] != want[k]) { same = false; break; }
            }
            if (same) return false;
        }
        return true;
    }

} // anonymous namespace

// ==================== Impl ====================

struct TextBook::Impl {
    struct ChunkIndex {
        uint64_t offset = 0;
        uint64_t length = 0;
        std::string label;
        int chapter = -1;      // 所属章节下标；-1 = 章节之前的前置块
    };
    struct ChapterIndex {
        uint64_t offset = 0;   // 章节标题行的源字节偏移
        std::string title;
        int level = 1;         // 0 = 卷/序章；1 = 章
        int first_chunk = 0;   // 章节首个块下标（长章续块共享同一章节）
    };

    std::string book_path;
    std::string current_dir;
    // 内存来源背衬：非空表示本书从缓冲解析，块内容一律从这里取（不再碰磁盘）。
    std::shared_ptr<const std::vector<std::uint8_t>> mem;
    std::string title;
    TxtEnc enc = TxtEnc::Utf8;
    std::vector<ChunkIndex> chunks;        // 块字节区间 + 目录标签（惰性取块）
    std::vector<ChapterIndex> chapters;    // 章节索引（误判闸不通过时为空）
    OCFPackage package;
    std::vector<OCFRef> spine;
    // 字数惰性统计（首次 get_total_words 计算后缓存；不参与 load 热路径）
    size_t total_words = 0;
    bool words_computed = false;
    // B6：最近一次 load 失败类别与可展示文案（成功后清空）。
    std::string error;
    LoadErrorKind error_kind = LoadErrorKind::None;

    mutable std::mutex mtx;
    // load() 成功置位；clear() 复位（未 load 实例 format_info 返回空）。
    bool loaded = false;
    // 渲染后 HTML 有界 LRU（#cN → 完整文档），章节惰性解析。
    mem::BoundedLruCache<std::string, std::string> html_cache{
        "txt-html", mem::policy::kTxtHtml, TXT_CACHE_ENTRIES};

    // 块字节读取：内存来源直接切片，路径来源维持既有的「按块重开文件」口径。
    bool read_bytes(uint64_t off, uint64_t len, std::vector<std::uint8_t>& out) const {
        out.clear();
        if (len == 0) return true;
        if (mem) {
            if (off > mem->size() || len > mem->size() - off) return false;
            out.assign(mem->begin() + static_cast<std::ptrdiff_t>(off),
                       mem->begin() + static_cast<std::ptrdiff_t>(off + len));
            return true;
        }
        std::ifstream cf(bookutil::os_path(book_path), std::ios::binary);
        if (!cf) return false;
        cf.seekg(static_cast<std::streamoff>(off), std::ios::beg);
        out.resize(static_cast<size_t>(len));
        cf.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(len));
        if (static_cast<uint64_t>(cf.gcount()) != len) { out.clear(); return false; }
        return true;
    }

    void clear() {
        book_path.clear();
        current_dir.clear();
        mem.reset();
        title.clear();
        chunks.clear();
        chapters.clear();
        package = OCFPackage();
        spine.clear();
        error.clear();
        error_kind = LoadErrorKind::None;
        total_words = 0;
        words_computed = false;
        html_cache.clear();
        loaded = false;
    }
};

TextBook::TextBook() : impl(std::make_unique<Impl>()) {}
TextBook::~TextBook() = default;

// ==================== 加载（流式建索引，不保留正文） ====================

namespace {

// 第一遍：按原始字节扫行，只把「行首落在候选集、行尾不是句读」的行解码判定，
// 产出「标题行行首绝对偏移 + 标题 + 层级 + 编号」。
//
// 记录绝对偏移是本轮改造的关键：旧实现第一遍只记全局行号，第二遍必须把整个文件
// 再读一遍、逐字节找行尾才能把行号换算成偏移。记下偏移后第二遍整文件读被取消，
// 切块只需在切点附近读窗口（见 LineCutter）。
struct HeadingLine {
    uint64_t offset = 0;   // 标题行行首的源文件字节偏移
    std::string title;
    int level = 1;
    long number = 0;
};

// 把一行原始字节解码、去行尾 CR、去首尾空白后跑完整标题判定。
void add_heading_line(const uint8_t* p, size_t n, TxtEnc enc, uint64_t offset,
                      std::vector<HeadingLine>& out) {
    if (out.size() >= TXT_MAX_CHAPTERS) return;
    const std::vector<uint8_t> raw(p, p + n);
    std::string line = decode_range(raw, enc);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const HeadingMatch m = match_heading(trim_line(line));
    if (m.hit) out.push_back({offset, m.title, m.level, m.number});
}

// 扫全文找标题行；返回是否读到文件。
bool scan_heading_lines(ByteSource& src, uint64_t start, TxtEnc enc,
                        std::vector<HeadingLine>& out) {
    if (!src.ok()) return false;
    uint64_t read_pos = start;
    std::vector<uint8_t> carry;
    carry.reserve(TXT_READ_BLOCK + 4096);
    std::vector<uint8_t> block(TXT_READ_BLOCK);
    const bool wide = enc == TxtEnc::Utf16Le || enc == TxtEnc::Utf16Be;
    uint64_t carry_abs = start;   // carry[0] 的绝对偏移
    size_t line_begin = 0;        // carry 内当前行起点
    bool eof = false;
    for (;;) {
        if (!eof) {
            const size_t got = src.read(read_pos, block.data(), block.size());
            if (got) {
                carry.insert(carry.end(), block.begin(), block.begin() + got);
                read_pos += got;
            } else {
                eof = true;
            }
        }
        size_t scan = line_begin;
        for (;;) {
            const size_t nl = find_newline(carry.data() + scan, carry.size() - scan, enc,
                                           even_offset(carry_abs + scan, start));
            if (nl == std::string::npos) break;
            const size_t line_end = scan + nl;
            if (line_end > line_begin) {
                const uint8_t* p = carry.data() + line_begin;
                const size_t n = line_end - line_begin;
                if (heading_prefix_allowed(p, n, enc) && heading_tail_allowed(p, n, enc))
                    add_heading_line(p, n, enc, carry_abs + line_begin, out);
            }
            const size_t nl_len = newline_len_at(carry.data() + line_end,
                                                 carry.size() - line_end, enc,
                                                 even_offset(carry_abs + line_end, start));
            line_begin = line_end + (nl_len ? nl_len : 1);
            scan = line_begin;
        }
        if (eof) break;
        if (line_begin) {
            carry.erase(carry.begin(), carry.begin() + static_cast<std::ptrdiff_t>(line_begin));
            carry_abs += line_begin;
            line_begin = 0;
        }
        // 无换行的超长行：先挡内存增长（该行远超标题长度上限，不必再比对）。
        // 宽字符保留偶数字节，免得下一行的码元对齐被破坏。
        if (carry.size() > TXT_LONG_LINE_BYTES) {
            size_t drop = carry.size();
            if (wide && (drop & 1u)) --drop;
            carry_abs += drop;
            carry.erase(carry.begin(), carry.begin() + static_cast<std::ptrdiff_t>(drop));
            line_begin = 0;
        }
    }
    if (line_begin < carry.size()) {
        const uint8_t* p = carry.data() + line_begin;
        const size_t n = carry.size() - line_begin;
        if (heading_prefix_allowed(p, n, enc) && heading_tail_allowed(p, n, enc))
            add_heading_line(p, n, enc, carry_abs + line_begin, out);
    }
    return true;
}

// 目录可信判定（误判闸）。两条证据任一成立即信任：
//   ① 序列证据：各层（卷/部/篇/集 与 章/节/回）的编号都从 1 起、逐个 +1 连续递增；
//   ② 数量证据：识别条数 ≥ TXT_MIN_CHAPTERS，且编号只在卷内重编号处回退。
// 判据为什么是这个形状：原先只有②。条数是用数量代替证据——正文里偶然冒出
// 一行「第一章…」时靠条数把它淹掉，可真实目录的编号本身就从 1 连续长上去，
// 那才是直接证据；于是短篇小说/节选/笔记（1–4 章）只要能证明序列完整就认，
// 而数量下限保留为长文件的兜底（长文件偶有跳号或缺章仍能出目录）。
// 反例口径：编号不从 1 起、跳号、回退到 1..3 之外，都不算序列证据。
bool chapter_toc_trusted(const std::vector<HeadingLine>& lines) {
    if (lines.empty()) return false;
    // 层级 0 = 卷/部/篇/集，层级 1 = 章/节/回：各走各的序列。
    long prev[2] = {0, 0};
    bool consecutive = true;
    int numbered = 0;
    int violations = 0;
    for (const auto& h : lines) {
        if (h.number <= 0) continue;
        const int level = h.level == 0 ? 0 : 1;
        const long last = prev[level];
        ++numbered;
        if (last == 0) {
            if (h.number != 1) consecutive = false;            // 不从 1 起
        } else if (h.number == last + 1) {
            // 连续递增：序列证据的正常形态
        } else if (h.number >= 1 && h.number <= 3 && last >= 3) {
            // 卷内重新编号（新卷从第一章起）：允许，但不算连续
            consecutive = false;
        } else {
            consecutive = false;                                // 跳号或回退
            if (h.number < last && h.number > 3) ++violations;
        }
        prev[level] = h.number;
    }
    if (numbered == 0) return true;          // 全是「序章/楔子」类无编号标题
    if (consecutive) return true;            // ① 序列证据成立
    if (lines.size() < TXT_MIN_CHAPTERS) return false;   // ② 数量证据
    const int allowance = std::max<int>(3, numbered / 10);
    return violations <= allowance;
}

} // anonymous namespace

bool TextBook::load(const bookio::Source& source) {
    const bool from_mem = source.has_memory();
    if (!from_mem && !source.has_path()) {
        impl->error_kind = LoadErrorKind::UnsupportedInMemory;
        return false;
    }
    const std::string path8 = from_mem ? source.name_hint() : source.path();
    std::lock_guard<std::mutex> lk(impl->mtx);
    impl->clear();   // 已持 impl->mtx，直接清 Impl（公共 clear() 会重复加锁）
    if (!from_mem && path8.empty()) {
        impl->error = "文件路径为空";
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    // 内存来源：不落盘、不留路径；book_path 保持空，块内容一律走 impl->mem。
    impl->book_path = from_mem ? std::string() : path8;
    if (from_mem) impl->mem = source.memory_ref();
    if (!from_mem) {
        const size_t slash = path8.find_last_of("/\\");
        impl->current_dir = (slash != std::string::npos)
            ? path8.substr(0, slash + 1) : "./";
    }

    uint64_t fsz = 0;
    if (from_mem) {
        fsz = static_cast<uint64_t>(source.size());
    } else {
        std::ifstream f(bookutil::os_path(path8), std::ios::binary | std::ios::ate);
        if (!f) {
            impl->error = "无法打开文本文件（不存在或没有读取权限）：" + path8;
            impl->error_kind = LoadErrorKind::NotFound;
            return false;
        }
        const std::streamoff probe = f.tellg();
        if (probe < 0) {   // 不再设整文件大小上限（按需加载口径）
            impl->error = "无法读取文件大小（文件可能被占用或读取失败）";
            impl->error_kind = LoadErrorKind::Io;
            return false;
        }
        fsz = static_cast<uint64_t>(probe);
    }
    ByteSource src(from_mem ? source.memory_ref() : nullptr, path8);
    if (!src.ok()) {
        impl->error = "无法读取文本来源";
        impl->error_kind = LoadErrorKind::Io;
        return false;
    }

    // ---- 编码探测（读头部，不整册读入） ----
    uint64_t index_start = 0;
    {
        const size_t headWant = static_cast<size_t>(
            std::min<uint64_t>(fsz, 64u * 1024u));
        std::vector<uint8_t> head(headWant);
        if (headWant) {
            const size_t got = src.read(0, head.data(), headWant);
            head.resize(got);
        }
        if (head.size() >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF) {
            impl->enc = TxtEnc::Utf8;
            index_start = 3;
        } else if (head.size() >= 2 && head[0] == 0xFF && head[1] == 0xFE) {
            impl->enc = TxtEnc::Utf16Le;
            index_start = 2;
        } else if (head.size() >= 2 && head[0] == 0xFE && head[1] == 0xFF) {
            impl->enc = TxtEnc::Utf16Be;
            index_start = 2;
        } else {
            // 无 BOM：头部严格 UTF-8 校验，通过则 UTF-8，否则按 ACP（分块回退）。
            bool strict_utf8 = false;
            if (!head.empty()) {
                strict_utf8 = !plat::utf8_to_utf16(
                    reinterpret_cast<const char*>(head.data()), head.size()).empty();
            }
            impl->enc = strict_utf8 ? TxtEnc::Utf8 : TxtEnc::Acp;
        }
    }

    openstage::mark_unpacked();   // 解包段：文件已打开 + 编码判定完成，以下进入章节扫描
    // 标题 = 文件名（去扩展名）
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    if (name.empty()) name = "未命名";   // 内存来源可能没有 name_hint
    impl->title = name;

    // ---- 第一遍：章节标题扫描（误判闸不通过则丢弃，退回定长分块） ----
    std::vector<HeadingLine> headings;
    if (!scan_heading_lines(src, index_start, impl->enc, headings) ||
        !chapter_toc_trusted(headings)) {
        headings.clear();
    }

    // ---- 切块：章节起点直接取第一遍记下的偏移，续块只在切点附近读窗口对齐 ----
    const uint64_t file_size = fsz;
    LineCutter cutter(src, file_size, index_start, impl->enc);

    auto push_chunk = [&](uint64_t from, uint64_t upto, int chapter) {
        if (upto <= from) return;
        std::string label;
        if (chapter >= 0 && static_cast<size_t>(chapter) < impl->chapters.size())
            label = impl->chapters[static_cast<size_t>(chapter)].title;
        else
            label = "第 " + std::to_string(impl->chunks.size() + 1) + " 部分";
        impl->chunks.push_back({from, upto - from, std::move(label), chapter});
    };

    uint64_t chunk_start = index_start;   // 当前块起点
    int cur_chapter = -1;
    size_t next_heading = 0;
    for (;;) {
        const bool has_chapter = next_heading < headings.size();
        const uint64_t limit = has_chapter ? headings[next_heading].offset : file_size;

        // 长章（或未识别出章节时的定长分块）：每 ≥ TXT_CHUNK_TARGET 在行边界切一次。
        // 目标点之后的第一个行尾就是切点；找不到行尾且区间长过硬上限时按目标点强制切。
        while (limit > chunk_start && limit - chunk_start > TXT_CHUNK_TARGET) {
            const uint64_t target = chunk_start + TXT_CHUNK_TARGET;
            const uint64_t search_hi = std::min<uint64_t>(limit, target + TXT_CHUNK_HARD_CAP);
            uint64_t cut = cutter.line_end_after(target, search_hi);
            if (cut == kNoCut) {
                // 一整段都没有换行（二进制或排版异常）：块长还在硬上限内就整段成块，
                // 超过硬上限则按目标点强制切，避免出现数百 KB 的巨块。
                if (limit - chunk_start <= TXT_CHUNK_HARD_CAP) break;
                cut = cutter.aligned_cut(target);
            }
            if (cut <= chunk_start || cut > limit) break;
            push_chunk(chunk_start, cut, cur_chapter);
            chunk_start = cut;
        }
        if (!has_chapter) {
            push_chunk(chunk_start, file_size, cur_chapter);
            break;
        }

        // 章节起点成为新块起点；距上一块起点不足 TXT_CHUNK_MIN 时并入当前块（避免碎块）
        const uint64_t offset = headings[next_heading].offset;
        if (offset >= chunk_start && offset - chunk_start >= TXT_CHUNK_MIN) {
            push_chunk(chunk_start, offset, cur_chapter);
            chunk_start = offset;
        }
        Impl::ChapterIndex ch;
        ch.offset = offset;
        ch.title = headings[next_heading].title;
        ch.level = headings[next_heading].level;
        ch.first_chunk = static_cast<int>(impl->chunks.size());
        impl->chapters.push_back(std::move(ch));
        cur_chapter = static_cast<int>(impl->chapters.size()) - 1;
        ++next_heading;
    }


    if (impl->chunks.empty()) {
        // 全空文件：保留一个空块，get_string 渲染 <p></p>
        impl->chunks.push_back({0, 0, "第 1 部分", -1});
    }

    // OCF/spine/toc
    impl->package.rootfile = path8;
    impl->package.opf_dir = impl->current_dir;
    impl->package.version = "TXT";
    impl->package.meta["dc:title"] = impl->title;

    OCFItem main_item;
    main_item.id = "txt_main";
    main_item.href = name + ".txt";
    main_item.media_type = "text/plain";
    impl->package.manifest.push_back(main_item);

    for (size_t i = 0; i < impl->chunks.size(); ++i) {
        const std::string id = "c" + std::to_string(i + 1);

        OCFItem it;
        it.id = id;
        it.href = "#" + id;
        it.media_type = "text/html";
        impl->package.manifest.push_back(it);

        OCFRef ref;
        ref.idref = id;
        ref.href = "#" + id;
        ref.linear = "yes";
        impl->spine.push_back(ref);
        impl->package.spine.push_back(ref);
    }

    if (impl->chapters.empty()) {
        // 未识别出章节：逐块目录（行为与旧版一致）
        for (size_t i = 0; i < impl->chunks.size(); ++i) {
            OCFNavPoint nav;
            nav.label = impl->chunks[i].label;
            nav.href = "#c" + std::to_string(i + 1);
            nav.order = 0;
            impl->package.toc.push_back(nav);
        }
    } else {
        // 章节前的正文（书名页/前言）：补一条指向首块的目录项
        if (impl->chapters.front().first_chunk > 0) {
            OCFNavPoint nav;
            nav.label = "正文开头";
            nav.href = "#c1";
            nav.order = 0;
            impl->package.toc.push_back(nav);
        }
        for (const auto& ch : impl->chapters) {
            OCFNavPoint nav;
            nav.label = ch.title;
            nav.href = "#c" + std::to_string(ch.first_chunk + 1);
            nav.order = ch.level;
            impl->package.toc.push_back(nav);
        }
    }
    impl->package.toc_path = "#toc";
    booktoc::resolve_targets(impl->package.toc, impl->package.spine);
    impl->loaded = true;
    return true;
}

std::string TextBook::get_error() {
    std::lock_guard<std::mutex> lk(impl->mtx);
    return impl->error;
}

LoadErrorKind TextBook::load_error_kind() const {
    std::lock_guard<std::mutex> lk(impl->mtx);
    return impl->error_kind;
}

// ==================== Book 接口 ====================

std::vector<uint8_t> TextBook::get_binary(std::string base_url, std::string url) {
    (void)base_url; (void)url;
    return {};   // 纯文本无外部资源
}

std::string TextBook::get_string(const std::string& path) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    // "#cN" → 第 N 块（完整 HTML 文档，与 DjVu 分页模式一致）
    if (path.compare(0, 2, "#c") == 0) {
        const std::string num = path.substr(2);
        if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos) {
            const unsigned idx = static_cast<unsigned>(std::atoi(num.c_str()));
            if (idx >= 1 && idx <= impl->chunks.size()) {
                const std::string cache_key = std::to_string(idx);
                std::string cached;
                if (impl->html_cache.get(cache_key, cached)) return cached;

                const Impl::ChunkIndex& ci = impl->chunks[idx - 1];
                std::string body;
                if (ci.length > 0) {
                    std::vector<uint8_t> raw;
                    if (impl->read_bytes(ci.offset, ci.length, raw)) {
                            const std::string utf8 = decode_range(raw, impl->enc);
                            body.reserve(utf8.size() + 32);
                            size_t start = 0;
                            while (start < utf8.size()) {
                                size_t e = utf8.find('\n', start);
                                if (e == std::string::npos) e = utf8.size();
                                size_t e2 = e;
                                if (e2 > start && utf8[e2 - 1] == '\r') --e2;
                                if (e2 > start) {
                                    body += "<p>";
                                    bookutil::append_escaped_html(
                                        body, utf8.substr(start, e2 - start));
                                    body += "</p>\n";
                                }
                                start = e + 1;
                            }
                    }
                }
                if (body.empty()) body = "<p></p>";

                std::string html =
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
                    // 不写 max-width：版心宽由用户设置 document_width 决定，
                    // 这里再压一个 48em 会让用户把宽度调大也看不出反应。
                    "body{margin:1em auto;}"
                    "p{margin:0.35em 0;}</style></head><body>";
                html += body;
                html += "</body></html>";
                impl->html_cache.put(cache_key, html, html.size());
                return html;
            }
        }
    }
    return "";
}

// SIMP-30 §3：全文搜索/字数走这里，不再经 get_string 构造渲染用 HTML。
// 两点收益：① 不把每章 HTML 塞进 12 条的阅读用 LRU（全书扫几千章时会把
// 正文缓存整片挤掉）；② 少一次转义 + 拼接。
// 输出必须与 booktext::from_html(get_string(...)) 逐字节一致（test_book_plain_text
// 锁死）：get_string 把每个非空行包成 "<p>行</p>\n"，而 from_html 把 <p> 边界折成
// 一个段落分隔 '\n'，所以这里逐非空行输出、行间用一个 '\n' 连接、段内空白折叠、
// 首尾不留空格。
std::string TextBook::get_plain_text(int spine) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    const int idx = spine + 1;   // spine 下标 0 对应 "#c1"
    if (idx < 1 || static_cast<size_t>(idx) > impl->chunks.size()) return {};

    const Impl::ChunkIndex& ci = impl->chunks[static_cast<size_t>(idx - 1)];
    if (ci.length == 0) return {};

    std::vector<uint8_t> raw;
    if (!impl->read_bytes(ci.offset, ci.length, raw)) return {};

    const std::string utf8 = decode_range(raw, impl->enc);
    std::string plain;
    plain.reserve(utf8.size());
    size_t start = 0;
    while (start < utf8.size()) {
        size_t e = utf8.find('\n', start);
        if (e == std::string::npos) e = utf8.size();
        size_t e2 = e;
        if (e2 > start && utf8[e2 - 1] == '\r') --e2;
        std::string line;
        line.reserve(e2 - start);
        bool last_space = true;
        for (size_t i = start; i < e2; ++i) {
            const char c = utf8[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                if (!last_space) { line += ' '; last_space = true; }
            } else {
                line += c;
                last_space = false;
            }
        }
        while (!line.empty() && line.back() == ' ') line.pop_back();
        if (!line.empty()) {
            if (!plain.empty()) plain += '\n';
            plain += line;
        }
        start = e + 1;
    }
    return plain;
}

std::string TextBook::get_book_path() { std::lock_guard<std::mutex> lk(impl->mtx); return impl->book_path; }
std::string TextBook::get_current_dir() { std::lock_guard<std::mutex> lk(impl->mtx); return impl->current_dir; }
std::string TextBook::get_title() { std::lock_guard<std::mutex> lk(impl->mtx); return impl->title; }
std::string TextBook::get_author() { return {}; }
std::string TextBook::get_version() { return "TXT"; }

size_t TextBook::get_total_words() {
    // 锁内只取快照（块区间/编码/路径），读取与计数在锁外进行，
    // 避免字数统计长时间占锁拖慢 UI 的 get_string。
    std::vector<Impl::ChunkIndex> chunks;
    TxtEnc enc = TxtEnc::Utf8;
    std::string path;
    bool has_mem = false;
    {
        std::lock_guard<std::mutex> lk(impl->mtx);
        if (impl->words_computed) return impl->total_words;
        chunks = impl->chunks;
        enc = impl->enc;
        path = impl->book_path;
        has_mem = static_cast<bool>(impl->mem);
    }
    // 内存来源没有 book_path，但块内容可用 —— 以 impl->mem 是否存在作为第二判据。
    if ((path.empty() && !has_mem) || chunks.empty()) {
        std::lock_guard<std::mutex> lk(impl->mtx);
        impl->words_computed = true;
        return 0;
    }
    // 按块区间取字节并计数：不驻留正文，单块 ≤512KB，内存有界。
    // 内存来源走同一份 impl->mem 切片；路径来源仍按块重开文件。
    size_t total = 0;
    for (const auto& c : chunks) {
        if (c.length == 0) continue;
        std::vector<uint8_t> buf;
        if (!impl->read_bytes(c.offset, c.length, buf)) continue;
        total += bookword::count_text(decode_range(buf, enc));
    }
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (!impl->words_computed) {
        impl->total_words = total;
        impl->words_computed = true;
    }
    return impl->total_words;
}

std::vector<uint32_t> TextBook::get_chapter_text_sizes() {
    std::lock_guard<std::mutex> lk(impl->mtx);
    std::vector<uint32_t> out;
    out.reserve(impl->chunks.size());
    for (const auto& c : impl->chunks)
        out.push_back(static_cast<uint32_t>(std::min<uint64_t>(c.length, 0xFFFFFFFFu)));
    return out;
}

BookFormatInfo TextBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "TXT";
    info.features.push_back(bookfmt::kTextLayer);
    info.features.push_back(bookfmt::kReflow);
    info.features.push_back(bookfmt::kEncodingDetect);
    if (!impl->package.toc.empty()) {
        info.features.push_back(bookfmt::kOutline);
        bool deep = false;
        for (const auto& n : impl->package.toc) if (n.order > 0) { deep = true; break; }
        if (deep) info.features.push_back(bookfmt::kTocHierarchy);
    }
    if (!impl->title.empty()) info.features.push_back(bookfmt::kMetadata);
    const char* enc = "UTF-8";
    switch (impl->enc) {
        case TxtEnc::Utf8:    enc = "UTF-8";   break;
        case TxtEnc::Utf16Le: enc = "UTF-16LE"; break;
        case TxtEnc::Utf16Be: enc = "UTF-16BE"; break;
        case TxtEnc::Acp:     enc = "ACP";     break;
    }
    info.raw_info["encoding"] = enc;
    info.raw_info["chunk_count"] = std::to_string(impl->chunks.size());
    info.raw_info["chapter_count"] = std::to_string(impl->chapters.size());
    info.raw_info["toc_count"] = std::to_string(impl->package.toc.size());
    if (!impl->title.empty()) info.raw_info["title"] = impl->title;
    return info;
}

std::string TextBook::get_chapter_name_by_id(int spine_id) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (spine_id < 0 || static_cast<size_t>(spine_id) >= impl->chunks.size()) return "";
    const int chapter = impl->chunks[static_cast<size_t>(spine_id)].chapter;
    if (chapter >= 0 && static_cast<size_t>(chapter) < impl->chapters.size())
        return impl->chapters[static_cast<size_t>(chapter)].title;
    return impl->chunks[static_cast<size_t>(spine_id)].label;
}

const std::vector<OCFRef>& TextBook::get_spine() const { return impl->spine; }
const OCFPackage& TextBook::get_ocf_package() const { return impl->package; }

void TextBook::clear() { std::lock_guard<std::mutex> lk(impl->mtx); impl->clear(); }

std::string TextBook::resolve_path(std::string base_url, std::string href) {
    (void)href;
    return base_url;   // 纯文本无外部引用
}
