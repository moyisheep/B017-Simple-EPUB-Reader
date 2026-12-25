#include "PDFText.h"

#include <algorithm>
#include <cmath>

namespace pdfdoc {

std::string pdf_utf8_from_codepoint(uint32_t cp) {
    std::string out;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

namespace {

struct FlatGlyph {
    float x = 0, y = 0, adv = 0, size = 0;
    uint32_t unicode = 0xFFFD;
};

}  // namespace

std::vector<PDFTextLineInternal> pdf_extract_text_lines(const PDFDisplayList& dl) {
    std::vector<PDFTextLineInternal> lines;
    std::vector<FlatGlyph> glyphs;
    for (const PDFTextRun& run : dl.runs) {
        for (const PDFDisplayGlyph& g : run.glyphs) glyphs.push_back(FlatGlyph{g.x, g.y, g.adv, g.size, g.unicode});
    }
    if (glyphs.empty()) return lines;

    // 自上而下（y 降序）聚基线
    std::sort(glyphs.begin(), glyphs.end(), [](const FlatGlyph& a, const FlatGlyph& b) {
        if (a.y != b.y) return a.y > b.y;
        return a.x < b.x;
    });

    std::vector<std::vector<FlatGlyph>> groups;
    for (const FlatGlyph& g : glyphs) {
        if (groups.empty()) {
            groups.push_back({g});
            continue;
        }
        const FlatGlyph& ref = groups.back().front();
        const float tol = 0.15f * std::max(g.size, ref.size);
        if (std::fabs(g.y - ref.y) <= tol) {
            groups.back().push_back(g);
        } else {
            groups.push_back({g});
        }
    }

    for (auto& grp : groups) {
        std::sort(grp.begin(), grp.end(), [](const FlatGlyph& a, const FlatGlyph& b) { return a.x < b.x; });
        PDFTextLineInternal line;
        line.x0 = line.y0 = 1e30;
        line.x1 = line.y1 = -1e30;
        std::vector<PDFTextSpan> words;
        std::string text;
        float prev_end = 0;
        bool have_prev = false;
        PDFTextSpan cur_word;
        bool in_word = false;
        double baseline_max = -1e30;
        double baseline_min = 1e30;
        double size_max = 0;
        for (const FlatGlyph& g : grp) {
            const float tol = 0.2f * std::max(g.size, 1.0f);
            if (have_prev && (g.x - prev_end) > tol) {
                text.push_back(' ');
                if (in_word) {
                    words.push_back(cur_word);
                    in_word = false;
                }
            }
            const std::string u = pdf_utf8_from_codepoint(g.unicode);
            text += u;
            if (!in_word) {
                cur_word = PDFTextSpan{g.x, g.y - 0.25f * g.size, g.x + g.adv, g.y + 0.75f * g.size, u};
                in_word = true;
            } else {
                cur_word.x1 = std::max(cur_word.x1, static_cast<double>(g.x + g.adv));
                cur_word.y0 = std::min(cur_word.y0, static_cast<double>(g.y - 0.25f * g.size));
                cur_word.y1 = std::max(cur_word.y1, static_cast<double>(g.y + 0.75f * g.size));
                cur_word.text += u;
            }
            line.x0 = std::min(line.x0, static_cast<double>(g.x));
            line.x1 = std::max(line.x1, static_cast<double>(g.x + g.adv));
            line.y0 = std::min(line.y0, static_cast<double>(g.y - 0.25f * g.size));
            line.y1 = std::max(line.y1, static_cast<double>(g.y + 0.75f * g.size));
            baseline_max = std::max(baseline_max, static_cast<double>(g.y));
            baseline_min = std::min(baseline_min, static_cast<double>(g.y));
            size_max = std::max(size_max, static_cast<double>(g.size));
            prev_end = g.x + g.adv;
            have_prev = true;
        }
        if (in_word) words.push_back(cur_word);
        line.text = text;
        line.words = std::move(words);
        lines.push_back(std::move(line));
    }

    // 行序：自上而下（y1 降序），再自左向右
    std::sort(lines.begin(), lines.end(), [](const PDFTextLineInternal& a, const PDFTextLineInternal& b) {
        if (std::fabs(a.y1 - b.y1) > 0.5) return a.y1 > b.y1;
        return a.x0 < b.x0;
    });
    return lines;
}

std::vector<PDFTextLine> pdf_normalize_text_lines(const std::vector<PDFTextLineInternal>& lines,
                                                  const PDFDisplayList& dl) {
    std::vector<PDFTextLine> out;
    const double W = dl.width_pt > 0 ? dl.width_pt : 1.0;
    const double H = dl.height_pt > 0 ? dl.height_pt : 1.0;
    out.reserve(lines.size());
    for (const PDFTextLineInternal& l : lines) {
        PDFTextLine n;
        n.x = static_cast<float>(l.x0 / W);
        n.y = static_cast<float>(1.0 - l.y1 / H);
        n.w = static_cast<float>((l.x1 - l.x0) / W);
        n.h = static_cast<float>((l.y1 - l.y0) / H);
        n.text = l.text;
        for (const PDFTextSpan& w : l.words) {
            PDFTextWord ww;
            ww.x = static_cast<float>(w.x0 / W);
            ww.y = static_cast<float>(1.0 - w.y1 / H);
            ww.w = static_cast<float>((w.x1 - w.x0) / W);
            ww.h = static_cast<float>((w.y1 - w.y0) / H);
            ww.text = w.text;
            n.words.push_back(std::move(ww));
        }
        out.push_back(std::move(n));
    }
    return out;
}

std::string pdf_lines_to_text(const std::vector<PDFTextLineInternal>& lines) {
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += lines[i].text;
    }
    return out;
}

}  // namespace pdfdoc
