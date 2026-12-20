#include "TxtBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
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
//   现改为两遍扫描：
//   第一遍流式解码（按行边界切块解码，避免多字节字符跨块断裂），逐行识别章节
//   标题行，记录「全局行号 + 标题 + 层级 + 编号」；随后跑误判闸（条数 / 单调性）。
//   第二遍只按字节找行尾（不解码），在章节起点行处切块，块与章节一一对应，
//   长章超过软上限时再按行切成「续块」，续块沿用同一章节标题。
//   闸门不通过时退回原来的定长分块，行为与旧版一致。

namespace {

    constexpr size_t TXT_READ_BLOCK = 256 * 1024;      // 扫描读块
    constexpr size_t TXT_CHUNK_TARGET = 128 * 1024;    // 每块目标原始字节（软上限）
    constexpr size_t TXT_CHUNK_MIN = 512;              // 章节切分的最小块（防印刷版目录碎块）
    constexpr size_t TXT_CHUNK_HARD_CAP = 512 * 1024;  // 无换行超长行的强制切分上限
    constexpr size_t TXT_CACHE_BYTES = 16ull * 1024 * 1024;
    constexpr size_t TXT_CACHE_ENTRIES = 12;
    constexpr size_t TXT_MAX_CHAPTERS = 20000;         // 目录条数上限
    constexpr size_t TXT_MIN_CHAPTERS = 5;             // 长文件的条数兜底（见 chapter_toc_trusted）
    constexpr size_t TXT_MAX_HEADING_CHARS = 40;       // 标题行最多码点数
    constexpr size_t TXT_LABEL_CLIP_BYTES = 60;        // 目录标签字节预算

    enum class TxtEnc { Utf8, Utf16Le, Utf16Be, Acp };

    // ---- 行/编码工具 ----

    size_t newline_len_at(const std::vector<uint8_t>& buf, size_t pos, TxtEnc enc) {
        if (pos >= buf.size()) return 0;
        if (enc == TxtEnc::Utf16Le) {
            if ((pos & 1u) == 0 && pos + 1 < buf.size() && buf[pos] == 0x0A &&
                buf[pos + 1] == 0x00)
                return 2;
            return 0;
        }
        if (enc == TxtEnc::Utf16Be) {
            // 高字节在前：行尾必须从偶数字节起算，与 LE 分支同口径。
            // 若按 0x0A 所在的奇数字节定位，i + 2 会越过实际换行一个字节。
            if ((pos & 1u) == 0 && pos + 1 < buf.size() && buf[pos] == 0x00 &&
                buf[pos + 1] == 0x0A)
                return 2;
            return 0;
        }
        return buf[pos] == 0x0A ? 1 : 0;
    }

    // 从 from 起找行尾；返回行尾起点（换行符首字节），无则 npos。
    size_t find_newline(const std::vector<uint8_t>& buf, size_t from, TxtEnc enc) {
        for (size_t i = from; i < buf.size(); ++i) {
            if (newline_len_at(buf, i, enc) > 0) return i;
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

    // 在当前累积缓冲中找“最后一个换行”的切分位置（换行之后的偏移）；无则 npos。
    size_t last_newline_cut(const std::vector<uint8_t>& cur, TxtEnc enc) {
        for (size_t i = cur.size(); i-- > 0;) {
            if (newline_len_at(cur, i, enc) > 0) return i + newline_len_at(cur, i, enc);
        }
        return std::string::npos;
    }

    // 超长无换行行的强制切分对齐：UTF-8 回退到字符边界，UTF-16 对齐偶数字节。
    size_t aligned_force_cut(const std::vector<uint8_t>& cur, size_t want, TxtEnc enc) {
        size_t cut = std::min(want, cur.size());
        if (enc == TxtEnc::Utf16Le || enc == TxtEnc::Utf16Be) {
            cut &= ~size_t(1);
            if (cut == 0) cut = std::min<size_t>(2, cur.size());
            return cut;
        }
        while (cut > 0 && cut < cur.size() && (cur[cut] & 0xC0) == 0x80) --cut;
        if (cut == 0) cut = std::min<size_t>(1, cur.size());
        return cut;
    }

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
    bookutil::BoundedLruCache<std::string, std::string> html_cache{
        TXT_CACHE_BYTES, TXT_CACHE_ENTRIES};

    void clear() {
        book_path.clear();
        current_dir.clear();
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

// 第一遍：流式解码逐行识别章节标题，产出「全局行号 + 标题 + 层级 + 编号」。
struct HeadingLine {
    uint64_t line_no = 0;
    std::string title;
    int level = 1;
    long number = 0;
};

// 按行边界切段后解码，避免多字节字符跨块断裂；返回是否读到文件。
bool scan_heading_lines(const std::string& path8, uint64_t start, TxtEnc enc,
                        std::vector<HeadingLine>& out) {
    std::ifstream f(bookutil::os_path(path8), std::ios::binary);
    if (!f) return false;
    f.seekg(static_cast<std::streamoff>(start), std::ios::beg);
    std::vector<uint8_t> carry;
    std::vector<uint8_t> block(TXT_READ_BLOCK);
    uint64_t line_no = 0;
    for (;;) {
        size_t got = 0;
        if (f) {
            f.read(reinterpret_cast<char*>(block.data()),
                   static_cast<std::streamsize>(block.size()));
            got = static_cast<size_t>(f.gcount());
            if (got) carry.insert(carry.end(), block.begin(), block.begin() + got);
        }
        const bool eof = (got == 0);
        size_t cut = last_newline_cut(carry, enc);
        if (cut == std::string::npos) {
            if (!eof) continue;          // 还凑不出完整行：继续读
            cut = carry.size();          // EOF：剩余字节作为最后一段
        }
        if (cut > 0) {
            std::vector<uint8_t> piece(carry.begin(),
                                       carry.begin() + static_cast<std::ptrdiff_t>(cut));
            const std::string text = decode_range(piece, enc);
            size_t pos = 0;
            while (pos <= text.size()) {
                const size_t nl = text.find('\n', pos);
                const bool has_nl = (nl != std::string::npos);
                if (!has_nl && !eof) break;
                const size_t end = has_nl ? nl : text.size();
                if (!has_nl && end == pos) break;   // 末尾为换行：不多算一个空行
                std::string line = text.substr(pos, end - pos);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const std::string trimmed = trim_line(line);
                const HeadingMatch m = match_heading(trimmed);
                if (m.hit && out.size() < TXT_MAX_CHAPTERS)
                    out.push_back({line_no, m.title, m.level, m.number});
                ++line_no;
                if (!has_nl) break;
                pos = nl + 1;
            }
            carry.erase(carry.begin(), carry.begin() + static_cast<std::ptrdiff_t>(cut));
        }
        if (eof) break;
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

bool TextBook::load(const std::string& path) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    impl->clear();   // 已持 impl->mtx，直接清 Impl（公共 clear() 会重复加锁）
    if (path.empty()) {
        impl->error = "文件路径为空";
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存
    impl->book_path = path8;
    const size_t slash = path8.find_last_of("/\\");
    impl->current_dir = (slash != std::string::npos)
        ? path8.substr(0, slash + 1) : "./";

    std::ifstream f(bookutil::os_path(path8), std::ios::binary | std::ios::ate);
    if (!f) {
        impl->error = "无法打开文本文件（不存在或没有读取权限）：" + path8;
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    const std::streamoff fsz = f.tellg();
    if (fsz < 0) {   // 不再设整文件大小上限（按需加载口径）
        impl->error = "无法读取文件大小（文件可能被占用或读取失败）";
        impl->error_kind = LoadErrorKind::Io;
        return false;
    }

    // ---- 编码探测（读头部，不整册读入） ----
    uint64_t index_start = 0;
    {
        std::vector<uint8_t> head(static_cast<size_t>(std::min<std::streamoff>(fsz, 64 * 1024)));
        if (!head.empty()) {
            f.seekg(0, std::ios::beg);
            f.read(reinterpret_cast<char*>(head.data()),
                   static_cast<std::streamsize>(head.size()));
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
    impl->title = name;

    // ---- 第一遍：章节标题扫描（误判闸不通过则丢弃，退回定长分块） ----
    std::vector<HeadingLine> headings;
    if (!scan_heading_lines(path8, index_start, impl->enc, headings) ||
        !chapter_toc_trusted(headings)) {
        headings.clear();
    }

    // ---- 第二遍：只按字节找行尾，在章节起点切块 ----
    f.clear();
    f.seekg(static_cast<std::streamoff>(index_start), std::ios::beg);

    std::vector<uint8_t> buf;
    buf.reserve(TXT_READ_BLOCK + TXT_CHUNK_TARGET);
    uint64_t buf_abs = index_start;    // buf[0] 的源文件偏移
    size_t scan = 0;                   // buf 内下一个待处理行的起点
    std::vector<uint8_t> block(TXT_READ_BLOCK);
    bool eof = false;
    uint64_t line_no = 0;
    uint64_t chunk_start = index_start;
    int cur_chapter = -1;
    size_t next_heading = 0;

    auto close_chunk = [&](uint64_t upto) {
        if (upto <= chunk_start) return;
        std::string label;
        if (cur_chapter >= 0 && static_cast<size_t>(cur_chapter) < impl->chapters.size())
            label = impl->chapters[static_cast<size_t>(cur_chapter)].title;
        else
            label = "第 " + std::to_string(impl->chunks.size() + 1) + " 部分";
        impl->chunks.push_back({chunk_start, upto - chunk_start, std::move(label), cur_chapter});
        chunk_start = upto;
    };

    for (;;) {
        if (!eof) {
            f.read(reinterpret_cast<char*>(block.data()),
                   static_cast<std::streamsize>(block.size()));
            const size_t got = static_cast<size_t>(f.gcount());
            if (got) buf.insert(buf.end(), block.begin(), block.begin() + got);
            else eof = true;
        }
        const size_t nl = find_newline(buf, scan, impl->enc);
        if (nl == std::string::npos) {
            // 超长无换行行：按硬上限强制切分，避免 buf 无限增长。
            // 此处必须与 eof 无关——EOF 时剩余段同样受硬上限约束，
            // 否则末尾会整段（可能数 MB）落成一个块。
            if (buf.size() - scan >= TXT_CHUNK_HARD_CAP) {
                const std::vector<uint8_t> tail(
                    buf.begin() + static_cast<std::ptrdiff_t>(scan), buf.end());
                const size_t cut = aligned_force_cut(tail, TXT_CHUNK_TARGET, impl->enc);
                const size_t abs_cut = scan + cut;
                close_chunk(buf_abs + abs_cut);
                buf.erase(buf.begin(),
                          buf.begin() + static_cast<std::ptrdiff_t>(abs_cut));
                buf_abs += abs_cut;
                scan = 0;
                continue;
            }
            if (!eof) continue;
            // EOF：最后一行没有换行符
            if (scan < buf.size()) {
                if (next_heading < headings.size() &&
                    headings[next_heading].line_no == line_no) {
                    const uint64_t line_abs = buf_abs + scan;
                    if (line_abs >= chunk_start &&
                        line_abs - chunk_start >= TXT_CHUNK_MIN)
                        close_chunk(line_abs);
                    Impl::ChapterIndex ch;
                    ch.offset = line_abs;
                    ch.title = headings[next_heading].title;
                    ch.level = headings[next_heading].level;
                    ch.first_chunk = static_cast<int>(impl->chunks.size());
                    impl->chapters.push_back(std::move(ch));
                    cur_chapter = static_cast<int>(impl->chapters.size()) - 1;
                    ++next_heading;
                }
                ++line_no;
                scan = buf.size();
            }
            break;
        }

        const uint64_t line_abs = buf_abs + scan;
        if (next_heading < headings.size() && headings[next_heading].line_no == line_no) {
            // 章节起点必须是新块起点；块太小则并入当前块（避免碎块）
            if (line_abs >= chunk_start && line_abs - chunk_start >= TXT_CHUNK_MIN)
                close_chunk(line_abs);
            Impl::ChapterIndex ch;
            ch.offset = line_abs;
            ch.title = headings[next_heading].title;
            ch.level = headings[next_heading].level;
            ch.first_chunk = static_cast<int>(impl->chunks.size());
            impl->chapters.push_back(std::move(ch));
            cur_chapter = static_cast<int>(impl->chapters.size()) - 1;
            ++next_heading;
        }

        scan = nl + newline_len_at(buf, nl, impl->enc);
        ++line_no;
        if (buf_abs + scan - chunk_start >= TXT_CHUNK_TARGET)
            close_chunk(buf_abs + scan);

        // 回收已处理前缀（buf 只用于扫描，渲染按偏移另行读取）
        if (scan > TXT_READ_BLOCK) {
            buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(scan));
            buf_abs += scan;
            scan = 0;
        }
    }
    close_chunk(buf_abs + buf.size());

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
                    std::ifstream cf(bookutil::os_path(impl->book_path),
                                     std::ios::binary);
                    if (cf) {
                        cf.seekg(static_cast<std::streamoff>(ci.offset), std::ios::beg);
                        std::vector<uint8_t> raw(static_cast<size_t>(ci.length));
                        cf.read(reinterpret_cast<char*>(raw.data()),
                                static_cast<std::streamsize>(ci.length));
                        if (static_cast<uint64_t>(cf.gcount()) == ci.length) {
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
// 锁死）：逐行取非空行文本，行与行之间等价于一个空白（原 HTML 是 "</p>\n<p>"），
// 空白折叠为单空格，末尾保留 get_string 口径下的那一个空格。
std::string TextBook::get_plain_text(int spine) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    const int idx = spine + 1;   // spine 下标 0 对应 "#c1"
    if (idx < 1 || static_cast<size_t>(idx) > impl->chunks.size()) return {};

    const Impl::ChunkIndex& ci = impl->chunks[static_cast<size_t>(idx - 1)];
    if (ci.length == 0) return {};

    std::ifstream cf(bookutil::os_path(impl->book_path), std::ios::binary);
    if (!cf) return {};
    cf.seekg(static_cast<std::streamoff>(ci.offset), std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(ci.length));
    cf.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(ci.length));
    if (static_cast<uint64_t>(cf.gcount()) != ci.length) return {};

    const std::string utf8 = decode_range(raw, impl->enc);
    std::string plain;
    plain.reserve(utf8.size());
    bool last_space = true;
    size_t start = 0;
    while (start < utf8.size()) {
        size_t e = utf8.find('\n', start);
        if (e == std::string::npos) e = utf8.size();
        size_t e2 = e;
        if (e2 > start && utf8[e2 - 1] == '\r') --e2;
        for (size_t i = start; i < e2; ++i) {
            const char c = utf8[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                if (!last_space) { plain += ' '; last_space = true; }
            } else {
                plain += c;
                last_space = false;
            }
        }
        if (!last_space) { plain += ' '; last_space = true; }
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
    {
        std::lock_guard<std::mutex> lk(impl->mtx);
        if (impl->words_computed) return impl->total_words;
        chunks = impl->chunks;
        enc = impl->enc;
        path = impl->book_path;
    }
    if (path.empty() || chunks.empty()) {
        std::lock_guard<std::mutex> lk(impl->mtx);
        impl->words_computed = true;
        return 0;
    }
    // 按块区间重开文件读取并计数：不驻留正文，单块 ≤512KB，内存有界。
    std::ifstream f(bookutil::os_path(path), std::ios::binary);
    if (!f) return 0;   // 文件已不可读：不缓存 0，下次再试
    size_t total = 0;
    std::vector<uint8_t> buf;
    for (const auto& c : chunks) {
        if (c.length == 0) continue;
        buf.resize(static_cast<size_t>(c.length));
        f.clear();
        f.seekg(static_cast<std::streamoff>(c.offset), std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(buf.data()),
                    static_cast<std::streamsize>(buf.size())))
            continue;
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
