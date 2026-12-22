#include "PlainText.h"

#include <cctype>
#include <cstring>

namespace booktext {
namespace {

// 块级元素：边界处留一个段落分隔（<p></p> 之间的 '\n' 在旧口径里被折叠成空格）。
bool is_block_tag(const std::string& tag)
{
    static const char* kBlocks[] = {
        "p", "div", "br", "li", "ul", "ol", "dl", "dt", "dd", "tr", "td", "th",
        "table", "blockquote", "pre", "section", "article", "header", "footer",
        "h1", "h2", "h3", "h4", "h5", "h6", "hr", "figure", "figcaption", "nav",
        "aside", "main", "body", "html", "center", "caption",
    };
    for (const char* b : kBlocks) {
        if (tag == b) return true;
    }
    return false;
}

// 内容整体不进纯文本的标签：读音（rt/rtc/rp）、不可见块（style/script）与文档头（head）。
// head 整块跳过：里面除了 <title> 还有 meta/link/style，而 <title> 是元数据不是正文——
// 漏掉它会让「纯文本派生的排版」（竖排按 chapterPlain 排）把章标题排两遍（<title> 与
// <h1> 各一次），字数/搜索命中也会多算一次。畸形书把正文写进 head 的情况按既有
// skip 语义处理：整块丢弃，直到 </head>；未闭合则其后内容一并丢弃（与 script/style 同口径）。
bool is_dropped_tag(const std::string& tag)
{
    return tag == "rt" || tag == "rtc" || tag == "rp" || tag == "script" || tag == "style" ||
           tag == "head" || tag == "title";
}

// RubyMarkup 会把 <rt> 改写成 <span class="ruby-anno" …>读音</span>，
// 所以「注音不进正文」还必须在属性层识别一次，否则 EPUB 的读音会以 span 文本形式漏进来。
bool has_ruby_anno_class(std::string_view tag_text)
{
    const auto pos = tag_text.find("class");
    if (pos == std::string_view::npos) return false;
    std::size_t p = pos + 5;
    while (p < tag_text.size() && std::isspace(static_cast<unsigned char>(tag_text[p]))) ++p;
    if (p >= tag_text.size() || tag_text[p] != '=') return false;
    ++p;
    while (p < tag_text.size() && std::isspace(static_cast<unsigned char>(tag_text[p]))) ++p;
    if (p >= tag_text.size()) return false;
    char quote = 0;
    if (tag_text[p] == '"' || tag_text[p] == '\'') {
        quote = tag_text[p];
        ++p;
    }
    const std::size_t start = p;
    while (p < tag_text.size()) {
        const char c = tag_text[p];
        if (quote ? c == quote : (std::isspace(static_cast<unsigned char>(c)) || c == '>')) break;
        ++p;
    }
    return tag_text.substr(start, p - start).find("ruby-anno") != std::string_view::npos;
}

void push_paragraph_break(std::string& out)
{
    // 连续块只保留一个段落分隔；行首不产生前导换行。
    if (out.empty()) return;
    if (out.back() == '\n') return;
    // 段落末尾不留空格：源里的行尾空白在段落边界处不产生字符，
    // 否则 TXT 快路径（逐行 trim）与这里就不再逐字节相等。
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty() || out.back() == '\n') return;
    out += '\n';
}

void push_char(std::string& out, char c)
{
    if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
        // 段内空白折叠为单个空格；行首/行尾不留空格。
        if (out.empty() || out.back() == ' ' || out.back() == '\n') return;
        out += ' ';
        return;
    }
    out += c;
}

} // namespace

std::string from_html(std::string_view html)
{
    std::string out;
    out.reserve(html.size());
    // 跳过区：一次只有一个（注音块 / style / script 内部不再嵌同类块）。
    std::string skip_tag;
    int skip_depth = 0;

    for (std::size_t i = 0; i < html.size(); ++i) {
        const char ch = html[i];

        if (ch != '<') {
            if (skip_depth > 0) continue;
            if (ch == '&') {
                struct Ent { const char* name; char value; bool drop; };
                static const Ent kEnts[] = {
                    { "&amp;", '&', false }, { "&lt;", '<', false }, { "&gt;", '>', false },
                    { "&nbsp;", ' ', false }, { "&quot;", '"', false }, { "&#39;", '\'', false },
                    { "&#8203;", 0, true },   // 零宽空格：RubyMarkup 撑行盒用，不是正文
                };
                bool matched = false;
                for (const Ent& e : kEnts) {
                    const std::size_t n = std::strlen(e.name);
                    if (html.compare(i, n, e.name) != 0) continue;
                    if (!e.drop) push_char(out, e.value);
                    i += n - 1;
                    matched = true;
                    break;
                }
                if (matched) continue;
            }
            // 源码里直接出现的 UTF-8 零宽空格（E2 80 8B）同样丢弃，避免切断子串搜索。
            if (static_cast<unsigned char>(ch) == 0xE2 && i + 2 < html.size() &&
                html.compare(i, 3, "\xE2\x80\x8B") == 0) {
                i += 2;
                continue;
            }
            push_char(out, ch);
            continue;
        }

        // 扫到标签结束的 '>'：引号内的 '>' 不算（旧口径在这里会截断标签，把属性值当正文）。
        std::size_t m = i + 1;
        bool in_quote = false;
        for (; m < html.size(); ++m) {
            const char c = html[m];
            if (c == '"' || c == '\'') {
                in_quote = !in_quote;
            } else if (!in_quote && c == '>') {
                break;
            }
        }
        const std::size_t tag_end = (m < html.size()) ? m : html.size() - 1;
        const std::string_view tag_text = html.substr(i, tag_end - i + 1);

        std::size_t p = 1;
        bool closing = false;
        if (p < tag_text.size() && tag_text[p] == '/') {
            closing = true;
            ++p;
        }
        while (p < tag_text.size() && std::isspace(static_cast<unsigned char>(tag_text[p]))) ++p;
        std::size_t q = p;
        while (q < tag_text.size() && std::isalpha(static_cast<unsigned char>(tag_text[q]))) ++q;
        std::string tag;
        tag.reserve(q - p);
        for (std::size_t t = p; t < q; ++t) {
            tag += static_cast<char>(std::tolower(static_cast<unsigned char>(tag_text[t])));
        }
        const bool self_closing = tag_text.size() >= 2 && tag_text[tag_text.size() - 2] == '/';
        i = tag_end;

        if (skip_depth > 0) {
            if (tag == skip_tag) {
                if (closing) {
                    --skip_depth;
                } else if (!self_closing) {
                    ++skip_depth;
                }
                if (skip_depth == 0) skip_tag.clear();
            }
            continue;
        }
        if (tag.empty()) continue;

        if (!closing && (is_dropped_tag(tag) || has_ruby_anno_class(tag_text))) {
            ++skip_depth;
            skip_tag = tag;
            continue;
        }
        if (is_block_tag(tag)) push_paragraph_break(out);
    }

    while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
    return out;
}

} // namespace booktext
