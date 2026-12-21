// Markdown 阅读链路用例：GFM 元素（标题/列表/代码块/强调/链接/表格/删除线）
// 与「未闭合标记不崩、不吞正文」。
//
// 断言全部落在渲染出来的 HTML 结构上（<h1>…</h1>、<table>、<del> 等），
// 因为这些结构就是排版层真正吃进去的输入；只断言「非空」无法发现
// 「标记被当正文吞掉」这类静默降级。
#include "../Book/MarkdownBook.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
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
                                  : sr_test::temp_root("markdown_book");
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

    // ---------------- 字数统计：锁外累加的契约 ----------------
    // get_total_words() 在锁内只取快照、锁外计数（整册统计要跑数百毫秒，持锁会把
    // UI 线程的 format_info/set_book 整段挡住）。这里守三条契约：
    //   ① 结果与「单独实例」口径逐字相等（锁外累加不改变数字）；
    //   ② 并发取字数一致（不会读到半成品）；
    //   ③ 统计进行中换书，不把上一本的词数写进新文档。
    {
        std::string big;
        for (int i = 0; i < 4000; ++i) {
            big += "第 " + std::to_string(i + 1) + " 行：山川之美，古来共谈。高峰入云，清流见底。\n";
        }
        const fs::path p_big = dir / "words_big.md";
        check(write_bytes(p_big, big), "写入 words_big.md");
        const fs::path p_small = dir / "words_small.md";
        check(write_bytes(p_small, "# 小文档\n\n只有一行字。\n"), "写入 words_small.md");

        MarkdownBook big_book;
        check(big_book.load(p_big.u8string()), "大文档能打开（字数用例前置）");
        const size_t words_big = big_book.get_total_words();
        check(words_big > 0, "大文档字数非零（被测对象真被验到）");
        check(big_book.get_total_words() == words_big, "重复取字数结果一致");

        MarkdownBook small_book;
        check(small_book.load(p_small.u8string()), "小文档能打开（字数用例前置）");
        const size_t words_small = small_book.get_total_words();
        check(words_small > 0 && words_small < words_big, "小文档字数非零且小于大文档");

        MarkdownBook conc;
        check(conc.load(p_big.u8string()), "并发用例：大文档能打开");
        size_t w1 = 0, w2 = 0;
        std::thread t1([&conc, &w1] { w1 = conc.get_total_words(); });
        std::thread t2([&conc, &w2] { w2 = conc.get_total_words(); });
        t1.join();
        t2.join();
        check(w1 == words_big && w2 == words_big,
              "并发取字数 = 单独实例口径（两次都相等）");

        MarkdownBook swap;
        check(swap.load(p_big.u8string()), "换书用例：大文档能打开");
        size_t inflight = 0;
        std::thread t3([&swap, &inflight] { inflight = swap.get_total_words(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        check(swap.load(p_small.u8string()), "统计进行中换书能成功");
        t3.join();
        check(swap.get_total_words() == words_small,
              "换书后字数 = 新书口径（上一本词数不残留）");
        // 在途统计的合法结果有三种，全部是「某一本的完整计数」，缺的任何中间值都是半成品：
        //   0          = 取快照时新文档还没开始数（doc_serial 已变，缓存未写，交回 0）；
        //   words_big  = 换书前就取到旧书快照并算完（机器空闲时的常态）；
        //   words_small= 机器忙，sleep_for(5 ms) 后调度先跑完 swap.load，t3 才开始数新书。
        // 早期版本只允许 {0, words_big}，负载高时会偶发把第三种合法结果判红（SIMP-20 实测
        // 15 次 1 次 inflight == words_small == 8）。「不给半成品」这条不变量本身不变，
        // 由本断言 + 上一条「换书后字数 = 新书口径」共同咬住：若 doc_serial 比对被去掉，
        // 旧书词数会写进新文档，上一条立刻红。
        check(inflight == 0 || inflight == words_big || inflight == words_small,
              "在途统计只可能交出某一本的完整词数或 0（不含半成品）");

        // ④ 统计期间 UI 侧查询不再被锁挡住：旧实现在整段统计里持 impl->mtx，
        //    format_info() 要等统计结束才返回（实测 21 MB 时 6 ms → 900 ms）。
        std::string huge;
        huge.reserve(1 << 20);
        for (int i = 0; i < 15000; ++i) {
            huge += "第 " + std::to_string(i + 1) +
                    " 行：山川之美，古来共谈。高峰入云，清流见底。两岸石壁，五色交辉。\n";
        }
        const fs::path p_huge = dir / "words_huge.md";
        check(write_bytes(p_huge, huge), "写入 words_huge.md");
        MarkdownBook huge_book;
        check(huge_book.load(p_huge.u8string()), "字数延迟用例：文档能打开");
        double count_ms = 0.0;
        std::thread t4([&huge_book, &count_ms] {
            const auto t0 = std::chrono::steady_clock::now();
            (void)huge_book.get_total_words();
            count_ms = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - t0).count();
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const auto tq = std::chrono::steady_clock::now();
        (void)huge_book.format_info();
        const double query_ms = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - tq).count();
        t4.join();
        // 判据前提：这次统计确实跑得够久，否则测不出争用。
        check(count_ms > 20.0, "字数统计耗时 > 20 ms（延迟判据前提成立）");
        check(query_ms * 4.0 < count_ms,
              "统计期间的 format_info 延迟 < 统计时长的 1/4（不持锁计数）");
    }

    // ---------------- 分片解析：与整册解析逐字节等价 ----------------
    // 分片把峰值内存从「整册 AST」压到「单片 AST」，但切点若落在列表/引用/代码块/
    // 原始 HTML 块内部，块结构就会被切成两份。这里守的判据是硬不变量：
    // 分片产出的 HTML 必须与整册单次解析逐字节相同（含随机切点强行落在禁区）。
    {
        const auto setenv_kv = [](const char* k, const char* v) {
#ifdef _WIN32
            _putenv_s(k, v);
#else
            setenv(k, v, 1);
#endif
        };
        const auto book_html = [](MarkdownBook& book) {
            std::string all;
            for (const auto& ref : book.get_spine()) all += book.get_string(ref.href);
            return all;
        };
        // 同一份文本：整册解析 vs 分片解析（片数 3、阈值降到 1 字节让夹具也走分片）。
        const auto html_with = [&](const fs::path& p, const char* slices, const char* cuts) {
            setenv_kv("SR_MD_CHUNKED_MIN_BYTES", "1");
            setenv_kv("SR_MD_CHUNKED_SLICES", slices);
            setenv_kv("SR_MD_CHUNKED_CUTS", cuts ? cuts : "");
            MarkdownBook b;
            if (!b.load(p.u8string())) return std::string("<LOAD-FAILED>");
            return book_html(b);
        };

        struct SplitCase {
            const char* name;
            std::string md;
        };
        std::vector<SplitCase> cases;
        {
            std::string longparas;
            for (int i = 0; i < 60; ++i)
                longparas += "第 " + std::to_string(i + 1) + " 段：" +
                             std::string(400, 'a') + "\n\n";
            cases.push_back({"长段落", longparas});
        }
        {
            std::string oneline = "# 单行\n\n" + std::string(8000, 'b') + "\n\n尾段。\n";
            cases.push_back({"超长单行", oneline});
        }
        {
            std::string fences;
            for (int i = 0; i < 20; ++i) {
                fences += "## 代码 " + std::to_string(i + 1) + "\n\n```cpp\nint f" +
                          std::to_string(i) + "() {\n  return " + std::to_string(i) +
                          ";\n}\n```\n\n后面还有正文段落" + std::to_string(i) + "。\n\n";
            }
            cases.push_back({"嵌套代码块", fences});
        }
        {
            std::string tables;
            for (int i = 0; i < 20; ++i) {
                tables += "## 表 " + std::to_string(i + 1) + "\n\n| a | b |\n|---|---|\n| " +
                          std::to_string(i) + " | x |\n| y | z |\n\n说明段落。\n\n";
            }
            cases.push_back({"表格", tables});
        }
        {
            std::string lists;
            for (int i = 0; i < 15; ++i) {
                lists += "- 项 " + std::to_string(i + 1) + " 第一层\n\n  - 子项 A\n  - 子项 B\n\n" +
                         "  1. 有序一\n  2. 有序二\n\n  续段落在列表项里。\n\n";
            }
            lists += "列表之后的段落。\n";
            cases.push_back({"列表套列表", lists});
        }
        {
            std::string rawhtml =
                "<div>\n\n块里的空行不该被切。\n\n</div>\n\n<pre>\n代码\n\n空行\n</pre>\n\n"
                "普通段落。\n\n<!-- 注释\n\n跨空行 -->\n\n结尾段落。\n";
            cases.push_back({"内联 HTML 块", rawhtml});
        }
        {
            std::string refs;
            refs += "[ref1]: https://example.com/1\n[ref2]: https://example.com/2\n\n";
            refs += "# 引用定义\n\n见 [ref1] 与 [ref2]。\n\n";
            for (int i = 0; i < 20; ++i)
                refs += "段落 " + std::to_string(i) + "，再见 [ref1]。\n\n";
            cases.push_back({"链接引用定义", refs});
        }

        for (const auto& c : cases) {
            const fs::path p = dir / (std::string("split_") + std::to_string(g_pass + g_fail) + ".md");
            check(write_bytes(p, c.md), std::string("写入分片夹具 ") + c.name);
            const std::string whole = html_with(p, "1", nullptr);
            const std::string chunked = html_with(p, "3", nullptr);
            check(whole != "<LOAD-FAILED>" && !whole.empty(),
                  std::string("整册解析非空（") + c.name + "）");
            check(whole == chunked, std::string("分片输出与整册逐字节相同（") + c.name + "）");
        }

        // 随机切点：无论落在哪里，结果都必须与整册相同（落在禁区时策略会挪到最近安全
        // 边界或退回整册，两者都是等价路径）。
        {
            std::string big;
            big.reserve(300 * 1024);
            for (int i = 0; big.size() < 200 * 1024; ++i) {
                big += "## 小节 " + std::to_string(i + 1) + "\n\n正文段落 " + std::to_string(i + 1) +
                       "：" + std::string(120, 'c') + "\n\n";
                if (i % 5 == 0)
                    big += "- 列表项 " + std::to_string(i) + "\n- 列表项 B\n\n";
                if (i % 7 == 0) big += "```\ncode " + std::to_string(i) + "\n\nmore\n```\n\n";
                if (i % 9 == 0) big += "| h1 | h2 |\n|----|----|\n| a | b |\n\n";
            }
            const fs::path p = dir / "split_random.md";
            check(write_bytes(p, big), "写入随机切点夹具");
            const std::string whole = html_with(p, "1", nullptr);
            check(!whole.empty(), "随机切点：整册解析非空");
            std::srand(20261221);
            int mismatches = 0;
            int moved = 0;
            for (int iter = 0; iter < 200; ++iter) {
                char cuts[96] = {0};
                const int n = 1 + (std::rand() % 3);
                int off = 0;
                for (int k = 0; k < n; ++k) {
                    const size_t offv = static_cast<size_t>(std::rand()) % (big.size() - 1) + 1;
                    off += std::snprintf(cuts + off, sizeof(cuts) - static_cast<size_t>(off),
                                         k ? ",%zu" : "%zu", offv);
                }
                const std::string got = html_with(p, "3", cuts);
                if (got != whole) ++mismatches;
                if (std::strstr(cuts, ",") != nullptr) ++moved;
            }
            check(mismatches == 0, "200 组随机切点：分片输出全部与整册逐字节相同");
            check(moved > 50, "随机切点用例里多切点样本 > 50（判据不是空集）");
        }
        setenv_kv("SR_MD_CHUNKED_CUTS", "");
        setenv_kv("SR_MD_CHUNKED_MIN_BYTES", "");
        setenv_kv("SR_MD_CHUNKED_SLICES", "");
    }
    std::printf("test_markdown_book: pass=%d fail=%d gap=%d\n", g_pass, g_fail, g_gap);
    if (g_pass == 0) {
        std::printf("FAIL: 没有任何断言真正执行\n");
        return 1;
    }
    if (!sr_test::cleanup_temp("markdown_book", "test_markdown_book")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return g_fail == 0 ? 0 : 1;
}
