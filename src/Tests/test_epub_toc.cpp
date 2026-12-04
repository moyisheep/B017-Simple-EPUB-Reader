// D6 回归：EPUB 目录(spine/NCX)解析 + 相对资源(CSS/图片)路径解析 + 正文可取。
// 样本：data/ 下文件名含 "Ctein" 的 EPUB（相对子目录 CSS 富书）；缺失则 SKIP。
// 历史缺陷：resolve_path 把章节文件路径当目录拼接，得到
//   `<file>.xhtml/Styles/x.css>`，导致同目录/子目录 CSS、图片相对引用全部取空。
#include "../Book/EPUBBook.h"
#include "../Book/Book.h"

#include <filesystem>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <unordered_set>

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
std::string find_sample(const std::string& dir, const char* key) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::is_regular_file(dir, ec)) return dir;
    std::string fallback;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        if (!ends_with_ci(name, ".epub")) continue;
        const auto u8 = e.path().u8string();
        std::string p(u8.begin(), u8.end());
        if (key && name.find(key) != std::string::npos) return p;
        if (fallback.empty()) fallback = p;
    }
    return fallback;
}
size_t plain_len(const std::string& html) {
    size_t n = 0; bool in_tag = false;
    for (char c : html) {
        if (c == '<') in_tag = true;
        else if (c == '>') in_tag = false;
        else if (!in_tag && c > 32) ++n;
    }
    return n;
}
std::string href_of(const std::string& html, size_t p) {
    size_t q = html.find('"', p), q2 = html.find('\'', p);
    size_t qe = std::string::npos, qs = std::string::npos;
    if (q != std::string::npos) { qs = q; qe = html.find('"', q + 1); }
    if (q2 != std::string::npos && (qe == std::string::npos || q2 < q)) { qs = q2; qe = html.find('\'', q2 + 1); }
    if (qe == std::string::npos) return {};
    return html.substr(qs + 1, qe - qs - 1);
}
} // namespace

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    const std::string path = find_sample(td, "Ctein");
    if (path.empty()) { std::printf("test_epub_toc: SKIP (no epub under %s)\n", td.c_str()); return 0; }
    std::printf("test_epub_toc: file=%s\n", path.c_str());

    EPUBBook book;
    if (!book.load(path)) { check(false, "Ctein epub loads cleanly"); return 1; }
    auto& pkg = book.get_ocf_package();
    check(!pkg.spine.empty(), "spine non-empty");
    check(!pkg.toc.empty(), "NCX/nav toc non-empty");

    // manifest 路径集合（大小写不敏感匹配用）。
    std::unordered_set<std::string> manifest_href;
    for (const auto& m : pkg.manifest) {
        std::string k = m.href;
        for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        manifest_href.insert(k);
    }

    // 目录 href 去锚点后必须能在 manifest 中命中。
    int toc_bad = 0;
    for (const auto& nav : pkg.toc) {
        std::string k = nav.href;
        const size_t h = k.find('#');
        if (h != std::string::npos) k = k.substr(0, h);
        for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (!k.empty() && !manifest_href.count(k)) {
            if (toc_bad < 5) std::printf("  toc miss: %s\n", nav.href.c_str());
            ++toc_bad;
        }
    }
    check(toc_bad == 0, "toc hrefs resolve to manifest entries");

    // 回归：NCX/nav 条目的 #fragment 必须保留（UI 用锚点定位同文件内的小节）；
    // 旧实现 resolve_path 会剥掉 fragment，同文件多条目全部塌缩到章首。
    size_t toc_frag = 0;
    for (const auto& nav : pkg.toc)
        if (nav.href.find('#') != std::string::npos) ++toc_frag;
    check(toc_frag > 0, "toc preserves #fragment anchors");

    // B3：解析期目标归一化——spine 必须在范围内且指向 href 的章；fragment 与
    // href 的 '#' 后片段一致；至少有一条命中（树构建直接消费 np.spine）。
    int b3_bad = 0, b3_hit = 0;
    for (const auto& nav : pkg.toc) {
        if (nav.spine < -1 || nav.spine >= static_cast<int>(pkg.spine.size())) {
            ++b3_bad;
            continue;
        }
        const size_t h = nav.href.find('#');
        const std::string frag =
            (h == std::string::npos) ? std::string() : nav.href.substr(h + 1);
        if (frag != nav.fragment) ++b3_bad;
        if (nav.spine >= 0) {
            ++b3_hit;
            const std::string& sh = pkg.spine[static_cast<size_t>(nav.spine)].href;
            const bool direct = (nav.href == sh);
            const bool anchored = nav.href.size() > sh.size() &&
                nav.href.compare(0, sh.size(), sh) == 0 &&
                nav.href[sh.size()] == '#';
            if (!direct && !anchored) ++b3_bad;
        }
    }
    check(b3_bad == 0, "toc targets normalized (spine/fragment consistent)");
    check(b3_hit > 0, "toc targets resolve to spine indices");

    // 正文可取：首 8 章非空且有可见文本。
    const size_t n = std::min<size_t>(8, pkg.spine.size());
    int empty_ch = 0;
    for (size_t i = 0; i < n; ++i) {
        const std::string html = book.get_string(pkg.spine[i].href);
        if (html.empty() || plain_len(html) == 0) ++empty_ch;
    }
    check(empty_ch == 0, "chapters carry visible text");

    // 相对 CSS 解析：以章节文件为 base，Styles/Style00.css 必须解析到包内绝对路径并取到非空字节。
    if (!pkg.spine.empty()) {
        const std::string base = pkg.spine[0].href;
        const std::string resolved = book.resolve_path(base, "Styles/Style00.css");
        std::string rlow = resolved;
        for (char& c : rlow) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        check(manifest_href.count(rlow) != 0, "relative CSS resolves under base dir (not as file/<dir>)");
        auto bin = book.get_binary(base, "Styles/Style00.css");
        check(!bin.empty(), "relative CSS bytes fetched");

        // 逐章 link 引用的 CSS 全部可取非空。
        int css_ok = 0, css_miss = 0;
        for (size_t i = 0; i < n; ++i) {
            const std::string html = book.get_string(pkg.spine[i].href);
            size_t p = 0;
            while ((p = html.find("href=", p)) != std::string::npos) {
                const std::string href = href_of(html, p);
                if (href.empty()) break;
                if (ends_with_ci(href.c_str(), ".css")) {
                    auto b = book.get_binary(pkg.spine[i].href, href);
                    if (b.empty()) ++css_miss; else ++css_ok;
                }
                p = html.find('=', p);
            }
        }
        check(css_miss == 0, "all linked CSS fetched non-empty");
        std::printf("  css ok=%d miss=%d\n", css_ok, css_miss);
    }

    if (g_fail) { std::printf("test_epub_toc: %d FAILED\n", g_fail); return 1; }
    std::printf("test_epub_toc: %d checks passed\n", g_pass);
    return 0;
}
