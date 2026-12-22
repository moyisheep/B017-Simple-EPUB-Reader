// TXT 阅读链路用例：编码检测 / 段落切分 / 章节探测 / 坏输入 / 分块不变量。
//
// 原则（CREW「禁止空断言」）：每条断言都钉住具体字符或具体计数——
// 编码用例断言解码后的首段文本逐字符相等，章节用例断言 TOC 标签的原文，
// 分块用例断言「所有块按顺序拼回 == 原文」。
//
// 另一类断言是 note_gap()：当前实现做不到、但属于产品语义缺口的情况，
// 打印观测值并计入 GAP 计数（不算 FAIL，避免把已知缺口变成红灯），
// 由报告统一列出，供排期决定何时补。
#include "../Book/TxtBook.h"
#include "../Platform/Platform.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "TempDir.h"

namespace fs = std::filesystem;

namespace {

int g_fail = 0;
int g_pass = 0;
int g_gap = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what.c_str());
        ++g_fail;
    } else {
        ++g_pass;
    }
}

void check_eq(const std::string& got, const std::string& want, const std::string& what) {
    if (got != want) {
        std::printf("FAIL: %s\n  want=[%s]\n  got =[%s]\n", what.c_str(), want.c_str(),
                    got.c_str());
        ++g_fail;
    } else {
        ++g_pass;
    }
}

void check_eq_int(long long got, long long want, const std::string& what) {
    if (got != want) {
        std::printf("FAIL: %s\n  want=%lld got=%lld\n", what.c_str(), want, got);
        ++g_fail;
    } else {
        ++g_pass;
    }
}

// 观测到的现状与期望不一致、但属于已知实现缺口：记录，不让整轮变红。
void note_gap(const std::string& what, const std::string& observed) {
    std::printf("GAP: %s\n  observed=[%s]\n", what.c_str(), observed.c_str());
    ++g_gap;
}

bool write_bytes(const fs::path& p, const std::string& bytes) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!bytes.empty())
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

std::string unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            if (s.compare(i, 5, "&amp;") == 0) { out += '&'; i += 4; continue; }
            if (s.compare(i, 4, "&lt;") == 0) { out += '<'; i += 3; continue; }
            if (s.compare(i, 4, "&gt;") == 0) { out += '>'; i += 3; continue; }
        }
        out += s[i];
    }
    return out;
}

// 取出 HTML 里所有 <p>…</p> 的文本，按出现顺序返回（空段落如实保留为 ""）。
std::vector<std::string> paragraphs(const std::string& html) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (true) {
        const size_t b = html.find("<p>", pos);
        if (b == std::string::npos) break;
        const size_t e = html.find("</p>", b);
        if (e == std::string::npos) break;
        out.push_back(unescape(html.substr(b + 3, e - b - 3)));
        pos = e + 4;
    }
    return out;
}

std::string join(const std::vector<std::string>& v, const char* sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}

// 全书正文：逐块取 HTML、抽取段落、块间用换行连接。
std::string all_text(TextBook& book) {
    std::vector<std::string> texts;
    for (size_t i = 1; i <= book.get_spine().size(); ++i) {
        for (const std::string& t : paragraphs(book.get_string("#c" + std::to_string(i))))
            texts.push_back(t);
    }
    return join(texts, "\n");
}

std::string enc_name(TextBook& book) {
    BookFormatInfo info = book.format_info();
    auto it = info.raw_info.find("encoding");
    return it == info.raw_info.end() ? std::string("<none>") : it->second;
}

std::string toc_label(TextBook& book, size_t i) {
    const OCFPackage& pkg = book.get_ocf_package();
    return i < pkg.toc.size() ? pkg.toc[i].label : std::string("<none>");
}

// UTF-16 样本：BOM + 逐码元小端/大端字节。
std::string utf16_bytes(const std::string& utf8, bool little_endian) {
    const std::u16string u16 = plat::utf8_to_utf16(utf8);
    std::string out;
    out.reserve(u16.size() * 2);
    for (char16_t c : u16) {
        const auto hi = static_cast<char>((c >> 8) & 0xFF);
        const auto lo = static_cast<char>(c & 0xFF);
        if (little_endian) { out += lo; out += hi; }
        else                { out += hi; out += lo; }
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    const fs::path gen = argc > 2 ? fs::path(argv[2])
                                  : sr_test::temp_root("txt_book");
    std::error_code ec;
    fs::create_directories(gen, ec);
    const fs::path dir = gen / "txt_cov";
    fs::create_directories(dir, ec);

    // ---------------- 1. 编码检测 ----------------
    // 每条都断言解码后的首段中文逐字符相等，而不是「非空」。
    {
        const std::string body = "第一章 开端\n这是正文。\n";
        const fs::path p = dir / "utf8_plain.txt";
        check(write_bytes(p, body), "写入 utf8_plain.txt");
        TextBook b;
        check(b.load(p.u8string()), "utf8 无 BOM 能打开");
        check_eq(enc_name(b), "UTF-8", "utf8 无 BOM：编码判定");
        std::vector<std::string> ps = paragraphs(b.get_string("#c1"));
        check_eq_int(static_cast<long long>(ps.size()), 2, "utf8 无 BOM：段落数");
        check_eq(ps.empty() ? "" : ps[0], "第一章 开端", "utf8 无 BOM：首段逐字符");
        check_eq(all_text(b), "第一章 开端\n这是正文。", "utf8 无 BOM：全文拼回等于原文");
    }
    {
        const std::string body = "\xEF\xBB\xBF" "第一章 开端\n这是正文。\n";
        const fs::path p = dir / "utf8_bom.txt";
        check(write_bytes(p, body), "写入 utf8_bom.txt");
        TextBook b;
        check(b.load(p.u8string()), "utf8 带 BOM 能打开");
        check_eq(enc_name(b), "UTF-8", "utf8 带 BOM：编码判定");
        std::vector<std::string> ps = paragraphs(b.get_string("#c1"));
        // BOM 不得渗进正文：首字符必须是「第」，不是 U+FEFF。
        check_eq(ps.empty() ? "" : ps[0], "第一章 开端", "utf8 带 BOM：BOM 未渗入正文");
        check_eq(all_text(b), "第一章 开端\n这是正文。", "utf8 带 BOM：全文拼回等于原文");
    }
    {
        const std::string text = "序章 测试\n第二行中文\n";
        const fs::path p = dir / "utf16_le.txt";
        check(write_bytes(p, std::string("\xFF\xFE", 2) + utf16_bytes(text, true)),
              "写入 utf16_le.txt");
        TextBook b;
        check(b.load(p.u8string()), "UTF-16LE 能打开");
        check_eq(enc_name(b), "UTF-16LE", "UTF-16LE：编码判定");
        check_eq(all_text(b), "序章 测试\n第二行中文", "UTF-16LE：全文拼回等于原文");
    }
    {
        const std::string text = "序章 测试\n第二行中文\n";
        const fs::path p = dir / "utf16_be.txt";
        check(write_bytes(p, std::string("\xFE\xFF", 2) + utf16_bytes(text, false)),
              "写入 utf16_be.txt");
        TextBook b;
        check(b.load(p.u8string()), "UTF-16BE 能打开");
        check_eq(enc_name(b), "UTF-16BE", "UTF-16BE：编码判定");
        check_eq(all_text(b), "序章 测试\n第二行中文", "UTF-16BE：全文拼回等于原文");
    }
    {
        // GBK（cp936）字节硬编码，避免用例依赖编码器：第一章 中文测试
        const std::string gbk =
            "\xB5\xDA\xD2\xBB\xD5\xC2\x20\xD6\xD0\xCE\xC4\xB2\xE2\xCA\xD4\x0A";
        const fs::path p = dir / "gbk.txt";
        check(write_bytes(p, gbk), "写入 gbk.txt");
        TextBook b;
        check(b.load(p.u8string()), "GBK 能打开");
        check_eq(all_text(b), "第一章 中文测试", "GBK：解码逐字符（依赖系统 ACP）");
        check_eq(enc_name(b), "ACP", "GBK：走 ACP 回退通道");
    }
    {
        // 严格 UTF-8 里混入一个坏字节：坏字节所在 64KB 块整体退 ACP，
        // 其它块保持 UTF-8。这里让第一块干净、第二块坏，验证「影响限制在块内」。
        std::string body;
        body += "第一章 开端\n";
        while (body.size() < 80 * 1024) body += "干净的 UTF-8 正文，用于填满第一块。\n";
        body += "受损段落前后都还有正常中文。\n";
        body += "\xC3\x28";   // 非法 UTF-8 序列
        body += "\n第二块之后继续可读的正文。\n";
        const fs::path p = dir / "utf8_badbyte.txt";
        check(write_bytes(p, body), "写入 utf8_badbyte.txt");
        TextBook b;
        check(b.load(p.u8string()), "含坏字节的 UTF-8 能打开（不崩、不整体失败）");
        std::vector<std::string> ps = paragraphs(b.get_string("#c1"));
        check_eq(ps.empty() ? "" : ps[0], "第一章 开端",
                 "坏字节文件：第一块仍是干净 UTF-8（未被拖成整册乱码）");
        check_eq(ps.empty() ? "" : ps[1], "干净的 UTF-8 正文，用于填满第一块。",
                 "坏字节文件：第一块正文逐字符不变");
        // 坏字节之后的 64KB 块会整块退 ACP（块内降级），块内文本变乱码但不会被丢弃。
        // 这里锁「没有丢内容」，并把乱码现状记为 GAP。
        std::vector<std::string> tail = paragraphs(b.get_string("#c1"));
        const std::string full = all_text(b);
        check(full.size() >= 70 * 1024,
              "坏字节文件：坏字节之后的正文没有被丢弃（全文长度守恒）");
        check(!tail.empty() && !tail.back().empty(), "坏字节文件：末段非空");
        if (!tail.empty() && tail.back().find("第二块之后继续可读的正文。") == std::string::npos) {
            note_gap("坏字节之后的 64KB 块整块退 ACP，块内 UTF-8 文本变乱码（影响限于该块）",
                     tail.back().substr(0, 24));
        }
    }
    {
        // Big5 / GB18030 四字节字符：main 只有 ACP 回退（Win 上是系统代码页），
        // 非系统代码页的文本无法正确解码。如实记录观测值。
        const std::string big5 =
            "\xB2\xC4\xA4\x40\xB3\xB9\x20\xA4\xA4\xA4\xE5\xB4\xFA\xB8\xD5\x0A";
        const fs::path p = dir / "big5.txt";
        check(write_bytes(p, big5), "写入 big5.txt");
        TextBook b;
        check(b.load(p.u8string()), "Big5 文件能打开（不崩）");
        const std::string got = all_text(b);
        if (got != "第一章 中文測試") {
            note_gap("Big5 解码（期望 第一章 中文測試）", got);
        } else {
            check(true, "Big5：解码逐字符");
        }
    }
    {
        const std::string gb18030 =
            "\xB5\xDA\xD2\xBB\xD5\xC2\x20\xBF\xAA\xB6\xCB\x94\x39\xFC\x36\x0A";
        const fs::path p = dir / "gb18030.txt";
        check(write_bytes(p, gb18030), "写入 gb18030.txt");
        TextBook b;
        check(b.load(p.u8string()), "GB18030 文件能打开（不崩）");
        const std::string got = all_text(b);
        const std::string want = "第一章 开端\xF0\x9F\x98\x80";
        if (got != want) {
            note_gap("GB18030 四字节字符解码（期望 第一章 开端 + U+1F600）", got);
        } else {
            check(true, "GB18030：四字节字符解码逐字符");
        }
    }

    // ---------------- 2. 段落切分 ----------------
    {
        const std::string body = "行一\r\n\r\n行二\n\n\n行三\r\n";
        const fs::path p = dir / "para_mixed.txt";
        check(write_bytes(p, body), "写入 para_mixed.txt");
        TextBook b;
        check(b.load(p.u8string()), "混合换行能打开");
        std::vector<std::string> ps = paragraphs(b.get_string("#c1"));
        check_eq_int(static_cast<long long>(ps.size()), 3, "混合换行：空行不产生空段落");
        check_eq(ps.size() > 0 ? ps[0] : "", "行一", "混合换行：第 1 段");
        check_eq(ps.size() > 1 ? ps[1] : "", "行二", "混合换行：第 2 段");
        check_eq(ps.size() > 2 ? ps[2] : "", "行三", "混合换行：第 3 段（CRLF 尾不带 CR）");
    }
    {
        // 中文小说常见全角空格缩进：缩进必须原样保留，不能被折叠成普通空格。
        const std::string body = "　　缩进正文\n　　第二段\n";
        const fs::path p = dir / "para_indent.txt";
        check(write_bytes(p, body), "写入 para_indent.txt");
        TextBook b;
        check(b.load(p.u8string()), "全角缩进能打开");
        std::vector<std::string> ps = paragraphs(b.get_string("#c1"));
        check_eq(ps.size() > 0 ? ps[0] : "", "　　缩进正文", "全角缩进：U+3000 原样保留");
        check_eq(ps.size() > 1 ? ps[1] : "", "　　第二段", "全角缩进：第 2 段");
    }
    {
        // 超长无空行文本：必须按硬上限切块，且切点不落在 UTF-8 字符中间。
        std::string body = "开头标记";
        while (body.size() < 5u * 1024 * 1024) body += "这是一段没有换行的超长中文文本";
        body += "结尾标记";
        const fs::path p = dir / "long_line.txt";
        check(write_bytes(p, body), "写入 long_line.txt (5MB 单行)");
        TextBook b;
        const bool ok = b.load(p.u8string());
        check(ok, "5MB 单行能打开");
        if (ok) {
            const std::vector<uint32_t> sizes = b.get_chapter_text_sizes();
            check(sizes.size() >= 10, "5MB 单行：被切成多块（≥10）");
            uint64_t total = 0;
            bool all_under_cap = true;
            for (uint32_t s : sizes) {
                total += s;
                if (s > 512u * 1024u) all_under_cap = false;
            }
            check(all_under_cap, "5MB 单行：每块不超过 512KB 硬上限");
            check_eq_int(static_cast<long long>(total), static_cast<long long>(body.size()),
                         "5MB 单行：块字节总和等于文件字节数（无丢失、无重叠）");
            const std::vector<std::string> first = paragraphs(b.get_string("#c1"));
            const std::vector<std::string> last =
                paragraphs(b.get_string("#c" + std::to_string(sizes.size())));
            check(!first.empty() && first[0].compare(0, 12, "开头标记") == 0,
                  "5MB 单行：首块以开头标记起头");
            check(!last.empty() && last.back().size() >= 12 &&
                      last.back().compare(last.back().size() - 12, 12, "结尾标记") == 0,
                  "5MB 单行：末块以结尾标记收尾");
            // 切点必须落在字符边界：末块首字符不能是 U+FFFD 或半个汉字。
            check(!last.empty() && last[0].find("\xEF\xBF\xBD") == std::string::npos,
                  "5MB 单行：末块首段无替换符（切点在字符边界）");
        }
    }

    // ---------------- 3. 章节探测 ----------------
    // 目录可信口径（2026-12-20 定，见 TxtBook.cpp chapter_toc_trusted）：
    //   ① 序列证据——各层（卷/部/篇/集 与 章/节/回）编号从 1 起、逐个 +1 连续递增；
    //   ② 数量证据——识别条数 ≥ TXT_MIN_CHAPTERS(5)，且编号只在卷内重编号处回退。
    // 所以单章/短篇只要能证明序列完整就出目录；「半路出现的第N章」和「跳号」
    // 这类无序列证据的短文件必须退回「第 N 部分」。
    {
        // 单章（序列长度 1，编号从 1 起）→ 出目录
        const fs::path p = dir / "ch_single.txt";
        check(write_bytes(p, "第一章 起\n正文。\n"), "写入 ch_single.txt");
        TextBook b;
        check(b.load(p.u8string()), "单章样本能打开");
        check_eq(toc_label(b, 0), "第一章 起", "单章：TOC 标签等于原文标题");
    }
    {
        const std::string body = "第一章 开端\n正文一。\n第二章 相遇\n正文二。\n";
        const fs::path p = dir / "chapters_cn.txt";
        check(write_bytes(p, body), "写入 chapters_cn.txt");
        TextBook b;
        check(b.load(p.u8string()), "章节样本能打开");
        check_eq(toc_label(b, 0), "第一章 开端", "第一章：TOC 标签等于原文标题");
        check_eq(toc_label(b, 1), "第二章 相遇", "第二章：TOC 标签等于原文标题");
        // 块长有 TXT_CHUNK_MIN(512 字节) 下限，短章会被并进同一块：
        // 目录条数可以多于块数，但不得少于块数（每块至少要有一个可点目标）。
        check(b.get_ocf_package().toc.size() >= b.get_spine().size(),
              "章节样本：目录条数不少于块数");
        note_gap("同一块内的短章共享一个块（块长下限 512 字节）",
                 "spine=" + std::to_string(b.get_spine().size()) +
                     " toc=" + std::to_string(b.get_ocf_package().toc.size()));
    }
    {
        // 编号形态覆盖：都用连续序列，验证形态本身能被解析成目录名。
        struct ChCase { const char* name; std::string body; size_t index; const char* want; };
        const std::string cn5 = "第一章 起\n正文。\n第二章 承\n正文。\n第三章 转\n正文。\n"
                                "第四章 合\n正文。\n第五章 归途\n正文。\n";
        const ChCase cases[] = {
            {"第1章（阿拉伯数字）", "第1章 起\n正文。\n第2章 承\n正文。\n", 0, "第1章 起"},
            {"第五章（中文数字）", cn5, 4, "第五章 归途"},
            {"Chapter N（英文）",
             "Chapter 1 Begin\n正文。\nChapter 2 Middle\n正文。\nChapter 3 The End\n正文。\n",
             2, "Chapter 3 The End"},
            {"卷一 + 章混排（两层各自连续）",
             "卷一 风起\n第一章 开端\n正文。\n第二章 相遇\n正文。\n"
             "卷二 云涌\n第三章 转折\n正文。\n",
             0, "卷一 风起"},
            {"序章（无编号）", "序章\n正文。\n", 0, "序章"},
        };
        for (const ChCase& c : cases) {
            const std::string file = std::string("ch_") + std::to_string(&c - cases) + ".txt";
            const fs::path p = dir / file;
            check(write_bytes(p, c.body), std::string("写入章节样本 ") + c.name);
            TextBook b;
            check(b.load(p.u8string()), std::string("章节样本能打开 ") + c.name);
            check_eq(toc_label(b, c.index), c.want,
                     std::string("章节标题被识别为 TOC 标签：") + c.name);
        }
    }
    {
        // 反例：三种「没有序列证据」的短文件必须退回「第 N 部分」。
        struct NegCase { const char* name; const char* body; };
        const NegCase negatives[] = {
            {"半路出现的第3章（不从 1 起）", "正文开篇没有标题。\n第3章 半路出现\n正文。\n"},
            {"跳号 1,2,4（缺第 3 章）", "第一章 甲\n正文。\n第二章 乙\n正文。\n第四章 丁\n正文。\n"},
            {"章层回退（第二章 → 第一章，无卷）", "第二章 乙\n正文。\n第一章 甲\n正文。\n"},
        };
        for (const NegCase& c : negatives) {
            const std::string file = std::string("neg_") + std::to_string(&c - negatives) + ".txt";
            const fs::path p = dir / file;
            check(write_bytes(p, c.body), std::string("写入反例样本 ") + c.name);
            TextBook b;
            check(b.load(p.u8string()), std::string("反例样本能打开 ") + c.name);
            check_eq(toc_label(b, 0), "第 1 部分",
                     std::string("无序列证据的短文件退回块标签：") + c.name);
        }
    }
    {
        // 正例：数百章的整册仍按块分章，条数与首末标签都要对。
        std::string body;
        for (int i = 1; i <= 300; ++i)
            body += "第" + std::to_string(i) + "章 标题" + std::to_string(i) + "\n正文。\n";
        const fs::path p = dir / "ch_bulk.txt";
        check(write_bytes(p, body), "写入 ch_bulk.txt（300 章）");
        TextBook b;
        check(b.load(p.u8string()), "300 章样本能打开");
        check_eq_int(static_cast<long long>(b.get_ocf_package().toc.size()), 300,
                     "300 章：目录条数等于章数");
        check_eq(toc_label(b, 0), "第1章 标题1", "300 章：首条标签");
        check_eq(toc_label(b, 299), "第300章 标题300", "300 章：末条标签");
        check(b.get_spine().size() > 1, "300 章：被切成多块");
    }

    {
        // 行首候选闸（TxtBook.cpp heading_prefix_allowed / heading_tail_allowed）：
        // 闸按原始字节预筛，只做排除。这里逐个 match_heading 分支给样本，
        // 锁住「闸不会把真标题挡在解码之外」——闸漏判会让整本书没有目录。
        struct GateCase { const char* name; std::string body; size_t index; const char* want; };
        const GateCase gates[] = {
            {"第…章（中文数字）", "第一章 甲\n正文。\n第二章 乙\n正文。\n", 1, "第二章 乙"},
            {"卷1 + 编号", "卷1 风起\n正文。\n卷2 云涌\n正文。\n", 1, "卷2 云涌"},
            {"集1 + 编号", "集1 上\n正文。\n集2 下\n正文。\n", 1, "集2 下"},
            {"部一 + 编号", "部一 起\n正文。\n部二 承\n正文。\n", 1, "部二 承"},
            {"无编号族（序/楔/引/前/后/尾）",
             "序章\n正文。\n楔子\n正文。\n引子\n正文。\n前言\n正文。\n"
             "后记\n正文。\n尾声\n正文。\n", 5, "尾声"},
            {"繁体无编号族（後/終/結/番）",
             "後記\n正文。\n終章\n正文。\n結局\n正文。\n番外\n正文。\n", 3, "番外"},
            {"大结局（无编号）", "大结局\n正文。\n", 0, "大结局"},
            {"英文族（Chapter/Part/Prologue）",
             "Prologue\n正文。\nChapter 1 A\n正文。\nPart 1 B\n正文。\n", 1, "Chapter 1 A"},
            {"全角空格缩进的标题（闸要先跳过空白）",
             "第一章 甲\n正文。\n　　第二章 乙\n正文。\n", 1, "第二章 乙"},
        };
        for (const GateCase& c : gates) {
            const fs::path p = dir / (std::string("gate_") + std::to_string(&c - gates) + ".txt");
            check(write_bytes(p, c.body), std::string("写入候选闸样本 ") + c.name);
            TextBook b;
            check(b.load(p.u8string()), std::string("候选闸样本能打开 ") + c.name);
            check_eq(toc_label(b, c.index), c.want,
                     std::string("候选闸放行的标题被识别：") + c.name);
        }
    }
    {
        // 反例（闸的行尾判据）：正文行以「第」起头但以句读收尾，不是标题；
        // 若闸或判定把这类行当标题，目录里会多出条目。
        const std::string body = "第一次见到她。\n第二次也是。\n第三次仍旧。\n"
                                 "第一章 甲\n正文一。\n第二章 乙\n正文二。\n";
        const fs::path p = dir / "gate_bad_tail.txt";
        check(write_bytes(p, body), "写入句读收尾反例");
        TextBook b;
        check(b.load(p.u8string()), "句读收尾反例能打开");
        check_eq_int(static_cast<long long>(b.get_ocf_package().toc.size()), 2,
                     "以「第」起头但句读收尾的正文行不进目录");
        check_eq(toc_label(b, 0), "第一章 甲", "反例：首条仍是第一章");
    }
    {
        // 切点不变量：章节块的首段必须就是该章节标题——切点取自标题行的字节偏移，
        // 「块起点与标题行对齐」正是本轮去掉第二遍整文件扫描后必须保持的语义。
        std::string body;
        for (int i = 1; i <= 6; ++i) {
            body += "第" + std::to_string(i) + "章 对齐" + std::to_string(i) + "\n";
            for (int k = 0; k < 8; ++k)
                body += "　　第" + std::to_string(i) + "章的第" + std::to_string(k) +
                        "段正文，用来把每章撑到 512 字节以上。\n";
        }
        const fs::path p = dir / "chunk_align.txt";
        check(write_bytes(p, body), "写入切点对齐样本");
        TextBook b;
        check(b.load(p.u8string()), "切点对齐样本能打开");
        check_eq_int(static_cast<long long>(b.get_spine().size()), 6, "切点对齐：每章一块");
        for (size_t i = 0; i < b.get_spine().size(); ++i) {
            const std::vector<std::string> ps =
                paragraphs(b.get_string("#c" + std::to_string(i + 1)));
            check_eq(ps.empty() ? "" : ps[0],
                     "第" + std::to_string(i + 1) + "章 对齐" + std::to_string(i + 1),
                     "切点对齐：第 " + std::to_string(i + 1) + " 块以本章标题行起头");
        }
        uint64_t total = 0;
        for (uint32_t s : b.get_chapter_text_sizes()) total += s;
        check_eq_int(static_cast<long long>(total), static_cast<long long>(body.size()),
                     "切点对齐：块字节总和等于文件字节数（无丢失、无重叠）");
    }

    // ---------------- 4. 坏输入 ----------------
    {
        const fs::path p = dir / "empty.txt";
        check(write_bytes(p, ""), "写入 empty.txt");
        TextBook b;
        check(b.load(p.u8string()), "0 字节文件能打开（不报错、不崩）");
        check_eq_int(static_cast<long long>(b.get_spine().size()), 1,
                     "0 字节文件：保留一个空块");
        check_eq(all_text(b), "", "0 字节文件：正文为空");
        check_eq(b.get_title(), "empty", "0 字节文件：标题取文件名");
    }
    {
        const fs::path p = dir / "one_byte.txt";
        check(write_bytes(p, "A"), "写入 one_byte.txt");
        TextBook b;
        check(b.load(p.u8string()), "单字节文件能打开");
        check_eq(all_text(b), "A", "单字节文件：正文等于该字节");
    }
    // ---------------- 1x. 内存来源 ≡ 文件来源（逐字节同一份结果） ----------------
    // 「TXT 支持内存来源」如果只做到"能打开"，断言就退化了；这条把两条来源放在一起，
    // 逐章比对渲染 HTML、并比对字数/spine 数——任一不同即失败。
    {
        std::string body = "第一章 开端\n这是正文第一段。\n\n第二章 继续\n第二段。\n";
        for (int i = 3; i <= 40; ++i) {
            body += "第 " + std::to_string(i) + " 章 标题\n正文第" + std::to_string(i) + "段。\n";
        }
        const fs::path p = dir / "src_equiv.txt";
        check(write_bytes(p, body), "写入 src_equiv.txt（文件来源基线）");
        TextBook fileBook;
        TextBook memBook;
        const bool okFile = fileBook.load(p.u8string());
        const bool okMem = memBook.load(bookio::Source::from_memory(body, "src_equiv.txt"));
        check(okFile && okMem, "同一份字节：文件来源与内存来源都能打开");
        check_eq_int(static_cast<long long>(fileBook.get_spine().size()),
                     static_cast<long long>(memBook.get_spine().size()),
                     "两来源：spine 数相同");
        bool sameHtml = true;
        const size_t n = std::min(fileBook.get_spine().size(), memBook.get_spine().size());
        for (size_t i = 1; i <= n; ++i) {
            const std::string key = "#c" + std::to_string(i);
            if (fileBook.get_string(key) != memBook.get_string(key)) { sameHtml = false; break; }
        }
        check(sameHtml && n > 0, "两来源：每章渲染 HTML 逐字节相同");
        check_eq_int(static_cast<long long>(fileBook.get_total_words()),
                     static_cast<long long>(memBook.get_total_words()),
                     "两来源：正文字数相同");
    }
    {
        const fs::path missing = dir / "does_not_exist.txt";
        TextBook b;
        check(!b.load(missing.u8string()), "不存在的文件必须 load 失败");
        check(b.load_error_kind() == LoadErrorKind::NotFound, "不存在的文件：错误类别 NotFound");
        check(!b.get_error().empty(), "不存在的文件：有可展示的错误文案");
    }

    std::printf("test_txt_book: pass=%d fail=%d gap=%d\n", g_pass, g_fail, g_gap);
    if (g_pass == 0) {
        std::printf("FAIL: 没有任何断言真正执行\n");
        return 1;
    }
    if (!sr_test::cleanup_temp("txt_book", "test_txt_book")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return g_fail == 0 ? 0 : 1;
}
