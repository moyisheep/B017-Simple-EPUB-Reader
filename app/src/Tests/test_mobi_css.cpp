// D4 回归：MOBI 正文 CSS/导航元数据残留 + flow(CSS/字体) 提取链路。
//
// 覆盖两本真实样本（testdata 缺失则对应分区 SKIP，不失败）：
//  1) MOBI7《理想国》(Plato, 纯内联 <font>、无外部 CSS)：
//     - 不得把 HTML/NCX 锚点碎片误判成 .css flow（has_css 应为 false，manifest 无 .css）；
//     - 章节正文不得残留 <guide>/<reference> 导航元数据、<style>/@font-face/color:/
//       font-family/规则花括号等 CSS 片段。
//  2) KF8(.azw3) 冒烟：可打开、spine/首章非空；外部 CSS flow 条目可取出非空字节。
#include "../Book/MobiBook.h"
#include "../Book/Book.h"

#include <filesystem>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <algorithm>

namespace {
int g_fail = 0, g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; } else ++g_pass;
}

std::string testdata_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
    return "../../testdata";
}
bool ends_with_ci(const std::string& s, const char* suf) {
    size_t n = std::char_traits<char>::length(suf);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char a = s[s.size() - n + i], b = suf[i];
        a = char(a >= 'A' && a <= 'Z' ? a - 'A' + 'a' : a);
        b = char(b >= 'A' && b <= 'Z' ? b - 'A' + 'a' : b);
        if (a != b) return false;
    }
    return true;
}
std::string find_first(const std::string& dir, const char* ext) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return {};
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        if (ends_with_ci(name, ext)) {
            const auto u8 = e.path().u8string();
            return std::string(u8.begin(), u8.end());
        }
    }
    return {};
}
int count_of(const std::string& h, const std::string& p) {
    int n = 0; size_t pos = 0;
    while ((pos = h.find(p, pos)) != std::string::npos) { ++n; pos += p.size(); }
    return n;
}

// 章节正文中绝不允许出现的 CSS / 导航元数据令牌（小写子串匹配）。
const char* kForbidden[] = {
    "<guide", "<reference", "<style", "@font-face", "color:",
    "font-family", "text-align",
};
} // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const std::string td = testdata_dir(argc, argv);

    // ---- 1) MOBI7《理想国》----
    const std::string mobi = find_first(td, ".mobi");
    if (!mobi.empty()) {
        std::printf("test_mobi_css: MOBI7 sample=%s\n",
                    fs::path(mobi).filename().string().c_str());
        mobi::MobiBook book;
        if (!book.load(mobi)) {
            check(false, "MOBI7 sample loads cleanly");
        } else {
            auto& pkg = book.get_ocf_package();
            check(!pkg.spine.empty(), "MOBI7 spine non-empty");

            // 纯内联字体书不应产出外部 CSS flow 条目（旧链路把锚点碎片误判为 .css）。
            bool css_item = false;
            for (const auto& m : pkg.manifest)
                if (ends_with_ci(m.href.c_str(), ".css")) { css_item = true; break; }
            check(!css_item, "MOBI7 no bogus .css flow entry");
            check(!book.has_css(), "MOBI7 has_css() false (inline-font book)");

            int bad_chapters = 0;
            for (size_t i = 0; i < pkg.spine.size(); ++i) {
                const std::string html = book.get_string(pkg.spine[i].href);
                if (html.empty()) { ++bad_chapters; continue; }
                std::string low = html;
                for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                for (const char* tok : kForbidden) {
                    if (low.find(tok) != std::string::npos) {
                        std::printf("  residue ch%zu token=%s\n", i, tok);
                        ++bad_chapters;
                        break;
                    }
                }
                // CSS 规则花括号：内联 <font>/<p> 标签不使用裸 '{'。
                if (count_of(low, "{") > 0) {
                    std::printf("  residue ch%zu bare-brace\n", i);
                    ++bad_chapters;
                }
            }
            check(bad_chapters == 0, "MOBI7 chapters free of CSS/guide residue");
        }
    } else {
        std::printf("test_mobi_css: SKIP MOBI7 (no .mobi under %s)\n", td.c_str());
    }

    // ---- 2) KF8(.azw3) 冒烟：可打开 + 外部 CSS flow 可取非空 ----
    const std::string azw3 = find_first(td, ".azw3");
    if (!azw3.empty()) {
        std::printf("test_mobi_css: KF8 sample=%s\n",
                    fs::path(azw3).filename().string().c_str());
        mobi::MobiBook book;
        if (!book.load(azw3)) {
            check(false, "KF8 sample loads cleanly");
        } else {
            auto& pkg = book.get_ocf_package();
            check(!pkg.spine.empty(), "KF8 spine non-empty");
            if (!pkg.spine.empty()) {
                const std::string first = book.get_string(pkg.spine.front().href);
                check(!first.empty(), "KF8 first chapter non-empty");
            }
            // 书内 CSS 必须合并为单个 flow_1.css（HTML 里 kindle:flow:0001 只映射
            // 一个 flow_1.css）；取回字节须覆盖主类规则——旧缺陷只拿到 869B 的
            // @font-face 尾片，主类规则全丢。
            const std::string flow1 = "flow_1.css";
            bool has_flow1 = false;
            for (const auto& m : pkg.manifest)
                if (m.href == flow1) { has_flow1 = true; break; }
            check(has_flow1, "KF8 manifest contains flow_1.css");

            std::string css;
            if (has_flow1) {
                auto bin = book.get_binary("", flow1);
                check(!bin.empty(), "KF8 flow CSS binary non-empty");
                css.assign(reinterpret_cast<const char*>(bin.data()), bin.size());
                check(css.size() > 8192, "KF8 flow_1.css covers main CSS rules (>8192B)");
                check(css.find("P19") != std::string::npos, "KF8 flow_1.css contains P19 rule");
                const bool has_clr1 = css.find(".clr1") != std::string::npos;
                const bool has_page2 = css.find("page2") != std::string::npos;
                check(has_clr1 || has_page2, "KF8 flow_1.css contains .clr1 or page2 rule");

                // 取证输出（MOBI_DEBUG=1）：打印 flow_1.css 尺寸与头部字节，
                // 核对是否存在"头部截断"（首字符为 ; } 即规则中段残片）。
                if (const char* dbg = std::getenv("MOBI_DEBUG"); dbg && dbg[0] && !bin.empty()) {
                    std::string head(reinterpret_cast<const char*>(bin.data()),
                                     std::min<size_t>(bin.size(), 160));
                    std::string esc;
                    for (unsigned char c : head)
                        esc += (c >= 32 && c <= 126) ? static_cast<char>(c) : '.';
                    std::printf("  [flow] %s size=%zu head=\"%s\"\n",
                                flow1.c_str(), bin.size(), esc.c_str());
                }
            }
            if (const char* dbg = std::getenv("MOBI_DEBUG"); dbg && dbg[0]) {
                std::printf("%s", book.debug_record_summary().c_str());
            }
        }
    } else {
        std::printf("test_mobi_css: SKIP KF8 (no .azw3 under %s)\n", td.c_str());
    }

    if (g_fail) { std::printf("test_mobi_css: %d FAILED\n", g_fail); return 1; }
    std::printf("test_mobi_css: %d checks passed\n", g_pass);
    return 0;
}
