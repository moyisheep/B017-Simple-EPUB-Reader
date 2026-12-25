#include "PDFFont.h"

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

int PDFFont::glyph_id(uint32_t code) const {
    if (composite_) return static_cast<int>(code);
    return static_cast<int>(code);
}

}  // namespace pdfdoc
