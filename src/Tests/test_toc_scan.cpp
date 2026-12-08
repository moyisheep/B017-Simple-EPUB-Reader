// 诊断工具（非 CTest 注册）：三格式（MOBI/EPUB/DjVu）目录结构核查 + load 耗时。
// 用法：test_toc_scan <dir> [--verbose]
// 环境：SR_TOC_FILTER=mobi|epub|djvu 只扫描某格式；SR_TOC_REPEAT=N 重复加载取最小值（默认 3）。
// 输出：每本书一行 load/spine/toc/depth 统计 + 异常计数（ANOM），末尾按格式汇总。
// 退出码：存在硬异常（href 越界/目录为空等）时为 1，否则 0。
#include "../Book/MobiBook.h"
#include "../Book/EPUBBook.h"
#include "../Book/DjvuBook.h"
#include "../Book/Book.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
namespace fs = std::filesystem;
bool g_dump_toc = false;   // SR_TOC_DUMP=1：输出全量目录条目（供离线逐条对比）
bool g_dump_html = false;  // SR_TOC_HTML=N：输出前 N 章 HTML（供 CSS/锚点取证）
bool g_dump_css = false;   // SR_TOC_CSS=1
bool g_djvu_probe = false; // SR_TOC_DJVU_PROBE=1：抽样解码首/中/末页   // SR_TOC_CSS=1：输出 manifest 中 CSS 资源长度/头部

struct Row {
    std::string file, title;
    std::string fmt;
    double load_ms = 0, warm_ms = 0, first_ch_ms = 0, words_ms = 0;
    size_t spine = 0, toc = 0;
    int max_depth = 0;
    size_t empty_label = 0, empty_href = 0;
    size_t href_oob = 0, href_unmapped = 0, href_not_spine = 0, dup_href = 0, level_jump = 0;
    size_t mojibake = 0, css_label = 0;
    size_t empty_ch = 0, sampled_ch = 0;
    bool load_failed = false;
    std::string note;
    std::string first_unmapped;
    std::vector<OCFNavPoint> sample;
    int hard_bad() const {
        if (load_failed) return 1;
        const int n = (int)(href_oob + href_unmapped + empty_label + css_label);
        return n + (sampled_ch > 0 && empty_ch == sampled_ch ? 1 : 0);
    }
};

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
bool ends_with_ci(const std::string& s, const char* suf) {
    size_t n = std::strlen(suf);
    if (s.size() < n) return false;
    return lower(s.substr(s.size() - n)) == lower(std::string(suf));
}
// 经 wide 显式转 UTF-8，避免 MSVC 窄路径/无效码位路径在个别环境抛异常。
std::string native_to_utf8(const fs::path& p) {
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
    return p.generic_u8string(); // C++17 无此接口时改用字符串直传
#endif
}
std::string fname_u8(const std::string& p) {
    // 纯字节取 basename（避免 fs::path(UTF-8) 在 Windows 走 ACP 抛异常）。
    const size_t k = p.find_last_of("/\\");
    return k == std::string::npos ? p : p.substr(k + 1);
}
std::string fname_u8(const fs::path& p) { return native_to_utf8(p.filename()); }
// TSV 字段清洗：制表/换行替换为空格。
std::string tsv_sanitize(const std::string& s) {
    std::string o = s;
    for (char& c : o) if (c == '\t' || c == '\r' || c == '\n') c = ' ';
    return o;
}
std::string clip(const std::string& s, size_t n) {
    std::string o = s;
    for (char& c : o) if ((unsigned char)c < 0x20) c = ' ';
    while (!o.empty() && o.back() == ' ') o.pop_back();
    if (o.size() > n) { o.resize(n); o += "..."; }
    return o;
}
// UTF-8 被按 CP1252 解码的典型 mojibake 前导（Ã/Â/â€）。
// 仅统计 UTF-8 编码的 'Ã'/'Â'（即字节 C3 83 / C3 82）：
// 正常拉丁字母 é(C3 A9) 不误报，而 UTF-8 被当 CP1252 再编码的 mojibake 必带 Ã/Â。
size_t count_mojibake(const std::string& s) {
    size_t n = 0;
    for (size_t i = 0; i + 1 < s.size(); ++i)
        if ((unsigned char)s[i] == 0xC3 &&
            ((unsigned char)s[i + 1] == 0x83 || (unsigned char)s[i + 1] == 0x82)) ++n;
    return n;
}
double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
}
size_t plain_text_len(const std::string& html) {
    size_t n = 0;
    bool in_tag = false;
    for (unsigned char c : html) {
        if (c == '<') in_tag = true;
        else if (c == '>') in_tag = false;
        else if (!in_tag && c > 32) ++n;
    }
    return n;
}
// 图片/SVG 页可合法无文字（封面、图版书）；判断“空章节”时把它们视为有内容。
bool chapter_has_content(const std::string& html) {
    if (plain_text_len(html) > 0) return true;
    const std::string low = lower(html);
    return low.find("<img") != std::string::npos || low.find("<svg") != std::string::npos ||
           low.find("<image") != std::string::npos || low.find("<object") != std::string::npos;
}

// 通用统计；kind: "mobi" | "epub" | "djvu"
template <class BookT>
void analyze(BookT& book, Row& r, const std::string& kind) {
    auto& pkg = book.get_ocf_package();
    r.spine = pkg.spine.size();
    r.toc = pkg.toc.size();

    std::set<std::string> chapter_set;
    for (auto& sp : pkg.spine) chapter_set.insert(lower(sp.href));

    std::unordered_set<std::string> manifest_set;
    for (auto& m : pkg.manifest) manifest_set.insert(lower(m.href));

    std::map<std::string, int> href_count;
    int prev_order = 0;
    for (size_t i = 0; i < pkg.toc.size(); ++i) {
        const auto& np = pkg.toc[i];
        r.max_depth = std::max(r.max_depth, np.order);
        if (np.label.empty()) ++r.empty_label;
        if (np.href.empty()) ++r.empty_href;
        if (np.order > prev_order + 1) ++r.level_jump;
        prev_order = np.order;
        r.mojibake += count_mojibake(np.label);
        if (kind == "mobi" &&
            (np.label.find('{') != std::string::npos ||
             np.label.find("aid=") != std::string::npos ||
             np.label.find("//*") != std::string::npos)) ++r.css_label;
        ++href_count[lower(np.href)];
        if (r.sample.size() < 12 || i + 3 >= pkg.toc.size()) r.sample.push_back(np);
    }
    for (auto& kv : href_count) if (kv.second > 1) ++r.dup_href;

    if (kind == "mobi") {
        for (const auto& np : pkg.toc) {
            // content_<n>.html
            const auto p = np.href.find("content_");
            if (p == std::string::npos) { ++r.href_unmapped; continue; }
            const auto q = np.href.find(".html", p);
            if (q == std::string::npos) { ++r.href_unmapped; continue; }
            const std::string num = np.href.substr(p + 8, q - p - 8);
            if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos ||
                std::stoull(num) >= r.spine) ++r.href_oob;
        }
    } else if (kind == "epub") {
        for (const auto& np : pkg.toc) {
            std::string h = lower(np.href);
            const auto a = h.find('#');
            if (a != std::string::npos) h.resize(a);
            if (h.empty()) continue;
            if (!manifest_set.count(h)) {
                ++r.href_unmapped;
                if (r.first_unmapped.empty()) r.first_unmapped = np.href;  // 包内不存在：硬异常
            }
            else if (!chapter_set.count(h)) ++r.href_not_spine;  // 包内存在但不在 spine：软提示
        }
    } else if (kind == "djvu") {
        for (const auto& np : pkg.toc) {
            const auto p = np.href.find("page=");
            if (p == std::string::npos) { ++r.href_unmapped; continue; }
            const std::string num = np.href.substr(p + 5);
            if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) {
                ++r.href_unmapped; continue;
            }
            const unsigned long long pg = std::strtoull(num.c_str(), nullptr, 10);
            if (pg == 0 || pg > r.spine) ++r.href_oob;
        }
    }
}

template <class BookT>
bool run_one(const fs::path& fp, const std::string& kind, int repeat, bool verbose, Row& r) {
    const std::string path = native_to_utf8(fp);
    r.file = fname_u8(fp);
    r.fmt = kind;
    std::vector<double> times;
    for (int i = 0; i < repeat; ++i) {
        BookT fresh;
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = fresh.load(path);
        const double ms = ms_since(t0);
        times.push_back(ms);
        if (!ok) {
            r.load_failed = true;
            r.note = fresh.get_error();
            r.load_ms = ms;
            return false;
        }
        if (i == 0) {
            r.load_ms = ms;
            r.title = fresh.get_title();
            analyze(fresh, r, kind);
            if (g_dump_toc) {
                const auto& pkg2 = fresh.get_ocf_package();
                std::printf("@@BOOK %s\n", tsv_sanitize(native_to_utf8(fp)).c_str());
                std::printf("@@PATH %s\n", tsv_sanitize(pkg2.toc_path).c_str());
                for (const auto& np : pkg2.toc)
                    std::printf("@@E\t%d\t%s\t%s\n", np.order,
                                tsv_sanitize(np.label).c_str(),
                                tsv_sanitize(np.href).c_str());
            }
            if (std::getenv("SR_TOC_ANCHORS") && kind == "mobi") {
                // 同章多目录项锚点校验：分组→目标章 HTML 中 id/name 是否存在、
                // 组内片段是否唯一、无片段项是否仅限组首（章首）。
                const auto& sp = fresh.get_spine();
                std::map<std::string, int> base2spine;
                for (size_t si = 0; si < sp.size(); ++si) {
                    std::string h = sp[si].href;
                    const auto a = h.find('#');
                    if (a != std::string::npos) h.resize(a);
                    base2spine[h] = static_cast<int>(si);
                }
                const auto& toc2 = fresh.get_ocf_package().toc;
                std::map<int, std::vector<size_t>> groups;
                for (size_t ti = 0; ti < toc2.size(); ++ti) {
                    std::string base = toc2[ti].href;
                    const auto a = base.find('#');
                    if (a != std::string::npos) base.resize(a);
                    auto it = base2spine.find(base);
                    if (it != base2spine.end()) groups[it->second].push_back(ti);
                }
                size_t multiGroups = 0, multiEntries = 0, multiOk = 0, multiMiss = 0,
                       multiDup = 0, emptyNotFirst = 0, orderPairs = 0, orderInv = 0;
                for (const auto& [spineIdx, idxs] : groups) {
                    if (idxs.size() <= 1) continue;
                    ++multiGroups;
                    multiEntries += idxs.size();
                    const std::string html = fresh.get_string(sp[static_cast<size_t>(spineIdx)].href);
                    std::set<std::string> seen;
                    std::vector<std::pair<uint64_t, size_t>> byPos;   // filepos → HTML 字节位置
                    for (size_t k = 0; k < idxs.size(); ++k) {
                        const std::string& href = toc2[idxs[k]].href;
                        const auto a = href.find('#');
                        if (a == std::string::npos || a + 1 >= href.size()) {
                            if (k > 0) ++emptyNotFirst;
                            continue;
                        }
                        const std::string frag = href.substr(a + 1);
                        if (!seen.insert(frag).second) ++multiDup;
                        const std::string p1 = "id=\"" + frag + "\"";
                        const std::string p2 = "id='" + frag + "'";
                        const std::string p3 = "name=\"" + frag + "\"";
                        const std::string p4 = "name='" + frag + "'";
                        size_t hp = html.find(p1);
                        for (const std::string& q : { p2, p3, p4 }) {
                            const size_t rpos = html.find(q);
                            if (rpos != std::string::npos && (hp == std::string::npos || rpos < hp)) hp = rpos;
                        }
                        if (hp == std::string::npos) ++multiMiss;
                        else ++multiOk;
                        // 数值型片段（kf8pos/filepos）的文档顺序必须与目录坐标同序，
                        // 否则同章多条目在页面上会互相倒置（跳转落到上一节之前）。
                        size_t dg = frag.find_last_not_of("0123456789");
                        const std::string digits = frag.substr(dg + 1);
                        if (hp != std::string::npos && digits.size() >= 6 && digits.size() <= 10)
                            byPos.emplace_back(std::strtoull(digits.c_str(), nullptr, 10), hp);
                    }
                    std::sort(byPos.begin(), byPos.end());
                    for (size_t k = 1; k < byPos.size(); ++k) {
                        ++orderPairs;
                        if (byPos[k].second < byPos[k - 1].second) ++orderInv;
                    }
                }
                std::printf("@@ANCHOR book=%s multiGroups=%zu multiEntries=%zu ok=%zu miss=%zu "
                            "dup=%zu emptyNotFirst=%zu orderPairs=%zu orderInv=%zu\n",
                            tsv_sanitize(native_to_utf8(fp)).c_str(),
                            multiGroups, multiEntries, multiOk, multiMiss,
                            multiDup, emptyNotFirst, orderPairs, orderInv);
            }
            if (std::getenv("SR_TOC_LABELS") && kind == "mobi") {
                // 锚点内容校验：片段锚点之后的可见文本是否以该目录项标题开头
                // （证明 fid/off → 偏移换算落在正确位置，而不只是 id 存在）。
                auto strip_tags = [](std::string s) {
                    std::string out;
                    out.reserve(s.size());
                    bool in = false;
                    for (char c : s) {
                        if (c == '<') in = true;
                        else if (c == '>') in = false;
                        else if (!in) out.push_back(c);
                    }
                    return out;
                };
                auto norm = [&](std::string s) {
                    s = strip_tags(std::move(s));
                    // 实体引用丢弃：&nbsp;/&rsquo; 会拆断词形（don&rsquo;t ↔ dont）
                    for (size_t p = 0; (p = s.find('&', p)) != std::string::npos;) {
                        const size_t q = s.find(';', p + 1);
                        if (q == std::string::npos || q - p > 11) { ++p; continue; }
                        bool ent = false;
                        for (size_t k = p + 1; k < q; ++k) {
                            const unsigned char c = static_cast<unsigned char>(s[k]);
                            if (!(std::isalnum(c) || c == '#')) { ent = false; break; }
                            ent = true;
                        }
                        if (!ent) { ++p; continue; }
                        s.erase(p, q - p + 1);
                    }
                    std::string out;
                    for (size_t i = 0; i < s.size();) {
                        const unsigned char c = static_cast<unsigned char>(s[i]);
                        if (c < 0x80) {
                            if (std::isalnum(c)) out.push_back(char(std::tolower(c)));
                            ++i;
                            continue;
                        }
                        const size_t len = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : 2;
                        const size_t adv = std::min(len, s.size() - i);
                        auto at = [&](size_t k) {
                            return i + k < s.size()
                                ? static_cast<unsigned char>(s[i + k]) : 0u;
                        };
                        const bool sep = (c == 0xE3 && at(1) == 0x80 && at(2) == 0x80) ||  // U+3000
                                         (c == 0xC2 && at(1) == 0xA0) ||                  // NBSP
                                         (c == 0xEF && at(1) == 0xBB && at(2) == 0xBF);   // BOM
                        if (!sep) out.append(s, i, adv);
                        i += adv;
                    }
                    return out;
                };
                const auto& sp = fresh.get_spine();
                const auto& toc2 = fresh.get_ocf_package().toc;
                std::map<std::string, int> base2spine;
                for (size_t si = 0; si < sp.size(); ++si) {
                    std::string h = sp[si].href;
                    const auto a = h.find('#');
                    if (a != std::string::npos) h.resize(a);
                    base2spine[h] = static_cast<int>(si);
                }
                std::map<std::string, std::string> htmlCache;
                size_t withFrag = 0, anchored = 0, hit = 0, miss = 0, shown = 0;
                for (const auto& e : toc2) {
                    const auto a = e.href.find('#');
                    if (a == std::string::npos || a + 1 >= e.href.size()) continue;
                    ++withFrag;
                    std::string base = e.href.substr(0, a);
                    const auto rel = [](std::string h) {
                        while (h.size() > 3 && h.compare(0, 3, "../") == 0) h.erase(0, 3);
                        return h;
                    };
                    auto it = base2spine.find(base);
                    if (it == base2spine.end()) it = base2spine.find(rel(base));
                    if (it == base2spine.end()) continue;
                    auto cit = htmlCache.find(base);
                    if (cit == htmlCache.end()) {
                        cit = htmlCache.emplace(base,
                            fresh.get_string(sp[static_cast<size_t>(it->second)].href)).first;
                    }
                    const std::string& html = cit->second;
                    const std::string frag = e.href.substr(a + 1);
                    size_t pos = std::string::npos;
                    for (const std::string& pat : { "id=\"" + frag + "\"", "id='" + frag + "'",
                                                   "name=\"" + frag + "\"", "name='" + frag + "'" }) {
                        const size_t q = html.find(pat);
                        if (q != std::string::npos && (pos == std::string::npos || q < pos)) pos = q;
                    }
                    if (pos == std::string::npos) continue;
                    ++anchored;
                    const size_t gt = html.find('>', pos);
                    if (gt == std::string::npos) continue;
                    const std::string text = norm(html.substr(gt + 1,
                        std::min<size_t>(html.size() - gt - 1, 4000)));
                    const std::string lab = norm(e.label);
                    if (lab.empty() || text.empty()) continue;
                    const std::string key = lab.substr(0, std::min<size_t>(lab.size(), 16));
                    const std::string win = text.substr(0, std::min<size_t>(text.size(), 260));
                    if (win.find(key) != std::string::npos ||
                        (lab.size() > 12 && win.find(lab.substr(lab.size() - 12)) != std::string::npos)) {
                        ++hit;
                    } else {
                        ++miss;
                        if (shown++ < 12)
                            std::printf("@@LABELMISS book=%s key=%s label=%s near=%s\n",
                                        tsv_sanitize(native_to_utf8(fp)).c_str(),
                                        tsv_sanitize(key).c_str(),
                                        tsv_sanitize(e.label).c_str(),
                                        tsv_sanitize(win.substr(0, 90)).c_str());
                    }
                }
                std::printf("@@LABELS book=%s withFrag=%zu anchored=%zu hit=%zu miss=%zu\n",
                            tsv_sanitize(native_to_utf8(fp)).c_str(),
                            withFrag, anchored, hit, miss);
            }
            if (std::getenv("SR_TOC_HREFS") && kind == "mobi") {
                // 目录 href 清单（供应用内无头跳转取证直接取用）
                for (const auto& e : fresh.get_ocf_package().toc)
                    std::printf("@@HREF\t%s\t%s\n", tsv_sanitize(e.href).c_str(),
                                tsv_sanitize(e.label).c_str());
            }
            if (std::getenv("SR_TOC_SIZES") && kind == "mobi") {
                // 章节 HTML 体量：应用内 doc_h 异常时用于对照“跳错章/空章”
                const auto& sp = fresh.get_spine();
                for (size_t si = 0; si < sp.size() && si < 80; ++si)
                    std::printf("@@SIZE\t%zu\t%s\t%zu\n", si, tsv_sanitize(sp[si].href).c_str(),
                                fresh.get_string(sp[si].href).size());
            }
            if (g_dump_css) {
                for (const auto& m : fresh.get_ocf_package().manifest) {
                    if (m.href.size() < 4 || lower(m.href).substr(m.href.size() - 4) != ".css") continue;
                    auto bin = fresh.get_binary("", m.href);
                    std::printf("@@CSS %s size=%zu\n", m.href.c_str(), bin.size());
                    const size_t css_lim = std::getenv("SR_TOC_CSS_FULL")
                        ? bin.size() : std::min<size_t>(bin.size(), 160);
                    const std::string head(bin.begin(), bin.begin() + css_lim);
                    std::printf("%s\n@@CSS-END\n", tsv_sanitize(head).c_str());
                }
            }
            if (g_djvu_probe && kind == "djvu") {
                const auto& sp = fresh.get_spine();
                const size_t total = sp.size();
                const size_t idxs[3] = {0, total / 2, total ? total - 1 : 0};
                for (size_t k = 0; k < 3; ++k) {
                    const size_t pg = idxs[k];
                    if (pg >= total) continue;
                    const auto tSize = std::chrono::steady_clock::now();
                    const std::string html = fresh.get_string(sp[pg].href);
                    const double html_ms = ms_since(tSize);
                    const auto b0 = std::chrono::steady_clock::now();
                    auto bin = fresh.get_binary("", "#page=" + std::to_string(pg + 1));
                    const double bin_ms = ms_since(b0);
                    const char* kindstr = "empty";
                    int pw = 0, ph = 0;
                    if (bin.size() >= 24 && bin[0] == 0x89 && bin[1] == 'P' && bin[2] == 'N' && bin[3] == 'G') {
                        kindstr = "png";
                        pw = (int(bin[16]) << 24) | (int(bin[17]) << 16) | (int(bin[18]) << 8) | int(bin[19]);
                        ph = (int(bin[20]) << 24) | (int(bin[21]) << 16) | (int(bin[22]) << 8) | int(bin[23]);
                    } else if (bin.size() >= 2 && bin[0] == 'B' && bin[1] == 'M') {
                        kindstr = "bmp-placeholder";
                    }
                    int rot = 0;
                    if (auto* dj = dynamic_cast<DjVuBook*>(&fresh))
                        rot = dj->page_rotation(static_cast<int>(pg));
                    std::printf("@@PAGE book=%s page=%zu/%zu kind=%s %dx%d rot=%d html=%.1fms bin=%.1fms bytes=%zu htmlbytes=%zu\n",
                                fname_u8(fp).c_str(), pg + 1, total, kindstr, pw, ph, rot,
                                html_ms, bin_ms, bin.size(), html.size());
                }
                // 全页旋转统计（不触发解码）：0/1/2/3 → 0/90/180/270。
                if (auto* dj = dynamic_cast<DjVuBook*>(&fresh)) {
                    size_t rot_pages = 0, first_rot = 0;
                    for (size_t pi = 0; pi < total; ++pi) {
                        if (dj->page_rotation(static_cast<int>(pi)) != 0) {
                            if (rot_pages == 0) first_rot = pi + 1;
                            ++rot_pages;
                        }
                    }
                    std::printf("@@ROT book=%s rot_pages=%zu/%zu first=%zu\n",
                                fname_u8(fp).c_str(), rot_pages, total, first_rot);
                }
            }
            if (const char* at = std::getenv("SR_TOC_HTML_AT")) {
                const auto& spine2 = fresh.get_spine();
                const size_t idx = static_cast<size_t>(std::strtoull(at, nullptr, 10));
                if (idx < spine2.size()) {
                    const std::string h = fresh.get_string(spine2[idx].href);
                    std::printf("@@HTML chapter=%zu len=%zu\n", idx, h.size());
                    std::printf("%s\n@@HTML-END\n", h.c_str());
                }
            }
            if (g_dump_html) {
                const auto& spine2 = fresh.get_spine();
                const size_t nh = std::getenv("SR_TOC_HTML_ALL")
                    ? spine2.size() : std::min<size_t>(spine2.size(), 3);
                for (size_t hi = 0; hi < nh; ++hi) {
                    const std::string h = fresh.get_string(spine2[hi].href);
                    std::printf("@@HTML chapter=%zu len=%zu\n", hi, h.size());
                    const size_t lim = std::getenv("SR_TOC_HTML_FULL") ? h.size() : 4000;
                    const std::string head = h.substr(0, std::min<size_t>(h.size(), lim));
                    std::printf("%s\n@@HTML-END\n", tsv_sanitize(head).c_str());
                }
            }
            const auto& spine = fresh.get_spine();
            if (!spine.empty()) {
                const auto tc0 = std::chrono::steady_clock::now();
                (void)fresh.get_string(spine.front().href);
                r.first_ch_ms = ms_since(tc0);
                // 正文可用性抽样：前 3 章可见文本（图片页可合法为空，全部为空才判异常）。
                const size_t ns = std::min<size_t>(3, spine.size());
                for (size_t ci = 0; ci < ns; ++ci) {
                    try {
                        ++r.sampled_ch;
                        if (!chapter_has_content(fresh.get_string(spine[ci].href)))
                            ++r.empty_ch;
                    } catch (...) {
                        ++r.empty_ch;
                    }
                }
            }
            if (std::getenv("SR_TOC_WORDS")) {
                const auto tw0 = std::chrono::steady_clock::now();
                (void)fresh.get_total_words();
                r.words_ms = ms_since(tw0);
            }
            if (verbose) {
                r.sample.clear();
                for (size_t k = 0; k < fresh.get_ocf_package().toc.size(); ++k)
                    r.sample.push_back(fresh.get_ocf_package().toc[k]);
            }
        } else {
            r.warm_ms = r.warm_ms <= 0 ? ms : std::min(r.warm_ms, ms);
        }
    }
    if (r.warm_ms <= 0 && times.size() > 1) r.warm_ms = *std::min_element(times.begin(), times.end());
    return true;
}

void print_row(const Row& r, bool verbose) {
    std::printf("[%-4s] %-6s spine=%-5zu toc=%-5zu depth=%-2d load=%7.1fms warm=%6.1fms ch1=%6.1fms words=%7.1fms%s : %s\n",
                r.fmt.c_str(), r.load_failed ? "FAIL" : "ok", r.spine, r.toc, r.max_depth,
                r.load_ms, r.warm_ms, r.first_ch_ms, r.words_ms,
                r.hard_bad() ? "  ANOM" : "",
                clip(r.title.empty() ? r.file : r.title, 48).c_str());
    if (r.load_failed)
        std::printf("        error: %s\n", clip(r.note, 160).c_str());
    else if (r.hard_bad() || r.empty_href || r.href_not_spine || r.dup_href || r.level_jump ||
             r.mojibake || r.empty_ch) {
        std::printf("        empty_label=%zu empty_href=%zu href_oob=%zu unmapped=%zu not_spine=%zu dup=%zu "
                    "jump=%zu mojibake=%zu css_label=%zu empty_ch=%zu/%zu\n",
                    r.empty_label, r.empty_href, r.href_oob, r.href_unmapped, r.href_not_spine,
                    r.dup_href, r.level_jump, r.mojibake, r.css_label, r.empty_ch, r.sampled_ch);
        if (!r.first_unmapped.empty())
            std::printf("        first unmapped href: %s\n", clip(r.first_unmapped, 120).c_str());
    }
    if (verbose && !r.load_failed) {
        for (size_t i = 0; i < r.sample.size(); ++i) {
            const auto& np = r.sample[i];
            if (np.label.empty())
                std::printf("    [EMPTY] #%zu L%d -> %s\n", i, np.order, clip(np.href, 60).c_str());
        }
        const size_t n = r.sample.size();
        const size_t head = std::min<size_t>(n, 10);
        for (size_t i = 0; i < head; ++i) {
            const auto& np = r.sample[i];
            std::printf("    #%-3zu L%d \"%s\" -> %s\n", i, np.order,
                        clip(np.label, 60).c_str(), clip(np.href, 60).c_str());
        }
        if (n > head + 3) std::printf("    ... (%zu entries)\n", n);
        for (size_t i = (n > head + 3 ? n - 3 : head); i < n; ++i) {
            const auto& np = r.sample[i];
            std::printf("    #%-3zu L%d \"%s\" -> %s\n", i, np.order,
                        clip(np.label, 60).c_str(), clip(np.href, 60).c_str());
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string dir = argc > 1 ? argv[1] : "../../data";
    bool verbose = false;
    for (int i = 2; i < argc; ++i) if (std::strcmp(argv[i], "--verbose") == 0) verbose = true;
    const char* filt = std::getenv("SR_TOC_FILTER");
    if (const char* d = std::getenv("SR_TOC_DUMP"))
        g_dump_toc = (d && d[0] != '\0' && d[0] != '0');
    if (const char* d = std::getenv("SR_TOC_HTML"))
        g_dump_html = (d && d[0] != '\0' && d[0] != '0');
    if (const char* d = std::getenv("SR_TOC_CSS"))
        g_dump_css = (d && d[0] != '\0' && d[0] != '0');
    if (const char* d = std::getenv("SR_TOC_DJVU_PROBE"))
        g_djvu_probe = (d && d[0] != '\0' && d[0] != '0');
    int repeat = 3;
    if (const char* rp = std::getenv("SR_TOC_REPEAT")) repeat = std::max(1, std::atoi(rp));

    std::error_code ec;
    if (!fs::exists(dir, ec)) { std::printf("dir not found: %s\n", dir.c_str()); return 2; }
    std::vector<fs::path> files;
    const bool recursive = [] {
        const char* v = std::getenv("SR_TOC_RECURSIVE");
        return v && v[0] != '\0' && v[0] != '0';
    }();
    try {
        std::error_code it_ec;
        if (recursive) {
            fs::recursive_directory_iterator it(dir, it_ec), end;
            for (; !it_ec && it != end; it.increment(it_ec)) {
                try {
                    if (it->is_regular_file()) files.push_back(it->path());
                } catch (...) {}
            }
        } else {
            fs::directory_iterator it(dir, it_ec), end;
            for (; !it_ec && it != end; it.increment(it_ec)) {
                try {
                    if (it->is_regular_file()) files.push_back(it->path());
                } catch (...) {}
            }
        }
        if (it_ec) std::printf("[collect] stopped: %s\n", it_ec.message().c_str());
    } catch (const std::exception& ex) {
        std::printf("[collect] fatal: %s\n", ex.what());
    } catch (...) {
        std::printf("[collect] fatal: unknown\n");
    }
    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        return native_to_utf8(a) < native_to_utf8(b);
    });

    size_t totals[3] = {0, 0, 0}, bad[3] = {0, 0, 0};
    double sum_ms[3] = {0, 0, 0};
    const char* names[3] = {"mobi", "epub", "djvu"};

    for (const fs::path& fp : files) {
        const std::string f = native_to_utf8(fp);
        std::string kind;
        if (ends_with_ci(f, ".mobi") || ends_with_ci(f, ".azw3") || ends_with_ci(f, ".azw"))
            kind = "mobi";
        else if (ends_with_ci(f, ".epub")) kind = "epub";
        else if (ends_with_ci(f, ".djvu") || ends_with_ci(f, ".djv")) kind = "djvu";
        else continue;
        if (filt && *filt && kind != filt) continue;

        Row r;
        std::printf("[try] %s\n", fname_u8(fp).c_str());
        try {
            if (kind == "mobi") run_one<mobi::MobiBook>(fp, kind, repeat, verbose, r);
            else if (kind == "epub") run_one<EPUBBook>(fp, kind, repeat, verbose, r);
            else run_one<DjVuBook>(fp, kind, repeat, verbose, r);
        } catch (const std::exception& ex) {
            r.load_failed = true;
            r.file = fname_u8(fp);
            r.fmt = kind;
            r.note = std::string("exception: ") + ex.what();
        } catch (...) {
            r.load_failed = true;
            r.file = fname_u8(fp);
            r.fmt = kind;
            r.note = "unknown exception";
        }
        print_row(r, verbose);

        const int idx = kind == "mobi" ? 0 : (kind == "epub" ? 1 : 2);
        ++totals[idx];
        if (r.hard_bad()) ++bad[idx];
        sum_ms[idx] += r.warm_ms > 0 ? r.warm_ms : r.load_ms;
    }

    std::printf("\n== summary ==\n");
    std::fflush(stdout);
    int rc = 0;
    for (int i = 0; i < 3; ++i) {
        if (!totals[i]) continue;
        std::printf("%-4s books=%-3zu anomalies=%-3zu avg_warm=%7.1fms\n",
                    names[i], totals[i], bad[i], sum_ms[i] / (double)totals[i]);
        if (bad[i]) rc = 1;
    }
    std::fflush(stdout);
    std::printf("scan-done rc=%d\n", rc);
    std::fflush(stdout);
    return rc;
}
