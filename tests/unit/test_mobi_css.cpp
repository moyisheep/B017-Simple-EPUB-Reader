// D4 回归：MOBI 正文 CSS/导航元数据残留 + flow(CSS/字体) 提取链路。
//
// 覆盖两本真实样本（data/ 缺失则对应分区 SKIP，不失败）：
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
#include <cctype>
#include <algorithm>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
int g_fail = 0, g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; } else ++g_pass;
}

std::string testdata_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
    return "../../data";
}
// 路径 → UTF-8：Win 下经宽字符显式转换，避免 u8string() 在个别中文名上崩溃。
std::string path_u8(const std::filesystem::path& p) {
#ifdef _WIN32
    const std::wstring w = p.native();
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(),
                                      nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? (size_t)n : 0, '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(),
                            s.data(), n, nullptr, nullptr);
    return s;
#else
    return p.string();
#endif
}
std::string fname_u8(const std::string& p) {
    // 纯字节取 basename：不能用 fs::path(UTF-8 串)（Windows 窄构造走 ACP，
    // 生僻中文/特殊字符会抛 “没有将 Unicode 字符映射到该字符”）。
    const size_t k = p.find_last_of("/\\");
    return k == std::string::npos ? p : p.substr(k + 1);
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

// CSS 声明计数：`: ` 前有 2~30 个属性名字符，且值在 100 字符内以 ';' 结束。
// 用来把 CSS 规则块与正文里的代码/数学花括号区分开（后者无或极少声明）。
int css_declarations(const std::string& s) {
    int n = 0;
    size_t i = 0;
    while ((i = s.find(':', i)) != std::string::npos) {
        size_t b = i;
        while (b > 0) {
            const char c = s[b - 1];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-') --b;
            else break;
        }
        const size_t name_len = i - b;
        if (name_len >= 2 && name_len <= 30) {
            const size_t semi = s.find(';', i);
            if (semi != std::string::npos && semi - i <= 100) ++n;
        }
        ++i;
    }
    return n;
}

bool run_has_css_rule(const std::string& run) {
    size_t lb = 0;
    while ((lb = run.find('{', lb)) != std::string::npos) {
        const size_t rb = run.find('}', lb + 1);
        if (rb == std::string::npos) break;
        if (css_declarations(run.substr(lb + 1, rb - lb - 1)) >= 2) return true;
        lb = rb + 1;
    }
    return false;
}

// 统计「标签外」且「<style> 块外」的 CSS 规则花括号。只认含至少两条 CSS
// 声明的规则块，避免把正文里的代码示例/数学集合花括号误判成残留；
// 合法内联 style 在标签内、合法 <style> 块整体跳过。
int count_css_outside_tags(const std::string& html) {
    int n = 0;
    bool in_style = false;
    std::string run;
    auto flush = [&]() {
        if (run.find('{') != std::string::npos && run_has_css_rule(run))
            n += count_of(run, "{");
        run.clear();
    };
    size_t i = 0;
    while (i < html.size()) {
        if (!in_style && html[i] == '<') {
            flush();
            size_t gt = html.find('>', i);
            if (gt == std::string::npos) { run.assign(html, i, std::string::npos); break; }
            std::string tag = html.substr(i, gt - i + 1);
            for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (tag.find("<style") != std::string::npos) in_style = true;
            else if (tag.find("</style") != std::string::npos) in_style = false;
            i = gt + 1;
            continue;
        }
        if (!in_style) run += html[i];
        ++i;
    }
    flush();
    return n;
}

// 取证：返回第一段被判定为 CSS 残留的文本（截断 160 字符），供人工核对。
std::string css_residue_sample(const std::string& html) {
    bool in_style = false;
    std::string run;
    auto hit = [&](const std::string& r) { return run_has_css_rule(r); };
    size_t i = 0;
    while (i < html.size()) {
        if (!in_style && html[i] == '<') {
            if (hit(run)) break;
            run.clear();
            size_t gt = html.find('>', i);
            if (gt == std::string::npos) break;
            std::string tag = html.substr(i, gt - i + 1);
            for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (tag.find("<style") != std::string::npos) in_style = true;
            else if (tag.find("</style") != std::string::npos) in_style = false;
            i = gt + 1;
            continue;
        }
        if (!in_style) run += html[i];
        ++i;
    }
    if (!hit(run)) return {};
    size_t b = run.find('{');
    size_t s = b > 80 ? b - 80 : 0;
    std::string out = run.substr(s, 160);
    for (char& c : out) if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    return out;
}

// 章节正文中绝不允许出现的 CSS / 导航元数据令牌（小写子串匹配）。
const char* kForbidden[] = {
    "<guide", "<reference", "<style", "@font-face", "color:",
    "font-family", "text-align",
};

// 取证/回归模式（SR_SCAN_MOBI_ALL=1）：扫描目录下全部 mobi/azw/azw3，
// 逐章检查标签外 CSS 残片。样本相关断言在其它模式下执行。
int scan_all_samples(const std::string& td) {
    namespace fs = std::filesystem;
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // 崩溃取证：避免缓冲丢输出
    std::vector<std::string> files;
    std::error_code ec;
    if (!fs::exists(td, ec)) {
        std::printf("scan: dir not found: %s\n", td.c_str());
        return 1;
    }
    for (const auto& e : fs::directory_iterator(td, ec)) {
        try {
            if (!e.is_regular_file()) continue;
            const std::string name = path_u8(e.path().filename());
            if (ends_with_ci(name, ".mobi") || ends_with_ci(name, ".azw3") ||
                ends_with_ci(name, ".azw")) {
                files.push_back(path_u8(e.path()));
            }
        } catch (const std::exception& ex) {
            std::printf("[scan] skip unreadable entry: %s\n", ex.what());
        }
    }
#ifdef _WIN32
    // std::filesystem::directory_iterator 在本机外部目录会在第 39 项后静默停止
    //（疑似异常文件名的枚举错误）；Win32 通配枚举确保中文/超长名书籍全部覆盖。
    if (files.size() < 64) {
        files.clear();
        const std::wstring dir = fs::u8path(td).native();
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                const std::wstring name16 = fd.cFileName;
                const std::string name = path_u8(fs::path(name16));
                if (ends_with_ci(name, ".mobi") || ends_with_ci(name, ".azw3") ||
                    ends_with_ci(name, ".azw")) {
                    files.push_back(path_u8(fs::path(dir + L"\\" + name16)));
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
#endif
    std::printf("scan: collected=%zu files\n", files.size());
    int bad_files = 0, checked = 0;
    for (size_t fi = 0; fi < files.size(); ++fi) {
        const std::string& f = files[fi];
        try {
        std::printf("[scan] loading: %s\n", fname_u8(f).c_str());
        mobi::MobiBook book;
        if (!book.load(f)) {
            std::printf("[scan] SKIP load-fail: %s\n",
                        fname_u8(f).c_str());
            continue;
        }
        ++checked;
        auto& pkg = book.get_ocf_package();
        size_t bad_ch = 0;
        int first_ch = -1, first_count = 0;
        std::string first_sample;
        for (size_t i = 0; i < pkg.spine.size(); ++i) {
            const std::string html = book.get_string(pkg.spine[i].href);
            const int bad = count_css_outside_tags(html);
            if (bad > 0) {
                if (first_ch < 0) {
                    first_ch = static_cast<int>(i);
                    first_count = bad;
                    first_sample = css_residue_sample(html);
                }
                ++bad_ch;
            }
        }
        std::printf("[scan] spine=%zu bad_chapters=%zu : %s\n",
                    pkg.spine.size(), bad_ch,
                    fname_u8(f).c_str());
        if (bad_ch > 0) {
            std::printf("        first_ch=%d braces=%d sample=\"%s\"\n",
                        first_ch, first_count, first_sample.c_str());
            ++bad_files;
        }
        } catch (const std::exception& ex) {
            std::printf("[scan] exception: %s : %s\n", fname_u8(f).c_str(), ex.what());
        } catch (...) {
            std::printf("[scan] unknown exception : %s\n", fname_u8(f).c_str());
        }
    }
    std::printf("scan: %d samples checked, %d with raw CSS residue\n", checked, bad_files);
    return bad_files == 0 ? 0 : 1;
}
} // namespace

// CTest SKIP_RETURN_CODE（SIMP-73 F1）：缺夹具 / pdfium 未部署 = 跳过。
// 以前这里 return 0，CTest 记 passed ⇒ 没部署的树里 PDF 两条静默全绿。
constexpr int kSkipExit = 77;

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const std::string td = testdata_dir(argc, argv);

    if (const char* scan = std::getenv("SR_SCAN_MOBI_ALL"); scan && scan[0])
        return scan_all_samples(td);

    // ---- 1) MOBI7《理想国》----
    // 两个分区各自跑没跑，决定「全量跳过」时以 SKIP_RETURN_CODE 退出。
    bool ran_mobi7 = false, ran_kf8 = false;
    const std::string mobi = find_first(td, ".mobi");
    if (!mobi.empty()) {
        ran_mobi7 = true;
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
        ran_kf8 = true;
        mobi::MobiBook book;
        if (!book.load(azw3)) {
            check(false, "KF8 sample loads cleanly");
        } else {
            auto& pkg = book.get_ocf_package();
            check(!pkg.spine.empty(), "KF8 spine non-empty");
            // 回归：kindlegen 的 NCX INDX 条目按层级分组存放（先 L0 再 L1…），
            // 必须按 tag21/22/23 父子链还原为前序；若按存储序输出，首条 L1
            // 会落在目录尾部（Animated 样本曾在 #42/45 才出现子项）。
            check(!pkg.toc.empty(), "KF8 TOC non-empty");
            size_t first_l1 = pkg.toc.size();
            for (size_t i = 0; i < pkg.toc.size(); ++i) {
                if (pkg.toc[i].order > 0) { first_l1 = i; break; }
            }
            check(first_l1 < pkg.toc.size(), "KF8 TOC has hierarchy");
            check(first_l1 < 20, "KF8 TOC hierarchy interleaved (parent-chain order)");
            if (!pkg.spine.empty()) {
                const std::string first = book.get_string(pkg.spine.front().href);
                check(!first.empty(), "KF8 first chapter non-empty");
            }

            // 回归：混合 azw 的 MOBI7 正文流末尾会把 flow CSS 以裸文本追加，
            // 逐记录成章时曾把 CSS 规则当正文渲染（标签外花括号）。
            int css_residue = 0;
            for (size_t i = 0; i < pkg.spine.size(); ++i) {
                const std::string html = book.get_string(pkg.spine[i].href);
                const int bad = count_css_outside_tags(html);
                if (bad > 0) {
                    std::printf("  css-residue ch%zu braces=%d\n", i, bad);
                    ++css_residue;
                }
            }
            check(css_residue == 0, "KF8/hybrid chapters free of raw CSS residue");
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
    // 两个分区都没跑 = 跳过（缺 .mobi 与 .azw3 夹具），不算通过。
    if (!ran_mobi7 && !ran_kf8) {
        std::printf("test_mobi_css: SKIP (no MOBI7/KF8 fixture)\n");
        return kSkipExit;
    }
    std::printf("test_mobi_css: %d checks passed\n", g_pass);
    return 0;
}
