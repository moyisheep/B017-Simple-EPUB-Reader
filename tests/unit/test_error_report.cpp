// ErrorReport 无头回归（纯标准库，零 wx）：
//   1) meta_rows：错误码 / 阶段 / 文件按字段出行，空字段不出现，kind 兜底码生效；
//   2) tech_block：按 80 列软换行，且**不切断 UTF-8 多字节字符**；
//   3) report_text：含版本行 + 各字段，空时间不输出时间行；
//   4) 阶段名本地化键缺失时回退英文稳定名，不出现空阶段。
#include "../App/ErrorReport.h"
#include "../Book/LoadFailure.h"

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
    {
        notify::LoadFailureInfo f = make_failure();
        const std::string meta = errorreport::meta_rows(f);
        CHECK(contains(meta, "ZIP-01"));
        CHECK(contains(meta, "container"));                 // 阶段名（lang 缺失 → 英文稳定名）
        CHECK(contains(meta, "C:/books/sample.epub"));
        CHECK(!contains(meta, "&lt;"));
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

    if (g_fail == 0) std::printf("test_error_report: OK\n");
    return g_fail ? 1 : 0;
}
