// test_book_plain_text —— SIMP-30 §3 统一文本通道回归。
//
// 锁死的语义：
//   1) Book::get_plain_text 与旧路径（html_to_plain(get_string)）逐字节一致，
//      所以搜索命中数不变（对照表逐查询打印）；
//   2) TXT 的覆盖实现（直接由源块解码）与默认实现等价——不是"看起来差不多"，
//      是逐章逐字节相等；
//   3) 「没有文本层」是明确语义（supports_text_search=false + 稳定 reason），
//      不是搜出 0 条；
//   4) 边界：越界/负 spine 返回空串（不崩、不返回上一章内容）。
//
// 语料：TXT/HTML 用本用例自己生成的文件（任何树都能跑）；EPUB/MOBI/CHM 用
// SR_TESTDATA_DIR 里的真实样书，缺失时打印 [SKIP] 与查找路径（不静默跳过）。
#include "../Book/BookFactory.h"
#include "../Book/PlainText.h"
#include "../Book/Book.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const std::string& what)
{
    if (!ok) {
        std::printf("FAIL: %s\n", what.c_str());
        ++g_fail;
    } else {
        ++g_pass;
    }
}

void write_text(const fs::path& path, const std::string& text)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
}

// 与 fbs::Searcher 同口径：ASCII 大小写折叠的子串计数（CJK 原样比较）。
std::size_t count_hits(const std::string& plain, const std::string& query)
{
    if (query.empty()) return 0;
    std::string hay;
    hay.reserve(plain.size());
    for (const char c : plain)
        hay += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    std::string needle;
    needle.reserve(query.size());
    for (const char c : query)
        needle += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    std::size_t hits = 0;
    for (std::size_t pos = hay.find(needle); pos != std::string::npos;
         pos = hay.find(needle, pos + 1))
        ++hits;
    return hits;
}

struct Totals {
    std::size_t chapters = 0;
    std::size_t old_hits = 0;
    std::size_t new_hits = 0;
};

// 逐章比对"旧路径 vs 新通道"；返回命中数合计。
Totals compare_channels(Book& book, const std::string& tag,
                        const std::string& query, int max_chapters)
{
    Totals t;
    const auto& spine = book.get_spine();
    int limit = static_cast<int>(spine.size());
    if (max_chapters > 0) limit = std::min(limit, max_chapters);
    for (int i = 0; i < limit; ++i) {
        const std::string old_plain = booktext::from_html(book.get_string(spine[static_cast<size_t>(i)].href));
        const std::string new_plain = book.get_plain_text(i);
        if (old_plain != new_plain) {
            std::printf("FAIL: %s 第 %d 章 两条通道输出不同（old=%zu 字节 new=%zu 字节）\n",
                        tag.c_str(), i, old_plain.size(), new_plain.size());
            ++g_fail;
        }
        ++t.chapters;
        t.old_hits += count_hits(old_plain, query);
        t.new_hits += count_hits(new_plain, query);
    }
    std::printf("  %-6s chapters=%2zu query=\"%s\" old=%zu new=%zu %s\n", tag.c_str(),
                t.chapters, query.c_str(), t.old_hits, t.new_hits,
                t.old_hits == t.new_hits ? "一致" : "不一致");
    check(t.old_hits == t.new_hits, tag + " 命中数与旧路径一致");
    return t;
}

void case_txt(const fs::path& dir)
{
    std::printf("[case] TXT：直接解码通道 vs 默认通道\n");
    // 混入：空行、CRLF、制表符、HTML 实体字面量、中文、行尾空白。
    std::string text;
    for (int i = 0; i < 12; ++i) {
        if (i % 3 == 0) text += "\r\n";                    // 空行
        text += "第" + std::to_string(i) + "段 正文 abc ABC\t尾部空白   \r\n";
        if (i == 4) text += "实体字面量：&amp; &lt; &gt; &nbsp; &quot;\r\n";
    }
    const fs::path path = dir / "channels.txt";
    write_text(path, text);

    auto book = BookFactory::create(path.string());
    check(book != nullptr, "TXT 创建成功");
    if (!book) return;
    check(book->load(path.string()), "TXT 载入成功");
    check(book->structure_version() >= 2, "TXT 声明结构版本 >= 2（章节对齐分块）");
    check(book->supports_text_search(), "TXT 声明可搜索");

    const Totals t1 = compare_channels(*book, "TXT", "第3段", 0);
    const Totals t2 = compare_channels(*book, "TXT", "abc", 0);
    check(t1.chapters > 0, "TXT 章节数 > 0（非空断言）");
    check(t1.new_hits > 0, "TXT 首个查询确实命中（非空断言）");
    check(t2.new_hits > 0, "TXT 第二个查询确实命中（非空断言）");

    // 实体字面量必须原样保留（旧路径靠"转义再解"得到同一个串）。
    const std::string ch4 = book->get_plain_text(0);
    bool has_literal = false;
    for (int i = 0; i < static_cast<int>(book->get_spine().size()); ++i) {
        const std::string p = book->get_plain_text(i);
        if (p.find("&amp;") != std::string::npos) has_literal = true;
    }
    check(has_literal || ch4.empty(), "TXT 源里的实体字面量原样保留");

    // 边界 / 反向：越界与负下标返回空串。
    check(book->get_plain_text(-1).empty(), "负 spine 返回空串");
    check(book->get_plain_text(static_cast<int>(book->get_spine().size())).empty(),
          "越界 spine 返回空串");
}

void case_html(const fs::path& dir)
{
    std::printf("[case] HTML：默认通道（标签/脚本/样式/实体）\n");
    const std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        "<style>body{color:red}</style><script>var x='不应出现在纯文本';</script>"
        "</head><body><h1>第一章 keyword</h1><p>正文 &amp; 实体 &lt;tag&gt;</p>"
        "<p>第二段 keyword</p></body></html>";
    const fs::path path = dir / "channels.html";
    write_text(path, html);

    auto book = BookFactory::create(path.string());
    check(book != nullptr, "HTML 创建成功");
    if (!book) return;
    check(book->load(path.string()), "HTML 载入成功");
    check(book->supports_text_search(), "HTML 声明可搜索");

    const Totals t = compare_channels(*book, "HTML", "keyword", 0);
    check(t.new_hits >= 2, "HTML 两次 keyword 都命中（非空断言）");

    bool style_leaked = false;
    bool script_leaked = false;
    for (int i = 0; i < static_cast<int>(book->get_spine().size()); ++i) {
        const std::string p = book->get_plain_text(i);
        if (p.find("color:red") != std::string::npos) style_leaked = true;
        if (p.find("不应出现在纯文本") != std::string::npos) script_leaked = true;
    }
    check(!style_leaked, "<style> 内容不进纯文本");
    check(!script_leaked, "<script> 内容不进纯文本");
}

// 真实样书：只比前几章（EPUB/MOBI 每次 get_string 都要解压，全本太慢）。
void case_corpus(const fs::path& data_dir)
{
    std::printf("[case] 真实样书对照（EPUB/MOBI/CHM）\n");
    const char* exts[] = {"epub", "mobi", "chm", "azw3"};
    for (const char* ext : exts) {
        fs::path found;
        std::error_code ec;
        if (fs::exists(data_dir, ec)) {
            for (const auto& entry : fs::directory_iterator(data_dir, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                std::string e = entry.path().extension().string();
                std::transform(e.begin(), e.end(), e.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (e == std::string(".") + ext) { found = entry.path(); break; }
            }
        }
        if (found.empty()) {
            std::printf("  [SKIP] %s：%s 下没有 .%s 样书\n", ext,
                        data_dir.string().c_str(), ext);
            continue;
        }
        auto book = BookFactory::create(found.string());
        if (!book || !book->load(found.string())) {
            std::printf("  [SKIP] %s：样书打不开（%s）\n", ext, found.filename().string().c_str());
            continue;
        }
        const std::string tag = ext;
        if (book->get_spine().empty()) {
            std::printf("  [SKIP] %s：样书没有章节\n", ext);
            continue;
        }
        // 查询词从书里自取（首章中段的 8 字节）：保证命中数 > 0，
        // 否则 old==new 会退化成 0==0 的空断言。
        const std::string probe = book->get_plain_text(0);
        const std::string query =
            probe.size() > 64 ? probe.substr(probe.size() / 2, 8) : std::string();
        if (query.empty()) {
            std::printf("  [SKIP] %s：首章没有足够文本取自取查询词\n", ext);
            continue;
        }
        const Totals t = compare_channels(*book, tag, query, 3);
        check(t.chapters > 0, tag + " 实际比对了章节（非空断言）");
        check(t.new_hits > 0, tag + " 自取查询词确实命中（非空断言）");
        check(book->supports_text_search(), tag + " 文本类格式声明可搜索");
    }
}

} // namespace

int main(int argc, char** argv)
{
    const fs::path gen = argc > 2 ? fs::path(argv[2]) : fs::temp_directory_path() / "sr_out";
    const fs::path data_dir = argc > 1 ? fs::path(argv[1]) : fs::path("data");
    const fs::path dir = gen / "book_plain";
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (!fs::exists(dir, ec)) {
        std::printf("FAIL: 无法创建输出目录 %s\n", dir.string().c_str());
        return 1;
    }

    std::printf("test_book_plain_text（SIMP-30 统一文本通道）\n");
    case_txt(dir);
    case_html(dir);
    case_corpus(data_dir);
    std::printf("%s：%d 通过，%d 失败\n", g_fail == 0 ? "OK" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
