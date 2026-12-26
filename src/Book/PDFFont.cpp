#include "PDFFont.h"

#include <algorithm>

#include "PDFContentLexer.h"
#include "PDFDisplayList.h"
#include "PDFResolver.h"

namespace pdfdoc {

bool PDFFont::init(PDFResolver& resolver, int objnum, const std::shared_ptr<const PDFValue>& dict) {
    objnum_ = objnum;
    dict_ = dict;
    if (!dict_ || !dict_->is_dict()) return false;
    base_font_ = dict_->name_of("BaseFont");
    const std::string subtype = dict_->name_of("Subtype");
    composite_ = (subtype == "Type0");

    if (composite_) {
        // 编码：Identity-H/V（M3）；内嵌 CMap 流（M5 起解析，先按 identity 口径兜底）
        if (const PDFValue* enc = dict_->find("Encoding"); enc) {
            if (enc->is_name()) {
                const std::string& en = enc->s;
                vertical_ = en == "Identity-V" || (en.size() >= 2 && en.compare(en.size() - 2, 2, "-V") == 0);
                if (en.rfind("Uni", 0) == 0 &&
                    (en.find("-UCS2") != std::string::npos || en.find("-UTF16") != std::string::npos)) {
                    predefined_unicode_cmap_ = true;
                    predefined_utf16_ = en.find("-UTF16") != std::string::npos;
                } else {
                    encoding_cmap_ = PDFCMap::identity(vertical_);
                }
                has_encoding_cmap_ = true;
            } else if (enc->is_ref()) {
                auto sp = resolver.deref(enc);
                if (sp && sp->is_stream()) {
                    std::vector<uint8_t> bytes;
                    std::string stopped, err;
                    if (resolver.decode_stream(*sp, bytes, &stopped, &err) && stopped.empty()) {
                        encoding_cmap_.parse(std::string(bytes.begin(), bytes.end()));
                        vertical_ = encoding_cmap_.is_vertical();
                        has_encoding_cmap_ = true;
                    }
                }
            }
        }
        if (!has_encoding_cmap_) {
            encoding_cmap_ = PDFCMap::identity(vertical_);
            has_encoding_cmap_ = true;
        }
        if (const PDFValue* df = dict_->find("DescendantFonts"); df && df->is_array() && !df->arr.empty()) {
            cid_font_ = resolver.deref(&df->arr[0]);
        }
        if (cid_font_ && cid_font_->is_dict()) {
            if (const PDFValue* dw = cid_font_->find("DW"); dw && dw->is_number()) {
                default_width_ = dw->number();
            }
            if (const PDFValue* w = cid_font_->find("W"); w && w->is_array()) parse_w(*w);
            if (const PDFValue* csi = cid_font_->find("CIDSystemInfo"); csi && csi->is_dict()) {
                cid_ordering_ucs2_ = csi->name_of("Ordering") == "UCS2";
            }
        }
    } else {
        if (const PDFValue* fc = dict_->find("FirstChar"); fc && fc->is_int()) first_char_ = static_cast<int>(fc->i);
        if (const PDFValue* w = dict_->find("Widths"); w && w->is_array()) {
            widths_.reserve(w->arr.size());
            for (const PDFValue& e : w->arr) widths_.push_back(e.is_number() ? e.number() : 0.0);
        }
        if (const PDFValue* fd = dict_->find("FontDescriptor"); fd) {
            auto fdd = resolver.deref(fd);
            if (fdd && fdd->is_dict()) {
                if (const PDFValue* mw = fdd->find("MissingWidth"); mw && mw->is_number()) missing_width_ = mw->number();
            }
        }
        if (subtype == "Type3") {
            type3_ = true;
            if (const PDFValue* fm = dict_->find("FontMatrix")) {
                std::shared_ptr<const PDFValue> fma = resolver.deref(fm);
                if (fma && fma->is_array() && fma->arr.size() >= 6) {
                    for (int k = 0; k < 6; ++k) {
                        const PDFValue& e = fma->arr[static_cast<std::size_t>(k)];
                        t3_matrix_[k] = e.is_number() ? static_cast<float>(e.number())
                                                      : ((k == 0 || k == 3) ? 1.f : 0.f);
                    }
                }
            }
            if (const PDFValue* cp = dict_->find("CharProcs")) {
                std::shared_ptr<const PDFValue> cpd = resolver.deref(cp);
                if (cpd && cpd->is_dict()) {
                    for (const auto& kv : cpd->dict) type3_charprocs_.emplace(kv.first, kv.second);
                }
            }
            if (const PDFValue* enc = dict_->find("Encoding")) {
                std::shared_ptr<const PDFValue> ed = resolver.deref(enc);
                if (ed && ed->is_dict()) {
                    if (const PDFValue* diffs = ed->find("Differences")) {
                        std::shared_ptr<const PDFValue> dd = resolver.deref(diffs);
                        if (dd && dd->is_array()) {
                            int code = 0;
                            for (const PDFValue& e : dd->arr) {
                                if (e.is_number()) {
                                    code = static_cast<int>(e.to_int());
                                } else if (e.is_name()) {
                                    type3_encoding_[code] = e.s;
                                    ++code;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    if (const PDFValue* tu = dict_->find("ToUnicode"); tu) {
        auto sp = resolver.deref(tu);
        if (sp && sp->is_stream()) {
            std::vector<uint8_t> bytes;
            std::string stopped, err;
            if (resolver.decode_stream(*sp, bytes, &stopped, &err) && stopped.empty()) {
                to_unicode_.parse(std::string(bytes.begin(), bytes.end()));
                has_to_unicode_ = to_unicode_.has_mapping();
            }
        }
    }
    return true;
}

void PDFFont::parse_w(const PDFValue& w) {
    const auto& arr = w.arr;
    std::size_t i = 0;
    while (i < arr.size()) {
        if (!arr[i].is_int()) {
            ++i;
            continue;
        }
        const int first = static_cast<int>(arr[i].i);
        ++i;
        if (first < 0 || first > 0xFFFF) continue;
        if (i >= arr.size()) break;
        if (arr[i].is_array()) {
            int idx = first;
            for (const PDFValue& e : arr[i].arr) {
                if (idx > 0xFFFF) break;
                if (e.is_number()) cid_widths_[static_cast<uint32_t>(idx)] = e.number();
                ++idx;
            }
            ++i;
        } else if (i + 1 < arr.size() && arr[i].is_int() && arr[i + 1].is_number()) {
            const int last = static_cast<int>(arr[i].i);
            const double width = arr[i + 1].number();
            i += 2;
            if (last >= first && last - first <= 65535 && last <= 0xFFFF) {
                for (int c = first; c <= last; ++c) cid_widths_[static_cast<uint32_t>(c)] = width;
            }
        } else {
            break;
        }
    }
}

double PDFFont::width_1000(uint32_t code) const {
    if (composite_) {
        auto it = cid_widths_.find(code);
        if (it != cid_widths_.end()) return it->second;
        return default_width_;
    }
    const int idx = static_cast<int>(code) - first_char_;
    if (idx >= 0 && static_cast<std::size_t>(idx) < widths_.size()) return widths_[static_cast<std::size_t>(idx)];
    if (missing_width_ > 0) return missing_width_;
    return 500.0;
}

void PDFFont::split(const std::string& bytes, std::vector<uint32_t>& codes) const {
    codes.clear();
    if (composite_) {
        if (predefined_unicode_cmap_) {
            std::size_t i = 0;
            while (i + 1 < bytes.size()) {
                uint32_t c = (static_cast<uint8_t>(bytes[i]) << 8) | static_cast<uint8_t>(bytes[i + 1]);
                i += 2;
                if (predefined_utf16_ && c >= 0xD800 && c <= 0xDBFF && i + 1 < bytes.size()) {
                    const uint32_t lo =
                        (static_cast<uint8_t>(bytes[i]) << 8) | static_cast<uint8_t>(bytes[i + 1]);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                        i += 2;
                    }
                }
                codes.push_back(c);
            }
            return;
        }
        encoding_cmap_.split(bytes, codes);
        return;
    }
    codes.reserve(bytes.size());
    for (unsigned char c : bytes) codes.push_back(c);
}

uint32_t PDFFont::to_unicode(uint32_t code) const {
    if (has_to_unicode_) {
        uint32_t v = 0;
        if (to_unicode_.lookup(code, v)) {
            if (v == 0) return 0xFFFD;
            return v;
        }
    }
    if (composite_ && (cid_ordering_ucs2_ || predefined_unicode_cmap_)) return code;
    if (!composite_) {
        // 无 ToUnicode 的简单字体：只兜底 ASCII 可打印区
        if (code >= 32 && code <= 126) return code;
    }
    return 0xFFFD;
}

std::string PDFFont::type3_glyph_name(uint32_t code) const {
    auto it = type3_encoding_.find(static_cast<int>(code));
    return it == type3_encoding_.end() ? std::string() : it->second;
}

const PDFValue* PDFFont::type3_charproc(const std::string& glyph_name) const {
    auto it = type3_charprocs_.find(glyph_name);
    return it == type3_charprocs_.end() ? nullptr : &it->second;
}

bool pdf_type3_outline(PDFResolver& resolver, const PDFFont& font, uint32_t code,
                       PDFPathCommand& out) {
    out = PDFPathCommand{};
    if (!font.is_type3()) return false;
    const std::string gname = font.type3_glyph_name(code);
    if (gname.empty()) return false;
    const PDFValue* raw = font.type3_charproc(gname);
    if (!raw) return false;
    std::shared_ptr<const PDFValue> st = resolver.deref(raw);
    if (!st || !st->is_stream()) return false;
    std::vector<uint8_t> bytes;
    std::string stopped, err;
    if (!resolver.decode_stream(*st, bytes, &stopped, &err) || !stopped.empty()) return false;
    if (bytes.empty()) return false;

    PDFPathCommand cur;
    bool even_odd = false;
    float cx = 0.f, cy = 0.f;
    auto pt = [&](double x, double y) {
        cur.pts.push_back(static_cast<float>(x));
        cur.pts.push_back(static_cast<float>(y));
    };
    PDFContentLexer lex(bytes.data(), bytes.size());
    PDFContentToken tok;
    std::vector<PDFValue> ops;
    ops.reserve(16);
    auto num_at = [&](std::size_t from_back) -> double {
        if (from_back == 0 || from_back > ops.size()) return 0.0;
        const PDFValue& v = ops[ops.size() - from_back];
        return v.is_number() ? v.number() : 0.0;
    };
    while (lex.next(tok)) {
        if (tok.kind == PDFContentToken::Kind::Value) {
            if (ops.size() < 64) ops.push_back(std::move(tok.value));
            continue;
        }
        if (tok.kind != PDFContentToken::Kind::Op) break;
        const std::string& op = tok.op;
        if (op == "m") {
            cur.verbs.push_back(0);
            pt(num_at(2), num_at(1));
            cx = static_cast<float>(num_at(2));
            cy = static_cast<float>(num_at(1));
        } else if (op == "l") {
            cur.verbs.push_back(1);
            pt(num_at(2), num_at(1));
            cx = static_cast<float>(num_at(2));
            cy = static_cast<float>(num_at(1));
        } else if (op == "c") {
            cur.verbs.push_back(2);
            pt(num_at(6), num_at(5));
            pt(num_at(4), num_at(3));
            pt(num_at(2), num_at(1));
            cx = static_cast<float>(num_at(2));
            cy = static_cast<float>(num_at(1));
        } else if (op == "v") {
            cur.verbs.push_back(2);
            pt(cx, cy);
            pt(num_at(4), num_at(3));
            pt(num_at(2), num_at(1));
            cx = static_cast<float>(num_at(2));
            cy = static_cast<float>(num_at(1));
        } else if (op == "y") {
            cur.verbs.push_back(2);
            pt(num_at(4), num_at(3));
            pt(num_at(2), num_at(1));
            pt(num_at(2), num_at(1));
            cx = static_cast<float>(num_at(2));
            cy = static_cast<float>(num_at(1));
        } else if (op == "h") {
            cur.verbs.push_back(3);
        } else if (op == "re") {
            const float x = static_cast<float>(num_at(4));
            const float y = static_cast<float>(num_at(3));
            const float w = static_cast<float>(num_at(2));
            const float h = static_cast<float>(num_at(1));
            cur.verbs.push_back(0);
            pt(x, y);
            cur.verbs.push_back(1);
            pt(x + w, y);
            cur.verbs.push_back(1);
            pt(x + w, y + h);
            cur.verbs.push_back(1);
            pt(x, y + h);
            cur.verbs.push_back(3);
            cx = x;
            cy = y;
        } else if (op == "f*") {
            even_odd = true;
        } else if (op == "BI") {
            PDFInlineImage ii;
            if (!lex.read_inline_image(ii)) break;
        }
        ops.clear();
    }
    if (lex.failed() || cur.verbs.empty()) return false;
    const float* m = font.type3_matrix();
    for (std::size_t i = 0; i + 1 < cur.pts.size(); i += 2) {
        const float x = cur.pts[i], y = cur.pts[i + 1];
        cur.pts[i] = m[0] * x + m[2] * y + m[4];
        cur.pts[i + 1] = m[1] * x + m[3] * y + m[5];
    }
    cur.fill = true;
    cur.stroke = false;
    cur.even_odd = even_odd;
    out = std::move(cur);
    return true;
}

int PDFFont::glyph_id(uint32_t code) const {
    if (composite_) return static_cast<int>(code);
    return static_cast<int>(code);
}

}  // namespace pdfdoc
