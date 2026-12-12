// MobiImage.cpp —— C1：从 MobiBook.cpp 提取的图像/Flow 资源子系统。
// 改 MOBI 图像/CSS 提取逻辑只重编本文件，不影响 PDB 解析/解压/文本转码。
#include "MobiBook.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>

namespace mobi {

// ==================== 内部工具（静态成员） ====================

// 裸文本形态的 CSS 规则片段（不含 '<'）。正文散文几乎不含 '{'，据此区分。
// 也覆盖记录边界切开规则块后、只剩声明与 '}' 的块尾（无 '{'）。
bool MobiBook::looksLikeCssRules(const std::string& s) {
    if (s.find('<') != std::string::npos) return false;
    if (s.find('{') != std::string::npos)
        return s.find('}') != std::string::npos ||
               s.find(';') != std::string::npos ||
               s.find('@') != std::string::npos;
    return s.find('}') != std::string::npos &&
           s.find(':') != std::string::npos &&
           s.find(';') != std::string::npos;
}

// 记录边界切在 <style> 内时，下一记录的头部是裸 CSS，会被当正文渲染。
void MobiBook::stripLeadingCssResidue(std::string& html) {
    size_t k = 0;
    while (k < html.size() && (html[k] == ' ' || html[k] == '\t' ||
                               html[k] == '\r' || html[k] == '\n')) ++k;
    const size_t first_tag = html.find('<', k);
    if (first_tag == std::string::npos || first_tag == k) return;
    if (looksLikeCssRules(html.substr(k, first_tag - k)))
        html.erase(k, first_tag - k);
}

// ==================== 图像提取 ====================

bool MobiBook::detectImageType(const std::vector<uint8_t>& data, std::string& ext, std::string& mime) {
    return detectImageType(data.data(), data.size(), ext, mime);
}

bool MobiBook::detectImageType(const uint8_t* data, size_t len, std::string& ext, std::string& mime) {
    if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        ext = ".jpg"; mime = "image/jpeg"; return true;
    }
    if (len >= 8 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E &&
        data[3] == 0x47 && data[4] == 0x0D && data[5] == 0x0A && data[6] == 0x1A && data[7] == 0x0A) {
        ext = ".png"; mime = "image/png"; return true;
    }
    if (len >= 6 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F' &&
        data[3] == '8' && (data[4] == '7' || data[4] == '9') && data[5] == 'a') {
        ext = ".gif"; mime = "image/gif"; return true;
    }
    if (len >= 2 && data[0] == 'B' && data[1] == 'M') {
        ext = ".bmp"; mime = "image/bmp"; return true;
    }
    return false;
}

void MobiBook::extractImages() {
    m_res_records.clear();
    m_image_names.clear();
    m_image_hrefs.clear();
    if (!m_has_mobi_header) return;

    uint32_t first_img = m_mobi_header.first_image_index;
    uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
    if (first_img == 0 || first_img == 0xFFFFFFFF || first_img >= rec_count) return;

    uint32_t end = rec_count;
    uint32_t first_non_book = m_mobi_header.first_non_book_index;
    if (first_non_book > first_img && first_non_book < rec_count) {
        end = first_non_book;
    }
    if (m_kf8_boundary > first_img && m_kf8_boundary < end) {
        end = m_kf8_boundary;
    }

    for (uint32_t i = first_img; i < end; ++i) {
        uint32_t off = recordOffset(i);
        uint32_t len = recordLengthSafe(i);
        uint32_t recindex = i - first_img + 1;   // recindex 为 1 基
        if (len == 0 || len > 64 * 1024 * 1024) {
            m_image_hrefs[recindex] = "";
            continue;
        }
        std::string ext, mime;
        auto head = m_file.read_vec(off, std::min<uint32_t>(len, 8));
        if (head.empty() || !detectImageType(head.data(), head.size(), ext, mime)) {
            m_image_hrefs[recindex] = "";
            continue;
        }
        std::string name = "image_" + std::to_string(m_res_records.size()) + ext;
        m_image_hrefs[recindex] = name;
        m_image_names.push_back(name);
        ResRec r;
        r.off = off;
        r.len = len;
        r.ext = ext;
        r.mime = mime;
        m_res_records.push_back(std::move(r));
    }
}

// ==================== Flow 资源（CSS / 内嵌字体 / SVG） ====================

// flow 资源类型识别：内嵌字体（sfnt/woff）、SVG，其余按书内 CSS 兜底。
bool MobiBook::detectFlowType(const uint8_t* data, size_t len, std::string& ext, std::string& mime) {
    if (len >= 4) {
        if (data[0] == 'O' && data[1] == 'T' && data[2] == 'T' && data[3] == 'O') {
            ext = ".otf"; mime = "font/otf"; return true;
        }
        if (data[0] == 't' && data[1] == 't' && data[2] == 'c' && data[3] == 'f') {
            ext = ".ttc"; mime = "font/collection"; return true;
        }
        if (data[0] == 0 && data[1] == 1 && data[2] == 0 && data[3] == 0) {
            ext = ".ttf"; mime = "font/ttf"; return true;
        }
        if (data[0] == 'w' && data[1] == 'O' && data[2] == 'F' && data[3] == 'F') {
            ext = ".woff"; mime = "font/woff"; return true;
        }
        if (data[0] == 'w' && data[1] == 'O' && data[2] == 'F' && data[3] == '2') {
            ext = ".woff2"; mime = "font/woff2"; return true;
        }
    }
    // SVG：可读文本且含 <svg 标签
    size_t printable = 0;
    for (size_t k = 0; k < std::min<size_t>(len, 512); ++k) {
        const uint8_t c = data[k];
        if ((c >= 9 && c <= 126) || c == 10 || c == 13) ++printable;
    }
    if (len > 0 && printable * 10 >= std::min<size_t>(len, 512) * 9) {
        std::string head(reinterpret_cast<const char*>(data), std::min<size_t>(len, 512));
        if (head.find("<svg") != std::string::npos) {
            ext = ".svg"; mime = "image/svg+xml"; return true;
        }
    }
    // 兜底：KF8 flow 非图像资源以书内 CSS 为主
    ext = ".css"; mime = "text/css"; return true;
}

// 枚举正文记录之后、图像/索引记录之前的 flow 资源（CSS / 内嵌字体 / SVG / JS），
// 供 manifest 清单与 has_css/has_font 判定对齐 EPUB 通道。
//
// 2026-12-02 修复：部分 MOBI7/azw3 书把书内 CSS 尾部拼进正文记录区间——HTML 流
// 在某条记录内部结束，其后紧接 CSS，且 CSS 跨多条记录逐字节连续。旧实现只扫描
// [text_end, first_img/kf8_boundary)，既漏掉区间内的 CSS 主片，又把混合记录整体
// 判成正文跳过；本次重构为「Phase A 回扫定位起点 + Phase B 前扫合并区间」：同一
// CSS 流的连续记录合并为一条 ResRec（rec_last 前移），首记录内部切片偏移记入
// decomp_begin。
void MobiBook::extractFlowResources() {
    m_flow_records.clear();
    if (!m_has_mobi_header) return;

    const uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
    if (rec_count == 0) return;

    // 正文记录区间以 PalmDoc record_count 为准（与 parseContentRecords 同口径）；
    // header 的 first/last_content_record 在部分 azw3 上不可靠，仅作兜底。
    uint32_t text_end = m_palm_doc_header.record_count;
    if (text_end == 0 || text_end >= rec_count) {
        text_end = m_mobi_header.last_content_record;
    }
    if (text_end == 0 || text_end == 0xFFFFFFFF || text_end >= rec_count) {
        text_end = 1;
    }
    uint32_t end = rec_count;
    // 注意：不能用 first_non_book_index 截断 flow 区间——KF8 的 CSS/内嵌字体
    // 常落在正文尾与首图记录之间（nonbook 指针早于 first_image_index），
    // 过早截断会把真实 flow 资源排除在外。边界只以首图 / KF8 边界为准。
    const uint32_t first_img = m_mobi_header.first_image_index;
    if (first_img != 0 && first_img != 0xFFFFFFFF && first_img < end) end = first_img;
    if (m_kf8_boundary > text_end && m_kf8_boundary < end) end = m_kf8_boundary;

    static const char* kStructMagic[] = {
        "INDX", "FLIS", "FCIS", "TAGX", "CNCX", "HUFF", "CDIC",
        "FDST", "RESC", "SRCS", "CMET", "AUDI", "VIDE"
    };
    static const char* kHtmlMarks[] = {
        "<html", "<body", "<head", "<!doctype", "<?xml", "<div", "<p>", "<p ",
        "<a ", "</a>", "<span", "<font", "<sup", "<em", "<guide", "<reference",
        "<mbp:", "filepos=", "kindle:pos", "id=\"filepos"
    };

    // 解压文本缓存：Phase A 回扫与 Phase B 前扫复用，避免重复解压同一记录。
    std::map<uint32_t, std::string> decomp_text;
    auto getDecomp = [&](uint32_t i) -> const std::string* {
        auto it = decomp_text.find(i);
        if (it != decomp_text.end()) return it->second.empty() ? nullptr : &it->second;
        std::vector<uint8_t> decomp;
        if (!decompressRecord(i, decomp) || decomp.empty()) {
            decomp_text.emplace(i, std::string());
            return nullptr;
        }
        auto res = decomp_text.emplace(
            i, std::string(reinterpret_cast<const char*>(decomp.data()), decomp.size()));
        return &res.first->second;
    };

    enum class RecPrecheck { Ok, BadLen, Padding, Struct, Image };
    auto precheck = [&](uint32_t i, std::vector<uint8_t>& head) -> RecPrecheck {
        const uint32_t off = recordOffset(i);
        const uint32_t len = recordLengthSafe(i);
        if (len == 0 || len > 64 * 1024 * 1024) return RecPrecheck::BadLen;
        head = m_file.read_vec(off, std::min<uint32_t>(len, 8));
        if (head.empty()) return RecPrecheck::BadLen;
        // 空 padding 记录（1~4 字节全零）跳过，不进入 flow 清单
        if (len <= 4) {
            bool all_zero = true;
            for (uint32_t z = 0; z < len; ++z) if (head[z] != 0) { all_zero = false; break; }
            if (all_zero) return RecPrecheck::Padding;
        }
        std::string magic = readStr(off, 4);
        for (const char* s : kStructMagic) if (magic == s) return RecPrecheck::Struct;
        std::string ext, mime;
        if (detectImageType(head.data(), head.size(), ext, mime)) return RecPrecheck::Image;
        return RecPrecheck::Ok;
    };

    // HTML 正文嗅探 + CSS 正向特征（沿用旧 extractFlowResources 口径）。
    auto classify = [&](const std::string& text, bool& is_text, bool& looks_css) {
        std::string low = text;
        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        is_text = false;
        for (const char* mark : kHtmlMarks) {
            if (low.find(mark) != std::string::npos) { is_text = true; break; }
        }
        // 正文散文：含 HTML 实体或 CJK 且无 CSS 规则特征，按正文碎片跳过。
        if (!is_text) {
            const bool entity = low.find("&#") != std::string::npos ||
                                low.find("&amp;") != std::string::npos ||
                                low.find("&lt;") != std::string::npos;
            bool cjk = false;
            for (size_t k = 0; k + 2 < text.size(); ++k) {
                const unsigned char b0 = static_cast<unsigned char>(text[k]);
                if (b0 >= 0xE0 && b0 <= 0xEF) { cjk = true; break; }
            }
            if (entity || cjk) is_text = true;
        }
        const bool has_atrule =
            low.find("@font-face") != std::string::npos ||
            low.find("@page") != std::string::npos ||
            low.find("@import") != std::string::npos ||
            low.find("@media") != std::string::npos ||
            low.find("@charset") != std::string::npos;
        const bool has_rule_block =
            low.find("{") != std::string::npos &&
            (low.find(":", 0) != std::string::npos);
        const bool has_url = low.find("url(") != std::string::npos;
        looks_css = has_atrule || has_rule_block || has_url;
    };

    // ---- Phase A：从正文尾向前回扫，定位 CSS 区间左边界 ----
    // 纯 CSS 记录继续向前回扫并更新起点；HTML+CSS 混合记录在记录内部切出 CSS
    // 起点后停止；纯 HTML / 结构 / 图像 / padding / 解压失败立即停止。
    uint32_t start_rec = 0, start_begin = 0;
    bool found_start = false;
    constexpr uint32_t kBackDepth = 64;
    uint32_t depth = 0;
    for (uint32_t i = (text_end > 0 ? text_end - 1 : 0);
         i >= 1 && depth < kBackDepth; --i, ++depth) {
        std::vector<uint8_t> head;
        const RecPrecheck pc = precheck(i, head);
        if (pc != RecPrecheck::Ok) break;
        const std::string* textp = getDecomp(i);
        if (!textp) break;
        bool is_text = false, looks_css = false;
        classify(*textp, is_text, looks_css);

        if (is_text && looks_css) {
            // 混合记录：最后一个 `</` 之后的 `>` 再跳过空白，即记录内 CSS 起点。
            const std::string& text = *textp;
            size_t last_close = text.rfind("</");
            size_t cut = std::string::npos;
            if (last_close != std::string::npos) {
                size_t gt = text.find('>', last_close);
                if (gt != std::string::npos) {
                    ++gt;
                    while (gt < text.size() &&
                           (text[gt] == ' ' || text[gt] == '\t' ||
                            text[gt] == '\r' || text[gt] == '\n')) ++gt;
                    cut = gt;
                }
            }
            if (cut != std::string::npos && cut < text.size()) {
                const std::string slice = text.substr(cut);
                bool slice_text = false, slice_css = false;
                classify(slice, slice_text, slice_css);
                // 切片不得含 HTML 标记，且需通过 CSS 正向特征；额外要求出现
                // '}' / ';' / '@' 之一，降低散文片段被误判为 CSS 的置信风险。
                const bool css_punct = slice.find('}') != std::string::npos ||
                                       slice.find(';') != std::string::npos ||
                                       slice.find('@') != std::string::npos;
                if (!slice_text && slice_css && css_punct) {
                    start_rec = i;
                    start_begin = static_cast<uint32_t>(cut);
                    found_start = true;
                }
            }
            break;
        }

        if (!is_text && looks_css) {
            // 纯 CSS 记录：继续向前回扫，看更早记录是否仍属同一 CSS 流。
            const bool css_punct = textp->find('}') != std::string::npos ||
                                   textp->find(';') != std::string::npos ||
                                   textp->find('@') != std::string::npos;
            if (!css_punct) break;
            start_rec = i;
            start_begin = 0;
            found_start = true;
            continue;
        }
        break;
    }

    // ---- Phase B：从起点记录前扫到 end，合并连续 CSS 为一条区间 ----
    ResRec cur;
    bool cur_open = false;
    auto closeCur = [&]() {
        if (cur_open) {
            m_flow_records.push_back(cur);
            cur_open = false;
        }
    };
    if (found_start) {
        cur.rec_index = start_rec;
        cur.rec_last = start_rec;
        cur.decomp_begin = start_begin;
        cur.off = recordOffset(start_rec);
        cur.len = recordLengthSafe(start_rec);
        cur.ext = ".css";
        cur.mime = "text/css";
        cur_open = true;
    }

    for (uint32_t i = found_start ? start_rec : text_end; i < end; ++i) {
        std::vector<uint8_t> head;
        const RecPrecheck pc = precheck(i, head);
        if (pc != RecPrecheck::Ok) { closeCur(); continue; }

        // 字体 / SVG 由原始字节头魔数识别，单记录保留旧行为；先于 CSS 合并收口。
        std::string ext, mime;
        if (detectFlowType(head.data(), head.size(), ext, mime)) {
            const bool is_font_or_svg =
                ext == ".otf" || ext == ".ttc" || ext == ".ttf" ||
                ext == ".woff" || ext == ".woff2" || ext == ".svg";
            if (is_font_or_svg) {
                closeCur();
                ResRec r;
                r.off = recordOffset(i);
                r.len = recordLengthSafe(i);
                r.rec_index = i;
                r.rec_last = i;
                r.decomp_begin = 0;
                r.ext = ext;
                r.mime = mime;
                m_flow_records.push_back(std::move(r));
                continue;
            }
        }

        const std::string* textp = getDecomp(i);
        if (!textp) { closeCur(); continue; }

        // 混合首记录（decomp_begin>0）的 CSS 切片已在 Phase A 验证，
        // 不再按整记录判定，避免被前缀 HTML 误收口。
        if (cur_open && i == cur.rec_index && cur.decomp_begin > 0) continue;

        bool is_text = false, looks_css = false;
        classify(*textp, is_text, looks_css);
        if (!is_text && looks_css) {
            if (cur_open) {
                cur.rec_last = i;
            } else {
                cur = ResRec();
                cur.off = recordOffset(i);
                cur.len = recordLengthSafe(i);
                cur.rec_index = i;
                cur.rec_last = i;
                cur.decomp_begin = 0;
                cur.ext = ".css";
                cur.mime = "text/css";
                cur_open = true;
            }
        } else {
            closeCur();
        }
    }
    closeCur();
}

// extractFlowResources 之后调用：MOBI7/混合 azw 的书内 flow CSS 以裸文本追加在
// 正文记录流末尾。逐记录成章时，混合记录（HTML + CSS）的后半段和其后的纯 CSS
// 记录都会被当作章节正文渲染成可见的 CSS 规则。只在尾部收缩：纯 CSS 记录从
// 章节表移除，混合记录记下截断点（buildChapterDoc 只保留 HTML 前缀）。
void MobiBook::pruneFlowCssChapters() {
    if (m_is_kf8 || m_chapters.empty() || m_flow_records.empty()) return;

    std::map<uint32_t, uint32_t> cut;   // 混合记录号 → 保留的解压字节数
    std::map<uint32_t, char> pure_css;  // 整条记录都是 CSS
    for (const ResRec& r : m_flow_records) {
        if (r.ext != ".css") continue;
        if (r.decomp_begin > 0) cut[r.rec_index] = r.decomp_begin;
        else pure_css[r.rec_index] = 1;
        for (uint32_t i = r.rec_index + 1; i <= r.rec_last && i > r.rec_index; ++i)
            pure_css[i] = 1;
    }
    if (cut.empty() && pure_css.empty()) return;

    auto tagFreeCss = [&](uint32_t rec) {
        std::vector<uint8_t> raw;
        if (!decompressRecord(rec, raw) || raw.empty()) return false;
        const std::string text = decodeText(raw.data(), static_cast<uint32_t>(raw.size()));
        return text.find('<') == std::string::npos && looksLikeCssRules(text);
    };

    // 只裁尾部连续记录，前面章节的 filepos→章节映射不受影响。
    while (m_chapters.size() > 1 && pure_css.count(m_chapters.back().rec_first)) {
        if (!tagFreeCss(m_chapters.back().rec_first)) break;
        m_chapters.pop_back();
    }
    if (m_chapters.empty()) return;

    auto it = cut.find(m_chapters.back().rec_first);
    if (it != cut.end() && it->second > 0) {
        std::vector<uint8_t> raw;
        if (decompressRecord(m_chapters.back().rec_first, raw) &&
            it->second < raw.size()) {
            const uint8_t* p = raw.data() + it->second;
            if (std::memchr(p, '<', raw.size() - it->second) == nullptr)
                m_chapters.back().content_cut = it->second;
        }
    }

    if (m_text_offsets.size() > m_chapters.size() + 1)
        m_text_offsets.resize(m_chapters.size() + 1);
}

// 读取跨记录 flow 资源（书内 CSS 区间）：逐记录解压拼接，再按 decomp_begin
// 切去首记录内的 HTML 前缀；单条记录解压失败时回退该记录原始字节。
// 单记录且 decomp_begin==0 的资源不走此路径（见 get_binary 快路径）。
std::vector<uint8_t> MobiBook::readFlowResource(const ResRec& r) {
    std::vector<uint8_t> out;
    const uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
    const uint32_t first = r.rec_index;
    const uint32_t last = (r.rec_last > r.rec_index) ? r.rec_last : r.rec_index;
    if (first >= rec_count) return {};
    for (uint32_t i = first; i <= last && i < rec_count; ++i) {
        std::vector<uint8_t> decomp;
        if (decompressRecord(i, decomp) && !decomp.empty()) {
            out.insert(out.end(), decomp.begin(), decomp.end());
        } else {
            // 该记录解压失败：回退原始字节，避免区间内出现空洞。
            const uint32_t off = recordOffset(i);
            const uint32_t len = recordLengthSafe(i);
            if (len > 0 && m_file.range_ok(off, len)) {
                std::vector<uint8_t> raw = m_file.read_vec(off, len);
                out.insert(out.end(), raw.begin(), raw.end());
            }
        }
    }
    if (r.decomp_begin > 0 && out.size() > r.decomp_begin) {
        out.erase(out.begin(), out.begin() + r.decomp_begin);
    }
    return out;
}

} // namespace mobi
