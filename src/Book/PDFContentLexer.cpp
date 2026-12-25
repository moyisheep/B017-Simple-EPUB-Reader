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

bool PDFContentLexer::skip_inline_image() {
    // 1) 读键值对直到操作符 ID
    for (int guard = 0; guard < 32; ++guard) {
        PDFContentToken t;
        if (!next(t)) return false;
        if (t.kind == PDFContentToken::Kind::End) return false;
        if (t.kind == PDFContentToken::Kind::Op && t.op == "ID") {
            std::size_t p = lex_.pos();
            if (p < size_ && is_ws(base_[p])) ++p;  // 单字节分隔
            // 2) 找 EI（前一字节是空白且后一字节是空白/EOF）
            while (p + 1 < size_) {
                if (base_[p] == 'E' && base_[p + 1] == 'I') {
                    const bool prev_ws = (p == 0) || is_ws(base_[p - 1]);
                    const bool next_ok = (p + 2 >= size_) || is_ws(base_[p + 2]) || is_delim(base_[p + 2]);
                    if (prev_ws && next_ok) {
                        lex_.set_pos(p + 2);
                        return true;
                    }
                }
                ++p;
            }
            failed_ = true;
            return false;
        }
    }
    failed_ = true;
    return false;
}

}  // namespace pdfdoc
