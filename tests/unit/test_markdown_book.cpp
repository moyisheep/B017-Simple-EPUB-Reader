// Markdown 阅读链路用例：GFM 元素（标题/列表/代码块/强调/链接/表格/删除线）
// 与「未闭合标记不崩、不吞正文」。
//
// 断言全部落在渲染出来的 HTML 结构上（<h1>…</h1>、<table>、<del> 等），
// 因为这些结构就是排版层真正吃进去的输入；只断言「非空」无法发现
// 「标记被当正文吞掉」这类静默降级。
#include "../Book/MarkdownBook.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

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

void check_has(const std::string& hay, const std::string& needle, const std::string& what) {
    if (hay.find(needle) == std::string::npos) {
        std::printf("FAIL: %s\n  missing=[%s]\n", what.c_str(), needle.c_str());
        ++g_fail;
    } else {
        ++g_pass;
    }
}

void check_lacks(const std::string& hay, const std::string& needle, const std::string& what) {
    if (hay.find(needle) != std::string::npos) {
        std::printf("FAIL: %s\n  unexpected=[%s]\n", what.c_str(), needle.c_str());
        ++g_fail;
    } else {
        ++g_pass;
    }
}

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

// 单文档 Markdown：spine 只有一项，href 为 "#doc"。
std::string doc_html(MarkdownBook& book) {
    const std::vector<OCFRef>& spine = book.get_spine();
    if (spine.empty()) return {};
    return book.get_string(spine[0].href);
}

} // namespace

int main(int argc, char** argv) {
    const fs::path gen = argc > 2 ? fs::path(argv[2])
                                  : fs::temp_directory_path() / "sr-testdata-gen";
    std::error_code ec;
    fs::create_directories(gen, ec);
    const fs::path dir = gen / "md_cov";
    fs::create_directories(dir, ec);

    // ---------------- 1. GFM 元素全量 ----------------
    {
        const std::string md =
            "# 一级标题\n"
            "\n"
            "正文首段，含 **粗体** 与 *斜体* 与 ~~删除~~。\n"
            "\n"
            "## 二级标题\n"
            "\n"
            "### 三级标题\n"
            "\n"
            "- 列表项一\n"
            "- 列表项二\n"
            "\n"
            "```cpp\n"
            "int x = 1;\n"
            "```\n"
            "\n"
            "[链接文字](https://example.com/a?b=1)\n"
            "\n"
            "| 列一 | 列二 |\n"
            "| --- | --- |\n"
            "| 甲 | 乙 |\n";
        const fs::path p = dir / "gfm_all.md";
        check(write_bytes(p, md), "写入 gfm_all.md");
        MarkdownBook b;
        check(b.load(p.u8string()), "GFM 全量样本能打开");
        const std::string html = doc_html(b);
        check(!html.empty(), "GFM 全量样本：正文非空");

        check_has(html, "<h1>一级标题</h1>", "一级标题：<h1> 且文本逐字符");
        check_has(html, "<h2>二级标题</h2>", "二级标题：<h2> 层级正确");
        check_has(html, "<h3>三级标题</h3>", "三级标题：<h3> 层级正确");
        check_has(html, "<strong>粗体</strong>", "强调：**粗体** → <strong>");
        check_has(html, "<em>斜体</em>", "强调：*斜体* → <em>");
        check_has(html, "<del>删除</del>", "删除线：~~删除~~ → <del>（GFM 扩展生效）");
        check_has(html, "<li>列表项一</li>", "列表：第 1 项");
        check_has(html, "<li>列表项二</li>", "列表：第 2 项");
        check_has(html, "<ul>", "列表：无序列表容器");
        check_has(html, "<pre><code class=\"language-cpp\">", "代码块：带语言标记的 <pre><code>");
        check_has(html, "int x = 1;", "代码块：内容逐字符保留");
        check_has(html, "<a href=\"https://example.com/a?b=1\">链接文字</a>",
                  "链接：href 与文字逐字符");
        check_has(html, "<table>", "表格：<table> 容器（GFM 扩展生效）");
        check_has(html, "<th>列一</th>", "表格：表头单元格");
        check_has(html, "<td>甲</td>", "表格：数据单元格");
        check_eq(b.get_title(), "一级标题", "标题取首个 ATX 标题");

        // 行内标记不应作为字面量残留。
        check_lacks(html, "**粗体**", "强调：星号未作为字面量残留");
        check_lacks(html, "| 列一 |", "表格：管道表格未作为字面量残留");
    }

    // ---------------- 2. 未闭合标记 ----------------
    {
        const std::string md = "# 标题\n\n**未闭合\n下一行正文\n";
        const fs::path p = dir / "unclosed.md";
        check(write_bytes(p, md), "写入 unclosed.md");
        MarkdownBook b;
        check(b.load(p.u8string()), "未闭合 ** 的文档能打开（不崩）");
        const std::string html = doc_html(b);
        check_has(html, "**未闭合", "未闭合 **：标记按字面保留，正文不被吞");
        check_has(html, "下一行正文", "未闭合 **：后续正文仍在");
        check_eq(b.get_title(), "标题", "未闭合 **：标题仍正确");
    }
    {
        // 反引号代码围栏未闭合：cmark 会把余下内容当一个代码块（标准行为），
        // 关键是不能崩、不能丢标题。
        const std::string md = "# 围栏\n\n```\n未闭合代码块\n";
        const fs::path p = dir / "unclosed_fence.md";
        check(write_bytes(p, md), "写入 unclosed_fence.md");
        MarkdownBook b;
        check(b.load(p.u8string()), "未闭合代码围栏的文档能打开（不崩）");
        check_eq(b.get_title(), "围栏", "未闭合代码围栏：标题仍正确");
        check_has(doc_html(b), "未闭合代码块", "未闭合代码围栏：内容保留在 <pre> 内");
    }
    {
        // 表格分隔行写了但列数不齐：GFM 会退化为普通段落，不得崩。
        const std::string md = "| a | b |\n| --- |\n| 1 | 2 | 3 |\n";
        const fs::path p = dir / "table_mismatch.md";
        check(write_bytes(p, md), "写入 table_mismatch.md");
        MarkdownBook b;
        check(b.load(p.u8string()), "列数不齐的表格能打开（不崩）");
        const std::string html = doc_html(b);
        check(html.find("a") != std::string::npos || html.find("1") != std::string::npos,
              "列数不齐的表格：内容仍出现在正文里");
    }
    {
        // "#" 后无空格不是 ATX 标题（CommonMark 语义）：应保持段落文本。
        const std::string md = "#不是标题\n\n正文\n";
        const fs::path p = dir / "hash_nospace.md";
        check(write_bytes(p, md), "写入 hash_nospace.md");
        MarkdownBook b;
        check(b.load(p.u8string()), "'# 无空格' 的文档能打开");
        check_lacks(doc_html(b), "<h1>", "'# 无空格' 不产生 <h1>（CommonMark 语义）");
        check_eq(b.get_title(), "hash_nospace", "无 ATX 标题时标题回退文件名");
    }

    // ---------------- 3. 空与坏输入 ----------------
    {
        const fs::path p = dir / "empty.md";
        check(write_bytes(p, ""), "写入 empty.md");
        MarkdownBook b;
        check(!b.load(p.u8string()), "0 字节 Markdown 必须 load 失败");
        check(!b.get_error().empty(), "0 字节 Markdown：有可展示的错误文案");
        check(b.load_error_kind() == LoadErrorKind::Corrupt, "0 字节 Markdown：错误类别 Corrupt");
    }
    {
        const fs::path missing = dir / "nope.md";
        MarkdownBook b;
        check(!b.load(missing.u8string()), "不存在的 Markdown 必须 load 失败");
        check(b.load_error_kind() == LoadErrorKind::NotFound,
              "不存在的 Markdown：错误类别 NotFound");
    }
    {
        // UTF-8 BOM + 中文：BOM 不得渗进第一个标题文本。
        const std::string md = "\xEF\xBB\xBF" "# 中文标题\n\n正文一段。\n";
        const fs::path p = dir / "bom.md";
        check(write_bytes(p, md), "写入 bom.md");
        MarkdownBook b;
        check(b.load(p.u8string()), "带 BOM 的 Markdown 能打开");
        check_eq(b.get_title(), "中文标题", "带 BOM：标题解码逐字符（BOM 未渗入）");
        check_has(doc_html(b), "<p>正文一段。</p>", "带 BOM：正文段落逐字符");
    }

    // ---------------- 4. 格式标识 ----------------
    {
        const std::string md = "# 格式\n\n正文。\n";
        const fs::path p = dir / "format.md";
        check(write_bytes(p, md), "写入 format.md");
        MarkdownBook b;
        check(b.load(p.u8string()), "格式样本能打开");
        BookFormatInfo info = b.format_info();
        check_eq(info.format_name, "Markdown", "format_info：格式名 = Markdown");
        bool has_gfm = false;
        for (const std::string& f : info.features) {
            if (f == bookfmt::kGfm) has_gfm = true;
        }
        check(has_gfm, "format_info：声明 GFM 特性");
        check_eq(b.get_version(), "MARKDOWN", "get_version = MARKDOWN");
    }

    std::printf("test_markdown_book: pass=%d fail=%d gap=%d\n", g_pass, g_fail, g_gap);
    if (g_pass == 0) {
        std::printf("FAIL: 没有任何断言真正执行\n");
        return 1;
    }
    return g_fail == 0 ? 0 : 1;
}
