#include "PDFContentLexer.h"

#include <cctype>
#include <cstring>

namespace pdfdoc {

namespace {

bool is_ws(uint8_t c) {
    return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

bool is_delim(uint8_t c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' ||
           c == '}' || c == '/' || c == '%';
}

}  // namespace

bool PDFContentLexer::next(PDFContentToken& t) {
    for (;;) {
        lex_.skip_space();
        if (lex_.eof()) {
            t = PDFContentToken{};
            t.kind = PDFContentToken::Kind::End;
            return true;
        }
        const std::size_t p = lex_.pos();
        const uint8_t c = base_[p];
        if (c == '/' || c == '(' || c == '[' || c == '<' || c == '+' || c == '-' || c == '.' ||
            (c >= '0' && c <= '9')) {
            PDFValue v;
            if (!lex_.parse_value(v, 0)) {
                failed_ = true;
                t = PDFContentToken{};
                t.kind = PDFContentToken::Kind::Error;
                return false;
            }
            t = PDFContentToken{};
            t.kind = PDFContentToken::Kind::Value;
            t.value = std::move(v);
            return true;
        }
        std::size_t q = p;
        std::string w;
        while (q < size_ && !is_ws(base_[q]) && !is_delim(base_[q])) {
            w.push_back(static_cast<char>(base_[q]));
            ++q;
        }
        if (w.empty()) {
            lex_.set_pos(p + 1);
            continue;
        }
        lex_.set_pos(q);
        if (w == "true" || w == "false" || w == "null") {
            t = PDFContentToken{};
            t.kind = PDFContentToken::Kind::Value;
            t.value = (w == "true") ? PDFValue::make_bool(true)
                                    : (w == "false") ? PDFValue::make_bool(false) : PDFValue{};
            return true;
        }
        t = PDFContentToken{};
        t.kind = PDFContentToken::Kind::Op;
        t.op = std::move(w);
        return true;
    }
}

namespace {

const char* inline_key_full(const std::string& k) {
    if (k == "W") return "Width";
    if (k == "H") return "Height";
    if (k == "BPC") return "BitsPerComponent";
    if (k == "CS") return "ColorSpace";
    if (k == "F") return "Filter";
    if (k == "DP") return "DecodeParms";
    if (k == "IM") return "ImageMask";
    if (k == "D") return "Decode";
    if (k == "I") return "Interpolate";
    return nullptr;
}

const char* inline_cs_full(const std::string& s) {
    if (s == "G") return "DeviceGray";
    if (s == "RGB") return "DeviceRGB";
    if (s == "CMYK") return "DeviceCMYK";
    if (s == "I") return "Indexed";
    return nullptr;
}

// 未压缩内联样本的精确字节数；有 /Filter 或无法确定分量数时返回 false（退回 EI 扫描）。
bool inline_raw_bytes(const PDFValue& d, std::size_t& out) {
    if (d.find("Filter")) return false;
    const PDFValue* wv = d.find("Width");
    const PDFValue* hv = d.find("Height");
    if (!wv || !hv || !wv->is_number() || !hv->is_number()) return false;
    const long long w = wv->to_int();
    const long long h = hv->to_int();
    if (w <= 0 || h <= 0) return false;
    const PDFValue* im = d.find("ImageMask");
    const bool mask = im && im->is_bool() && im->b;
    int bpc = mask ? 1 : 8;
    const PDFValue* bv = d.find("BitsPerComponent");
    if (bv && bv->is_number()) {
        const long long b = bv->to_int();
        if (b > 0 && b <= 16) bpc = static_cast<int>(b);
    }
    int ncomp = 1;
    if (!mask) {
        const PDFValue* cs = d.find("ColorSpace");
        if (!cs || !cs->is_name()) return false;
        if (cs->s == "DeviceGray") {
            ncomp = 1;
        } else if (cs->s == "DeviceRGB") {
            ncomp = 3;
        } else if (cs->s == "DeviceCMYK") {
            ncomp = 4;
        } else {
            return false;
        }
    }
    const long long row = (w * ncomp * bpc + 7) / 8;
    const long long total = row * h;
    if (total <= 0 || total > (1ll << 30)) return false;
    out = static_cast<std::size_t>(total);
    return true;
}

}  // namespace

bool PDFContentLexer::read_inline_image(PDFInlineImage& out) {
    out = PDFInlineImage{};
    out.dict.type = PDFValueType::Dict;
    std::string key;
    for (int guard = 0; guard < 64; ++guard) {
        PDFContentToken t;
        if (!next(t)) return false;
        if (t.kind == PDFContentToken::Kind::End) break;
        if (t.kind == PDFContentToken::Kind::Op && t.op == "ID") {
            std::size_t p = lex_.pos();
            if (p < size_ && is_ws(base_[p])) ++p;  // ID 后的单字节分隔
            const std::size_t start = p;
            std::size_t expect = 0;
            if (inline_raw_bytes(out.dict, expect) && start + expect <= size_) {
                out.data.assign(base_ + start, base_ + start + expect);
                std::size_t q = start + expect;
                while (q < size_ && is_ws(base_[q])) ++q;
                if (q + 1 < size_ && base_[q] == 'E' && base_[q + 1] == 'I' &&
                    (q + 2 >= size_ || is_ws(base_[q + 2]) || is_delim(base_[q + 2])))
                    q += 2;
                lex_.set_pos(q);
                return true;
            }
            // 带滤镜/无法算长度：按 EI 扫描（前一字节空白，后一字节空白/分隔/EOF）。
            while (p + 1 < size_) {
                if (base_[p] == 'E' && base_[p + 1] == 'I') {
                    const bool prev_ws = (p == 0) || is_ws(base_[p - 1]);
                    const bool next_ok =
                        (p + 2 >= size_) || is_ws(base_[p + 2]) || is_delim(base_[p + 2]);
                    if (prev_ws && next_ok) {
                        std::size_t end = p;
                        if (end > start && is_ws(base_[end - 1])) --end;  // EI 前的分隔空白
                        out.data.assign(base_ + start, base_ + end);
                        lex_.set_pos(p + 2);
                        return true;
                    }
                }
                ++p;
            }
            failed_ = true;
            return false;
        }
        if (t.kind != PDFContentToken::Kind::Value) continue;
        if (key.empty()) {
            if (t.value.is_name()) key = t.value.s;
            continue;
        }
        std::string k = key;
        key.clear();
        if (const char* full = inline_key_full(k)) k = full;
        PDFValue v = std::move(t.value);
        if (k == "ColorSpace" && v.is_name()) {
            if (const char* full = inline_cs_full(v.s)) v.s = full;
        }
        if (out.dict.dict.find(k) == out.dict.dict.end()) out.dict.dict.emplace(k, std::move(v));
    }
    failed_ = true;
    return false;
}

}  // namespace pdfdoc
