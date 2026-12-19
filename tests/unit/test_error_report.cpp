// ErrorReport 无头回归（纯标准库，零 wx）：
//   1) facts_html：阶段/文件/格式/条目/错误码按字段出行（sr-facts-row 5 行），
//      空字段不出现，kind 兜底码生效；
//   2) detail_text：按 88 列软换行（含 / \ : ; . , 二次断点），且**不切断 UTF-8 多字节字符**；
//   3) report_text：含版本行 + 各字段，空时间不输出时间行；
//   4) 阶段名本地化键缺失时回退英文稳定名，不出现空阶段。
#include "../App/ErrorReport.h"
#include "../Book/LoadFailure.h"
#include "../Core/Lang.h"

#include <cstdio>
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

int main()
{
    // 1) meta_rows：三行都出现，且值被转义。
    //    不假设语言包是否存在于 exe 同目录（有表则是中文标签，无表则是 fallback），
    //    所以只数行、只查值，不查标签文案。
    {
        notify::LoadFailureInfo f = make_failure();
        const std::string meta = errorreport::facts_html(f);
        CHECK(contains(meta, "ZIP-01"));
        CHECK(contains(meta, "C:/books/sample.epub"));
        CHECK(!contains(meta, "&lt;"));
        CHECK(count_of(meta, "sr-facts-row") == 5);           // 阶段 / 文件 / 格式 / 条目 / 错误码
        CHECK(!errorreport::stage_label(f.stage).empty());    // 阶段行有值（本地化或稳定名）
    }

    // 1b) 只有 kind 时用兜底码；文件为空则不出文件行。
    {
        notify::LoadFailureInfo f;
        f.kind = 1;   // NotFound
        const std::string meta = errorreport::facts_html(f);
        CHECK(contains(meta, "FS-01"));
        CHECK(!contains(meta, "sr-facts-row"><span class=\"sr-facts-k\">文件"));
    }

    // 1c) 转义：文件路径里的尖括号不能直出。
    {
        notify::LoadFailureInfo f = make_failure();
        f.file = "C:/a<b>&c.epub";
        const std::string meta = errorreport::facts_html(f);
        CHECK(contains(meta, "&lt;b&gt;"));
        CHECK(contains(meta, "&amp;"));
    }

    // 1d) 长无空格路径：折行 + <br>，且不把实体切断（表宽靠 error.html 的 table-layout:fixed）。
    {
        notify::LoadFailureInfo f = make_failure();
        f.file = "C:/a<b>&c/" + std::string(200, 'p') + "/book.epub";
        const std::string meta = errorreport::facts_html(f);
        CHECK(contains(meta, "<br>"));
        CHECK(entities_intact(meta));
        CHECK(contains(meta, "&lt;b&gt;"));
        CHECK(contains(meta, "&amp;"));
        // 每段都不得超过 56 个字符（事实表折行口径）。
        std::size_t begin = 0, longest = 0;
        while (true) {
            const std::size_t br = meta.find("<br>", begin);
            const std::string seg = meta.substr(begin, br == std::string::npos ? std::string::npos : br - begin);
            longest = seg.size() > longest ? seg.size() : longest;
            if (br == std::string::npos) break;
            begin = br + 4;
        }
        CHECK(longest < 56 * 6);   // 实体最长 &quot;=6 字节，留足余量
    }


    // 1f) 格式 / 条目 / 折叠摘要 / 眉行（规范 §10.5 的事实表字段）。
    {
        CHECK(errorreport::format_name("C:/b/x.EPUB") == "EPUB");
        CHECK(errorreport::format_name("/a/b.cbz") == "CBZ");
        CHECK(errorreport::format_name("noext") == "");
        const notify::LoadFailureInfo f = make_failure();
        CHECK(errorreport::detail_summary(f) == "ZIP-01 · sample.epub");
        CHECK(errorreport::head_meta(f.file, "2026-12-19 20:41") == "EPUB · 2026-12-19 20:41");
        CHECK(errorreport::head_meta(f.file, "") == "EPUB");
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
        const std::string tech = errorreport::detail_text(f);
        std::size_t line_length = 0;
        for (char c : tech) {
            if (c == '\n') { CHECK(line_length <= 88); line_length = 0; }
            else ++line_length;
        }
        CHECK(line_length <= 88);
        CHECK(valid_utf8(tech));
    }
    {
        notify::LoadFailureInfo f;
        f.detail = std::string();  // 中文重复，测试多字节边界
        for (int i = 0; i < 60; ++i) f.detail += "路径";
        const std::string tech = errorreport::detail_text(f);
        CHECK(valid_utf8(tech));
        CHECK(!tech.empty());
    }
    {
        notify::LoadFailureInfo f;   // 空 detail 不产出技术块
        CHECK(errorreport::detail_text(f).empty());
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

    if (g_fail == 0) std::printf("test_error_report: OK\n");
    return g_fail ? 1 : 0;
}
