// ErrorReport 无头回归（纯标准库，零 wx）：
//   1) meta_rows：错误码 / 阶段 / 文件按字段出行，空字段不出现，kind 兜底码生效；
//   2) tech_block：按 80 列软换行，且**不切断 UTF-8 多字节字符**；
//   3) report_text：含版本行 + 各字段，空时间不输出时间行；
//   4) 阶段名本地化键缺失时回退英文稳定名，不出现空阶段。
#include "../App/ErrorReport.h"
#include "../Book/LoadFailure.h"
#include "../Core/Lang.h"

#include <cstdio>
#include <fstream>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static bool contains(const std::string& s, const char* needle)
{
    return s.find(needle) != std::string::npos;
}

static std::size_t count_of(const std::string& s, const char* needle)
{
    std::size_t n = 0;
    const std::string pat(needle);
    for (std::size_t pos = s.find(pat); pos != std::string::npos; pos = s.find(pat, pos + pat.size())) ++n;
    return n;
}

// 折行后的 HTML 里，实体不能被 <br> 从中间切断（`&am<br>p;` 是坏 HTML）。
static bool entities_intact(const std::string& html)
{
    std::size_t begin = 0;
    while (true) {
        const std::size_t br = html.find("<br>", begin);
        const std::string segment = html.substr(begin, br == std::string::npos ? std::string::npos : br - begin);
        for (std::size_t i = segment.find('&'); i != std::string::npos; i = segment.find('&', i + 1)) {
            const std::size_t semi = segment.find(';', i);
            if (semi == std::string::npos) return false;
        }
        if (br == std::string::npos) break;
        begin = br + 4;
    }
    return true;
}

// UTF-8 合法性（只看结构，不做完整性校验）：拒绝孤立续字节/截断首字节。
static bool valid_utf8(const std::string& s)
{
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t width = 1;
        if (c < 0x80) width = 1;
        else if ((c & 0xE0) == 0xC0) width = 2;
        else if ((c & 0xF0) == 0xE0) width = 3;
        else if ((c & 0xF8) == 0xF0) width = 4;
        else return false;
        if (i + width > s.size()) return false;
        for (std::size_t k = 1; k < width; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += width;
    }
    return true;
}

static notify::LoadFailureInfo make_failure()
{
    notify::LoadFailureInfo f;
    f.kind    = 3;   // Corrupt
    f.stage   = static_cast<int>(bookfail::LoadErrorStage::Container);
    f.code    = "ZIP-01";
    f.file    = "C:/books/sample.epub";
    f.message = "zip init failed (fsz=0, miniz_err=0)";
    f.detail  = "fsz=0, miniz_err=0";
    return f;
}

int main(int argc, char** argv)
{
    // 回归模式：`test_error_report --paths <文件>` 逐行跑 shorten_path，
    // 只报计数与最坏值（语料回归用，不进正常断言流程）。
    if (argc >= 3 && std::string(argv[1]) == "--paths") {
        std::ifstream in(argv[2], std::ios::binary);
        if (!in) {
            std::printf("paths: cannot open %s\n", argv[2]);
            return 2;
        }
        std::size_t total = 0, invalid = 0, over = 0, empty = 0, maxBytes = 0;
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            ++total;
            const std::string out = errorreport::shorten_path(line);
            if (out.empty()) ++empty;
            if (out.size() > 52) ++over;
            if (!valid_utf8(out)) {
                ++invalid;
                if (invalid <= 5) std::printf("INVALID: %s\n", out.c_str());
            }
            if (out.size() > maxBytes) maxBytes = out.size();
        }
        std::printf("paths=%zu ok=%zu invalid=%zu over=%zu empty=%zu max_bytes=%zu\n",
                    total, total - invalid - over - empty, invalid, over, empty, maxBytes);
        return (invalid || over) ? 1 : 0;
    }
    // 1) meta_rows：三行都出现，且值被转义。
    //    不假设语言包是否存在于 exe 同目录（有表则是中文标签，无表则是 fallback），
    //    所以只数行、只查值，不查标签文案。
    {
        notify::LoadFailureInfo f = make_failure();
        const std::string meta = errorreport::meta_rows(f);
        CHECK(contains(meta, "ZIP-01"));
        CHECK(contains(meta, "C:/books/sample.epub"));
        CHECK(!contains(meta, "&lt;"));
        CHECK(count_of(meta, "<tr>") == 3);                  // 码 / 阶段 / 文件
        CHECK(!errorreport::stage_label(f.stage).empty());    // 阶段行有值（本地化或稳定名）
    }

    // 1b) 只有 kind 时用兜底码；文件为空则不出文件行。
    {
        notify::LoadFailureInfo f;
        f.kind = 1;   // NotFound
        const std::string meta = errorreport::meta_rows(f);
        CHECK(contains(meta, "FS-01"));
        CHECK(!contains(meta, "涉及文件"));
    }

    // 1c) 转义：文件路径里的尖括号不能直出。
    {
        notify::LoadFailureInfo f = make_failure();
        f.file = "C:/a<b>&c.epub";
        const std::string meta = errorreport::meta_rows(f);
        CHECK(contains(meta, "&lt;b&gt;"));
        CHECK(contains(meta, "&amp;"));
    }

    // 1d) 长无空格路径：折行 + <br>，且不把实体切断（表宽靠 error.html 的 table-layout:fixed）。
    {
        notify::LoadFailureInfo f = make_failure();
        f.file = "C:/a<b>&c/" + std::string(200, 'p') + "/book.epub";
        const std::string meta = errorreport::meta_rows(f);
        CHECK(contains(meta, "<br>"));
        CHECK(entities_intact(meta));
        CHECK(contains(meta, "&lt;b&gt;"));
        CHECK(contains(meta, "&amp;"));
        // 每段都不得超过 48 个字符（折算行口径）。
        std::size_t begin = 0, longest = 0;
        while (true) {
            const std::size_t br = meta.find("<br>", begin);
            const std::string seg = meta.substr(begin, br == std::string::npos ? std::string::npos : br - begin);
            longest = seg.size() > longest ? seg.size() : longest;
            if (br == std::string::npos) break;
            begin = br + 4;
        }
        CHECK(longest < 48 * 6);   // 实体最长 &quot;=6 字节，留足余量
    }

    // 1e) lang 回退路径自检（不依赖语言包是否加载）：
    //     未命中 key → fallback；key 为 nullptr → fallback 且不崩；无 fallback → key 本身。
    {
        CHECK(std::string(lang::tr_or("__no_such_key__.a", "FB")) == "FB");
        CHECK(std::string(lang::tr_or(nullptr, "FB")) == "FB");
        CHECK(std::string(lang::tr_or(nullptr, nullptr)).empty());
        CHECK(std::string(lang::tr_or("__no_such_key__.b", nullptr)) == "__no_such_key__.b");
        CHECK(std::string(lang::tr("__no_such_key__.c")) == "__no_such_key__.c");
    }

    // 2) tech_block：80 列软换行 + UTF-8 安全。
    {
        notify::LoadFailureInfo f;
        f.detail = std::string(200, 'x');
        const std::string tech = errorreport::tech_block(f);
        std::size_t line_length = 0;
        for (char c : tech) {
            if (c == '\n') { CHECK(line_length <= 80); line_length = 0; }
            else ++line_length;
        }
        CHECK(line_length <= 80);
        CHECK(valid_utf8(tech));
    }
    {
        notify::LoadFailureInfo f;
        f.detail = std::string();  // 中文重复，测试多字节边界
        for (int i = 0; i < 60; ++i) f.detail += "路径";
        const std::string tech = errorreport::tech_block(f);
        CHECK(valid_utf8(tech));
        CHECK(!tech.empty());
    }
    {
        notify::LoadFailureInfo f;   // 空 detail 不产出技术块
        CHECK(errorreport::tech_block(f).empty());
    }

    // 3) report_text：版本行 + 字段；空时间不输出时间行。
    {
        const notify::LoadFailureInfo f = make_failure();
        const std::string text = errorreport::report_text(f, "2026-12-19 21:00:00");
        CHECK(contains(text, "ZIP-01"));
        CHECK(contains(text, "sample.epub"));
        CHECK(contains(text, "2026-12-19 21:00:00"));
        CHECK(contains(text, "miniz_err=0"));

        const std::string no_time = errorreport::report_text(f, "");
        CHECK(!contains(no_time, "2026-12-19"));
    }

    // 4) 阶段名：未知阶段返回空串，已知阶段非空。
    {
        CHECK(errorreport::stage_label(static_cast<int>(bookfail::LoadErrorStage::Probe)).size() > 0);
        CHECK(errorreport::stage_label(0).empty());
        CHECK(std::string(bookfail::stage_name(bookfail::LoadErrorStage::Manifest)) == "manifest");
        CHECK(std::string(bookfail::default_code(4)) == "DRM-01");
        CHECK(std::string(bookfail::default_code(0)).empty());
    }

    // 5) shorten_path：错误页那一行路径。语义锁两件事——
    //    ① 够短就整条照显（只归一分隔符，不改写调用方给的路径）；
    //    ② 超长收敛成「最近一级目录 + 文件名」，且永不越过 52 字节上界。
    {
        CHECK(errorreport::shorten_path("sample.epub") == "sample.epub");
        const std::string winPath = "C:\\books\\sample.epub";
        CHECK(errorreport::shorten_path(winPath) == "C:/books/sample.epub");
        CHECK(errorreport::shorten_path("") == "");

        // 边界：正好 max_len 不截断，多 1 字节才收敛（锁「含等号」语义）
        const std::string exactly(52, 'a');
        CHECK(errorreport::shorten_path(exactly) == exactly);
        CHECK(errorreport::shorten_path(std::string(53, 'a')).size() <= 52);

        // 深目录 + 短文件名：省略号在最前，最近一级目录与文件名都保留
        const std::string deep =
            "C:/Users/somebody/Desktop/SimpleReader_AI/very/deep/nested/folder/books/sample.djvu";
        const std::string shortDeep = errorreport::shorten_path(deep);
        CHECK(shortDeep.size() <= 52);
        CHECK(shortDeep.rfind("...", 0) == 0);
        CHECK(contains(shortDeep, "books/sample.djvu"));

        // 反向用例：文件名本身超长时仍 <= 52，且保留结尾（扩展名不丢）
        const std::string longName = "C:/x/" + std::string(80, 'n') + ".djvu";
        const std::string shortName = errorreport::shorten_path(longName);
        CHECK(shortName.size() <= 52);
        CHECK(shortName.size() > 5 && shortName.substr(shortName.size() - 5) == ".djvu");
    }

    // 6) shorten_path 的 UTF-8 边界：按字节预算切片绝不能切在汉字中间。
    //    语料里最常见的是「中文目录 + 中文文件名」，而随机一条路径若落在字符
    //    边界上（DRM 那本就恰好如此），只测一本必然漏 —— 所以这里同时断言
    //    「≤ 52 字节」与「结果本身是合法 UTF-8」。
    {
        // 纯中文深目录 + 中文文件名：父目录前缀会被砍，砍点极易落在汉字中间
        const std::string cn =
            "C:/用户/桌面/电子书资料/数学/All the Mathematics You Missed - 加里蒂 佩德森"
            "/扫描版-高等数学精选.djvu";
        const std::string cnShort = errorreport::shorten_path(cn);
        CHECK(cnShort.size() <= 52);
        CHECK(valid_utf8(cnShort));
        CHECK(contains(cnShort, "/"));

        // 中英混排（目录中文、文件名英文）：文件名必须整段保留
        const std::string mixed =
            "C:/用户/桌面/电子书资料/数学/线性代数/Linear Algebra Done Right - Axler.djvu";
        const std::string mixedShort = errorreport::shorten_path(mixed);
        CHECK(mixedShort.size() <= 52);
        CHECK(valid_utf8(mixedShort));
        CHECK(contains(mixedShort, "Linear Algebra Done Right - Axler.djvu"));

        // 反向用例：文件名本身超长且以汉字结尾 —— 保留结尾时不能留半个字
        const std::string cnLongName =
            "C:/x/" + std::string(20, 'n') + "中文文件名超长测试案例专用于边界验证.djvu";
        const std::string cnLongShort = errorreport::shorten_path(cnLongName);
        CHECK(cnLongShort.size() <= 52);
        CHECK(valid_utf8(cnLongShort));
        CHECK(cnLongShort.size() > 5 && cnLongShort.substr(cnLongShort.size() - 5) == ".djvu");

        // 4 字节序列分支：真实语料里没有 CJK 扩展区/emoji 文件名，只能靠合成用例。
        // 起点若落在 4 字节字符的中间，utf8_align_start 必须一路前移到它的首字节。
        const std::string emoji =
            "C:/用户/桌面/电子书资料/数学/线性代数/教材📚线性代数及其应用第三版.djvu";
        const std::string emojiShort = errorreport::shorten_path(emoji);
        CHECK(emojiShort.size() <= 52);
        CHECK(valid_utf8(emojiShort));
    }

    // 7) 反向守卫（对着修复前的语义断）：把「纯字节切片」的旧实现留在测试里当参考，
    //    要求同一批中文路径在旧实现下必须产出非法 UTF-8、在新实现下必须合法。
    //    语义按 SIMP-21 的固定口径：纯字节切片 + max_len=52 + 「正好 52 不截断」。
    //    只断「旧实现有红」不够，还要断「新实现全绿」，否则把参考实现做成一律非法也能过。
    {
        auto old_shorten = [](const std::string& path, std::size_t max_len) {
            std::string p = path;
            for (char& c : p) { if (c == '\\') c = '/'; }
            while (!p.empty() && p.back() == '/') p.pop_back();
            if (p.size() <= max_len) return p;
            const std::size_t last = p.rfind('/');
            const std::string name = (last == std::string::npos) ? p : p.substr(last + 1);
            std::string parent;
            if (last != std::string::npos) {
                const std::size_t prev = (last == 0) ? std::string::npos : p.rfind('/', last - 1);
                parent = (prev == std::string::npos) ? p.substr(0, last) : p.substr(prev + 1, last - prev - 1);
            }
            const std::string tail = parent.empty() ? name : parent + "/" + name;
            if (tail.size() + 3 <= max_len) return "..." + tail;
            if (name.size() + 3 >= max_len) return "..." + name.substr(name.size() - (max_len - 3));
            const std::size_t keep = max_len - 3 - 1 - name.size();
            return "..." + parent.substr(parent.size() - keep) + "/" + name;
        };

        // 三条来自真实语料的形状（深中文目录 + 长中文书名），截断点落在汉字中间
        const std::string samples[] = {
            "C:/用户/桌面/电子书资料/数学/线性代数/线性代数及其应用第三版 - 中文翻译组.djvu",
            "C:/用户/桌面/现代汉语语法研究/现代汉语语法研究教程 - 陆俭明.epub",
            "D:/文档/扫描件/高等数学精选习题集（上册）第三版修订版 - 高等教育出版社.djvu",
        };
        for (const std::string& s : samples) {
            const std::string byOld = old_shorten(s, 52);
            const std::string byNew = errorreport::shorten_path(s, 52);
            CHECK(!valid_utf8(byOld));   // 参考实现：必须被这个缺陷打中
            CHECK(valid_utf8(byNew));    // 现实现：必须干净
            CHECK(byNew.size() <= 52);
        }
    }

    if (g_fail == 0) std::printf("test_error_report: OK\n");
    return g_fail ? 1 : 0;
}
