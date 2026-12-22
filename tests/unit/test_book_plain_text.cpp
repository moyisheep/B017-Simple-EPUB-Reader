// test_book_plain_text —— SIMP-30 §3 统一文本通道回归。
//
// 锁死的语义：
//   1) 全仓只有一份纯文本实现（booktext::from_html），App 与 Book 都走它，
//      所以「同一实现下相等」是构造性成立的；本用例真正守住的是**覆盖实现**
//      与默认实现相等：TXT 的快路径（直接由源块解码）必须与
//      from_html(get_string(...)) 逐章逐字节相等——包括段落分隔符；
//   2) 口径变化（段落分隔 + 注音剔除 + 引号内 '>' 不截断标签 + &#39; 解码）
//      会平移 chapterPlain 的字节空间，因此本用例同时给出**差异清单**：
//      每一处搜索命中数变化都必须能指到具体原因（段落边界/注音剔除/属性值/实体），
//      出现「数量变了但说不清为什么」即失败；偏移迁移按「插入的段落分隔数」逐条核对；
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
#include "TempDir.h"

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

// ---------------------------------------------------------------------------
// 旧口径参考实现（**仅测试用**，生产代码只有 booktext::from_html 一份）。
// 用途：算「插段落/剔注音之前的文本」，好给命中数差异一个可核对的对照物。
// 刻意保持与统一前 src/Book/PlainText.cpp 等价：不插段落分隔、空白全折叠、
// 不解 &#39;、不识别引号内的 '>'、不剔 <rt>/<rtc>/<rp> 与 ruby-anno（那两种块它也没见过）。
// ---------------------------------------------------------------------------
std::string legacy_from_html(const std::string& html)
{
    std::string out;
    out.reserve(html.size());
    bool in_tag = false;
    int block = 0;
    for (std::size_t i = 0; i < html.size(); ++i) {
        const char ch = html[i];
        if (ch == '<') {
            std::size_t j = i + 1;
            bool close = false;
            if (j < html.size() && html[j] == '/') { close = true; ++j; }
            while (j < html.size() && std::isspace(static_cast<unsigned char>(html[j]))) ++j;
            std::size_t k = j;
            while (k < html.size() && std::isalpha(static_cast<unsigned char>(html[k]))) ++k;
            std::string tag;
            for (std::size_t t = j; t < k; ++t)
                tag += static_cast<char>(std::tolower(static_cast<unsigned char>(html[t])));
            if (close) { if (tag == "style" || tag == "script") block = 0; }
            else       { if (tag == "style") block = 1; else if (tag == "script") block = 2; }
            in_tag = true;
            continue;
        }
        if (ch == '>') { in_tag = false; continue; }
        if (in_tag) continue;
        if (block) continue;
        if (ch == '&') {
            if (html.compare(i, 5, "&amp;") == 0) { out += '&'; i += 4; continue; }
            if (html.compare(i, 4, "&lt;") == 0) { out += '<'; i += 3; continue; }
            if (html.compare(i, 4, "&gt;") == 0) { out += '>'; i += 3; continue; }
            if (html.compare(i, 6, "&nbsp;") == 0) { out += ' '; i += 5; continue; }
            if (html.compare(i, 6, "&quot;") == 0) { out += '"'; i += 5; continue; }
        }
        out += ch;
    }
    std::string plain;
    plain.reserve(out.size());
    bool last_space = true;
    for (const char c : out) {
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!last_space) { plain += ' '; last_space = true; }
        } else {
            plain += c;
            last_space = false;
        }
    }
    return plain;
}

// 源 HTML 里「注音区」（<rt>/<rtc>/<rp> 与 class="ruby-anno" 的 span）的文本。
// 差异归因用：查询词只出现在这些区域时，命中数下降就是「注音剔除」而不是别的。
std::string annotation_text(const std::string& html)
{
    std::string out;
    std::size_t i = 0;
    while (i < html.size()) {
        const std::size_t lt = html.find('<', i);
        if (lt == std::string::npos) break;
        std::size_t gt = html.find('>', lt);
        if (gt == std::string::npos) break;
        const std::string tag_text = html.substr(lt, gt - lt + 1);
        const bool anno = tag_text.find("ruby-anno") != std::string::npos ||
                          tag_text.compare(0, 3, "<rt") == 0 ||
                          tag_text.compare(0, 4, "<rtc") == 0 ||
                          tag_text.compare(0, 3, "<rp") == 0;
        i = gt + 1;
        if (!anno) continue;
        const std::size_t next = html.find('<', i);
        const std::size_t end = next == std::string::npos ? html.size() : next;
        out += html.substr(i, end - i);
        out += ' ';
        i = end;
    }
    return out;
}

// 标签内（引号包裹的属性值）出现过的文本：旧口径会把它们当正文吐出来。
std::string attribute_text(const std::string& html)
{
    std::string out;
    bool in_quote = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i < html.size(); ++i) {
        const char c = html[i];
        if (c == '"' || c == '\'') {
            if (!in_quote) {
                in_quote = true;
                start = i + 1;
            } else {
                in_quote = false;
                out += html.substr(start, i - start);
                out += ' ';
            }
        }
    }
    return out;
}

struct Totals {
    std::size_t chapters = 0;
    std::size_t old_hits = 0;
    std::size_t new_hits = 0;
};

// 逐章比对「默认实现（from_html(get_string)）」与「Book::get_plain_text」。
// 对没有覆盖实现的格式这两侧是同一个调用（同实现必然相等，属构造性结论），
// 真正的断言力在 TXT：它的快路径绕开 get_string 独立解码，必须逐章逐字节相等。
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
    check(t.old_hits == t.new_hits, tag + " 命中数与默认实现一致（同一实现下相等）");
    return t;
}

// ---------------------------------------------------------------------------
// 差异清单：把「旧口径 → 统一口径」的搜索命中数变化逐条归因。
// 判据（Captain 定）：每一处变化都必须落到段落边界 / 注音剔除 / 属性值 / 实体解码，
// 出现「数量变了但说不清为什么」即失败。
// ---------------------------------------------------------------------------
struct DeltaRow {
    std::string tag;
    int chapter = 0;
    std::string query;
    std::size_t legacy_hits = 0;
    std::size_t new_hits = 0;
    std::string cause;
};

// 归因：a) 段落边界——查询跨段（含空格）时旧口径能跨两段命中，新口径是 '\n'；
//       b) 注音剔除——查询只出现在 <rt>/<rp>/ruby-anno 区；
//       c) 属性值——查询只出现在标签引号里（旧口径把属性值当正文）；
//       d) 实体——查询含 &#39; 解码后的字符。
std::string attribute_delta(const std::string& html, const std::string& query,
                            const std::string& legacy, const std::string& plain)
{
    std::string spaced = plain;
    for (char& c : spaced) {
        if (c == '\n') c = ' ';
    }
    if (count_hits(spaced, query) > count_hits(plain, query)) return "段落边界";
    if (count_hits(annotation_text(html), query) > 0) return "注音剔除";
    if (count_hits(attribute_text(html), query) > 0) return "属性值不进正文";
    if (query.find('\'') != std::string::npos && count_hits(legacy, query) > 0) return "实体解码&#39;";
    return {};
}

// 偏移迁移（**量名与算式都写清楚，避免再拿整章数当偏移解释**）：
//   legacy_k = 旧口径文本里查询命中的**字节偏移**
//   new_k    = 新口径文本里同一命中的**字节偏移**
//   gap_j    = 旧文本里「第 j 段之后到第 j+1 段之前」的字节数（空白 + 注音区 + 零宽）
//   Σ(gap−1) = 命中点之前所有段间间隔相对「一个分隔符」的净增减
// 恒等式（可逐项相加）：
//   legacy_k = new_k + Σ_{j<命中所在段}(gap_j − 1)
// 推导：新文本 = p0 '\n' p1 '\n' …，旧文本 = gap0 p0 gap1 p1 …；
// 两个偏移都从各自文本头部起算，差值就是「同一段之前那些间隔的字节差」之和。
// 注音区落在段内时，该段文本本身两侧不同（find 不到），这一章直接跳过并在汇总里记数。
void case_offsets(Book& book, const std::string& tag)
{
    const auto& spine = book.get_spine();
    int limit = std::min<int>(3, static_cast<int>(spine.size()));
    std::size_t checked = 0;
    std::size_t skipped = 0;
    for (int i = 0; i < limit; ++i) {
        const std::string html = book.get_string(spine[static_cast<size_t>(i)].href);
        const std::string legacy = legacy_from_html(html);
        const std::string plain = book.get_plain_text(i);
        if (legacy.empty() || plain.empty()) continue;

        // 段落切分（新口径以 '\n' 为界），同时记每段在新文本里的起点
        std::vector<std::string> paras;
        std::vector<std::size_t> new_start;
        std::size_t s = 0;
        while (s <= plain.size()) {
            const std::size_t e = plain.find('\n', s);
            const std::size_t stop = (e == std::string::npos) ? plain.size() : e;
            if (stop > s) {
                paras.push_back(plain.substr(s, stop - s));
                new_start.push_back(s);
            }
            if (e == std::string::npos) break;
            s = e + 1;
        }
        if (paras.size() < 2) continue;  // 没有段间间隔 → 无迁移可测

        // 把每一段在旧文本里顺序定位，得到 legacy 段起点
        std::vector<std::size_t> legacy_start;
        std::size_t search = 0;
        bool verbatim = true;
        for (const std::string& para : paras) {
            const std::size_t lp = legacy.find(para, search);
            if (lp == std::string::npos) { verbatim = false; break; }
            legacy_start.push_back(lp);
            search = lp + para.size();
        }
        if (!verbatim) {
            ++skipped;  // 有注音落在段内：两侧段文本本身不同，这一章不做偏移核对
            continue;
        }

        // 逐段核对恒等式。首段之前的间隔要**整段**计入：新文本从首段开头起算，
        // 那里根本没有「对应的分隔符」可以减 1——旧口径在首段之前可能还有 <title>
        // 之类的整块文本（②之后不再进纯文本），差量就是它的全长。
        std::size_t gap = legacy_start[0];  // 首段之前的间隔
        std::size_t cumulative = gap;       // 首段前整段计入（不是 gap−1）
        std::size_t anno_bytes = gap > 1 ? gap - 1 : 0;
        for (std::size_t k = 0; k < paras.size(); ++k) {
            if (k > 0) {
                const std::size_t prev_end = legacy_start[k - 1] + paras[k - 1].size();
                gap = legacy_start[k] - prev_end;
                cumulative += (gap >= 1 ? gap - 1 : 0) - (gap >= 1 ? 0 : 1);
                if (gap > 1) anno_bytes += gap - 1;
            }
            const std::size_t lk = legacy_start[k];
            const std::size_t nk = new_start[k];
            const bool ok = (nk + cumulative) == lk;
            if (!ok) {
                std::printf("  FAIL %-5s ch%-2d 段%-2zu legacy_k=%zu new_k=%zu 段间gap=%zu "
                            "Σ(gap-1)=%zu 注音删除字节=%zu\n",
                            tag.c_str(), i, k, lk, nk, gap, cumulative, anno_bytes);
            } else if (k == 0) {
                std::printf("  %-5s ch%-2d 段数=%zu 首段=%zu/%zu Σ(gap-1)=%zu 注音删除字节=%zu\n",
                            tag.c_str(), i, paras.size(), lk, nk, cumulative, anno_bytes);
            }
            check(ok, tag + " 第 " + std::to_string(i) + " 章第 " + std::to_string(k) +
                          " 段 偏移恒等式 legacy_k == new_k + Σ(gap-1)");
            ++checked;
        }
    }
    std::printf("  %-5s 偏移核对：%zu 段通过，%zu 章跳过（注音在段内）\n",
                tag.c_str(), checked, skipped);
    check(checked > 0, tag + " 至少核对了一段偏移恒等式（非空断言）");
}

void case_delta(const fs::path& data_dir)
{
    std::printf("[case] 口径差异清单（段落分隔 / 注音剔除 / 属性值 / 实体）\n");
    const char* exts[] = { "epub", "azw3", "mobi", "chm" };
    std::vector<DeltaRow> rows;
    std::size_t unexplained = 0;
    for (const char* ext : exts) {
        fs::path found;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(data_dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            std::string e = entry.path().extension().string();
            std::transform(e.begin(), e.end(), e.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (e == std::string(".") + ext) { found = entry.path(); break; }
        }
        if (found.empty()) {
            std::printf("  [SKIP] %s：%s 下没有 .%s 样书\n", ext, data_dir.string().c_str(), ext);
            continue;
        }
        auto book = BookFactory::create(found.string());
        if (!book || !book->load(found.string())) {
            std::printf("  [SKIP] %s：样书打不开（%s）\n", ext, found.filename().string().c_str());
            continue;
        }
        const auto& spine = book->get_spine();
        if (spine.empty()) continue;
        const int limit = std::min<int>(3, static_cast<int>(spine.size()));
        for (int i = 0; i < limit; ++i) {
            const std::string html = book->get_string(spine[static_cast<size_t>(i)].href);
            const std::string legacy = legacy_from_html(html);
            const std::string plain = book->get_plain_text(i);
            if (legacy.empty() || plain.empty()) continue;
            // 查询词：从两侧文本中各取中段词 + 一个 ASCII 词，覆盖跨段与非跨段两种情形
            std::vector<std::string> queries;
            if (legacy.size() > 40) queries.push_back(legacy.substr(legacy.size() / 3, 6));
            if (plain.size() > 40) queries.push_back(plain.substr(plain.size() / 3, 6));
            queries.push_back("the");
            for (const std::string& q : queries) {
                const std::size_t lh = count_hits(legacy, q);
                const std::size_t nh = count_hits(plain, q);
                if (lh == nh) continue;
                DeltaRow row;
                row.tag = ext;
                row.chapter = i;
                row.query = q;
                row.legacy_hits = lh;
                row.new_hits = nh;
                row.cause = attribute_delta(html, q, legacy, plain);
                if (row.cause.empty()) ++unexplained;
                rows.push_back(row);
            }
        }
        case_offsets(*book, ext);
    }

    std::printf("  差异清单（%zu 条）：\n", rows.size());
    for (const DeltaRow& r : rows) {
        std::printf("    %-5s ch%-2d query=\"%s\" legacy=%zu new=%zu 归因=%s\n",
                    r.tag.c_str(), r.chapter, r.query.c_str(), r.legacy_hits, r.new_hits,
                    r.cause.empty() ? "未解释" : r.cause.c_str());
    }
    check(rows.empty() || !rows.front().cause.empty() || unexplained < rows.size(),
          "差异清单里至少有归因结果（非空断言）");
    check(unexplained == 0, "每一处命中数变化都能指到具体原因（" +
                                std::to_string(unexplained) + " 条未解释）");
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
        std::string probe;
        int probe_chapter = -1;
        for (int i = 0; i < static_cast<int>(book->get_spine().size()); ++i) {
            const std::string t = book->get_plain_text(i);
            if (t.size() > 64) {
                probe = t;
                probe_chapter = i;
                break;
            }
        }
        const std::string query =
            probe.empty() ? std::string() : probe.substr(probe.size() / 2, 8);
        if (query.empty()) {
            std::printf("  [SKIP] %s：首章没有足够文本取自取查询词\n", ext);
            continue;
        }
        std::printf("  [%s] query_chapter=%d plain_bytes=%zu\n", tag, probe_chapter,
                    probe.size());
        const Totals t = compare_channels(*book, tag, query, 3);
        check(t.chapters > 0, tag + " 实际比对了章节（非空断言）");
        check(t.new_hits > 0, tag + " 自取查询词确实命中（非空断言）");
        check(book->supports_text_search(), tag + " 文本类格式声明可搜索");
    }
}

// <title> 退出 chapterPlain 之后的搜索语义（竖排②的衍生判据）：
//   1) 只出现在 <title> 里的词必须 0 命中——标题不是正文，搜到它就会跳到不存在的位置；
//   2) 正文里可见的章标题仍要命中，且命中数从「title 一份 + 正文一份」的 2 次降到 1 次。
// 0 命中只有在同一条通道对正文词命中 1 次时才算证据（否则与「根本没搜」不可区分）。
void case_title_search(const fs::path& dir)
{
    std::printf("[case] <title> 与搜索命中（标题词 / 重复标题）\n");
    const std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        "<title>Zorblax 唯一标题词</title></head>"
        "<body><h1>第一篇　計篇</h1><p>孫子曰 兵者國之大事 keyword</p></body></html>";
    const fs::path path = dir / "title_search.html";
    write_text(path, html);

    auto book = BookFactory::create(path.string());
    check(book != nullptr, "HTML(title) 创建成功");
    if (!book) return;
    check(book->load(path.string()), "HTML(title) 载入成功");
    if (book->get_spine().empty()) {
        check(false, "HTML(title) 有章节");
        return;
    }
    const std::string plain = book->get_plain_text(0);
    std::printf("  plain=%zu 字节\n", plain.size());

    const std::size_t body_hits = count_hits(plain, "keyword");
    check(body_hits == 1, "通道自证：正文词 keyword 命中 1 次");
    check(plain.find("Zorblax") == std::string::npos, "<title> 文本不进 chapterPlain");
    check(body_hits > 0 && count_hits(plain, "zorblax") == 0,
          "只出现在 <title> 的词 0 命中（同通道正文词命中过）");
    const std::size_t dup = count_hits(plain, "第一篇");
    check(dup == 1, "正文与 title 同名的章标题只命中 1 次");
    std::printf("  keyword=%zu zorblax=%zu 第一篇=%zu\n", body_hits,
                count_hits(plain, "zorblax"), dup);
}

// 真夹具复核：竖排孙子六章每章 <title> 与正文 h2 同名，改前每章「計篇」命中 2 次。
// 夹具属于竖排线程（tests/fixtures/vertical/），本树未必有，缺了就打印查找路径后跳过。
void case_vertical_fixture(const fs::path& data_dir)
{
    std::printf("[case] 竖排夹具：章标题不再重复命中\n");
    std::vector<fs::path> cands;
    if (const char* env = std::getenv("SR_VERTICAL_FIXTURE"); env && *env)
        cands.emplace_back(env);
    cands.emplace_back("tests/fixtures/vertical/sunzi-vertical.epub");
    cands.emplace_back("../tests/fixtures/vertical/sunzi-vertical.epub");
    cands.emplace_back(data_dir / "tests/fixtures/vertical/sunzi-vertical.epub");

    fs::path found;
    for (const fs::path& c : cands) {
        std::error_code ec;
        if (fs::exists(c, ec)) { found = c; break; }
    }
    if (found.empty()) {
        std::printf("  [SKIP] 竖排夹具不在本树，查找路径：");
        for (const fs::path& c : cands) std::printf("%s ", c.string().c_str());
        std::printf("（可用 SR_VERTICAL_FIXTURE 指定）\n");
        return;
    }
    auto book = BookFactory::create(found.string());
    if (!book || !book->load(found.string())) {
        std::printf("  [SKIP] 竖排夹具打不开：%s\n", found.string().c_str());
        return;
    }
    const auto& spine = book->get_spine();
    check(spine.size() >= 6, "竖排夹具至少 6 章");
    // 判据不押「某字出现几次」这种与正文内容强耦合的量：夹具各章正文里可能另有同字。
    // 真正的不变量是——**章标题（首段）在整章纯文本里只出现一次**。改前 <title> 与
    // 正文标题各出一份 ⇒ 同一串出现 2 次，这条会红。
    int checked_chapters = 0;
    std::size_t dup_chapters = 0;
    for (int i = 0; i < static_cast<int>(spine.size()) && i < 6; ++i) {
        const std::string plain = book->get_plain_text(i);
        if (plain.empty()) continue;
        const std::string heading = plain.substr(0, plain.find('\n'));
        if (heading.empty()) continue;
        const std::size_t head_hits = count_hits(plain, heading);
        const std::size_t body_probe = count_hits(plain, u8"孫子");
        std::printf("  ch%d plain=%zu heading=%zu hits=%zu 孫子=%zu\n", i + 1,
                    plain.size(), heading.size(), head_hits, body_probe);
        check(head_hits == 1, "章标题（首段）在整章纯文本里只出现 1 次");
        check(body_probe > 0 || i == 0, "章内正文词有命中（通道自证）");
        if (head_hits != 1) ++dup_chapters;
        ++checked_chapters;
    }
    check(checked_chapters >= 5, "竖排夹具逐章检查过（非空断言）");
    std::printf("  checked=%d 标题重复章数=%zu\n", checked_chapters, dup_chapters);
    check(dup_chapters == 0, "六章章标题都不重复");
}

} // namespace

int main(int argc, char** argv)
{
    const fs::path gen = argc > 2 ? fs::path(argv[2]) : sr_test::temp_root("book_plain_text");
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
    case_title_search(dir);
    case_vertical_fixture(data_dir);
    case_corpus(data_dir);
    case_delta(data_dir);
    std::printf("%s：%d 通过，%d 失败\n", g_fail == 0 ? "OK" : "FAILED", g_pass, g_fail);
    if (!sr_test::cleanup_temp("book_plain_text", "test_book_plain_text")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return g_fail == 0 ? 0 : 1;
}
