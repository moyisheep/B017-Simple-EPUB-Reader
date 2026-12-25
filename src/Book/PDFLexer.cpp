#include "PDFLexer.h"

#include <cstring>
#include <cstdlib>

namespace pdfdoc {

namespace {

constexpr int kMaxDepth = 64;

int hex_val(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

bool PDFLexer::is_space(uint8_t c) {
    return c == 0x00 || c == 0x09 || c == 0x0a || c == 0x0c || c == 0x0d || c == 0x20;
}

bool PDFLexer::is_delim(uint8_t c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
           c == '{' || c == '}' || c == '/' || c == '%';
}

void PDFLexer::skip_space() {
    while (pos_ < size_) {
        const uint8_t c = data_[pos_];
        if (is_space(c)) {
            ++pos_;
        } else if (c == '%') {
            while (pos_ < size_ && data_[pos_] != '\n' && data_[pos_] != '\r') ++pos_;
        } else {
            break;
        }
    }
}

bool PDFLexer::consume(const char* kw) {
    skip_space();
    const std::size_t n = std::strlen(kw);
    if (pos_ + n > size_) return false;
    if (std::memcmp(data_ + pos_, kw, n) != 0) return false;
    if (pos_ + n < size_) {
        const uint8_t after = data_[pos_ + n];
        if (!is_space(after) && !is_delim(after)) return false;
    }
    pos_ += n;
    return true;
}

bool PDFLexer::read_int64(int64_t& out) {
    skip_space();
    if (pos_ >= size_) {
        truncated_ = true;
        return false;
    }
    bool neg = false;
    if (data_[pos_] == '+' || data_[pos_] == '-') {
        neg = data_[pos_] == '-';
        ++pos_;
    }
    const std::size_t start = pos_;
    int64_t v = 0;
    int digits = 0;
    while (pos_ < size_) {
        const uint8_t c = data_[pos_];
        if (c < '0' || c > '9') break;
        if (digits >= 18) return false;
        v = v * 10 + (c - '0');
        ++digits;
        ++pos_;
    }
    if (digits == 0) {
        pos_ = start;
        return false;
    }
    out = neg ? -v : v;
    return true;
}

bool PDFLexer::parse_name(std::string& out) {
    // data_[pos_] == '/'
    ++pos_;
    out.clear();
    while (pos_ < size_) {
        const uint8_t c = data_[pos_];
        if (is_space(c) || is_delim(c)) break;
        if (c == '#') {
            if (pos_ + 2 >= size_) {
                truncated_ = true;
                return false;
            }
            const int h = hex_val(data_[pos_ + 1]);
            const int l = hex_val(data_[pos_ + 2]);
            if (h >= 0 && l >= 0) {
                out.push_back(static_cast<char>((h << 4) | l));
                pos_ += 3;
                continue;
            }
        }
        out.push_back(static_cast<char>(c));
        ++pos_;
    }
    return true;
}

bool PDFLexer::parse_literal_string(std::string& out) {
    // data_[pos_] == '('
    ++pos_;
    out.clear();
    int depth = 1;
    while (pos_ < size_) {
        const uint8_t c = data_[pos_++];
        if (c == '\\') {
            if (pos_ >= size_) {
                truncated_ = true;
                return false;
            }
            const uint8_t e = data_[pos_++];
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case '(': out.push_back('('); break;
                case ')': out.push_back(')'); break;
                case '\\': out.push_back('\\'); break;
                case '\r':
                    if (pos_ < size_ && data_[pos_] == '\n') ++pos_;
                    break;
                case '\n':
                    break;
                default:
                    if (e >= '0' && e <= '7') {
                        int v = e - '0';
                        for (int k = 0; k < 2 && pos_ < size_; ++k) {
                            const uint8_t d = data_[pos_];
                            if (d < '0' || d > '7') break;
                            v = v * 8 + (d - '0');
                            ++pos_;
                        }
                        out.push_back(static_cast<char>(v & 0xff));
                    } else {
                        out.push_back(static_cast<char>(e));
                    }
                    break;
            }
        } else if (c == '(') {
            ++depth;
            out.push_back('(');
        } else if (c == ')') {
            if (--depth == 0) return true;
            out.push_back(')');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    truncated_ = true;
    return false;
}

bool PDFLexer::parse_hex_string(std::string& out) {
    // data_[pos_] == '<'（且下一个不是 '<'）
    ++pos_;
    out.clear();
    int hi = -1;
    while (pos_ < size_) {
        const uint8_t c = data_[pos_++];
        if (c == '>') {
            if (hi >= 0) out.push_back(static_cast<char>(hi << 4));
            return true;
        }
        if (is_space(c)) continue;
        const int v = hex_val(c);
        if (v < 0) return false;
        if (hi < 0) {
            hi = v;
        } else {
            out.push_back(static_cast<char>((hi << 4) | v));
            hi = -1;
        }
    }
    truncated_ = true;
    return false;
}

bool PDFLexer::parse_number(PDFValue& out, bool& is_int, int64_t& iv) {
    // 读一个数值记号（不做引用判断）。
    const std::size_t start = pos_;
    bool neg = false;
    if (pos_ < size_ && (data_[pos_] == '+' || data_[pos_] == '-')) {
        neg = data_[pos_] == '-';
        ++pos_;
    }
    int digits = 0;
    bool dot = false;
    int exponent = 0;
    while (pos_ < size_) {
        const uint8_t c = data_[pos_];
        if (c >= '0' && c <= '9') {
            ++digits;
            ++pos_;
        } else if (c == '.' && !dot) {
            dot = true;
            ++pos_;
        } else if ((c == 'e' || c == 'E') && digits > 0) {
            std::size_t p = pos_ + 1;
            if (p < size_ && (data_[p] == '+' || data_[p] == '-')) ++p;
            if (p < size_ && data_[p] >= '0' && data_[p] <= '9') {
                exponent = 1;
                pos_ = p;
                while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') ++pos_;
                break;
            }
            break;
        } else {
            break;
        }
    }
    if (digits == 0) {
        pos_ = start;
        return false;
    }
    const std::string text(reinterpret_cast<const char*>(data_ + start), pos_ - start);
    (void)exponent;
    if (!dot) {
        int64_t v = 0;
        // 手工解析（不依赖 strtoll 的 locale 行为）
        std::size_t k = 0;
        bool n2 = false;
        if (text[0] == '+' || text[0] == '-') {
            n2 = text[0] == '-';
            k = 1;
        }
        for (; k < text.size(); ++k) {
            if (v > (INT64_MAX - 9) / 10) break;
            v = v * 10 + (text[k] - '0');
        }
        (void)neg;
        is_int = true;
        iv = n2 ? -v : v;
        out = PDFValue::make_int(iv);
    } else {
        is_int = false;
        out = PDFValue::make_real(std::strtod(text.c_str(), nullptr));
    }
    return true;
}

bool PDFLexer::try_parse_ref(PDFValue& out) {
    // 进入时 pos_ 在整数之后。尝试 `gen R`，成功则 out 为 Ref，否则恢复 pos_。
    const std::size_t save = pos_;
    skip_space();
    const std::size_t gen_start = pos_;
    int digits = 0;
    int64_t gen = 0;
    while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') {
        gen = gen * 10 + (data_[pos_] - '0');
        ++pos_;
        ++digits;
    }
    if (digits > 0) {
        skip_space();
        if (pos_ < size_ && data_[pos_] == 'R') {
            const uint8_t after = (pos_ + 1 < size_) ? data_[pos_ + 1] : 0;
            if (pos_ + 1 >= size_ || is_space(after) || is_delim(after)) {
                ++pos_;
                out.g = gen;
                out.type = PDFValueType::Ref;
                return true;
            }
        }
    }
    (void)gen_start;
    pos_ = save;
    return false;
}

bool PDFLexer::parse_array(PDFValue& out, int depth) {
    ++pos_;  // '['
    out = PDFValue::make_array();
    for (;;) {
        skip_space();
        if (pos_ >= size_) {
            truncated_ = true;
            return false;
        }
        if (data_[pos_] == ']') {
            ++pos_;
            return true;
        }
        PDFValue elem;
        if (!parse_value(elem, depth + 1)) return false;
        out.arr.push_back(std::move(elem));
    }
}

bool PDFLexer::parse_dict(PDFValue& out, int depth) {
    pos_ += 2;  // '<<'
    out = PDFValue::make_dict();
    for (;;) {
        skip_space();
        if (pos_ >= size_) {
            truncated_ = true;
            return false;
        }
        if (data_[pos_] == '>' && pos_ + 1 < size_ && data_[pos_ + 1] == '>') {
            pos_ += 2;
            return true;
        }
        if (data_[pos_] != '/') return false;
        std::string key;
        if (!parse_name(key)) return false;
        PDFValue val;
        if (!parse_value(val, depth + 1)) return false;
        out.dict.insert_or_assign(std::move(key), std::move(val));
    }
}

bool PDFLexer::parse_value(PDFValue& out, int depth) {
    if (depth > kMaxDepth) {
        depth_exceeded_ = true;
        return false;
    }
    skip_space();
    if (pos_ >= size_) {
        truncated_ = true;
        return false;
    }
    const uint8_t c = data_[pos_];
    if (c == '/') {
        std::string n;
        if (!parse_name(n)) return false;
        out = PDFValue::make_name(std::move(n));
        return true;
    }
    if (c == '(') {
        std::string s;
        if (!parse_literal_string(s)) return false;
        out = PDFValue::make_string(std::move(s));
        return true;
    }
    if (c == '<') {
        if (pos_ + 1 < size_ && data_[pos_ + 1] == '<') return parse_dict(out, depth);
        std::string s;
        if (!parse_hex_string(s)) return false;
        out = PDFValue::make_string(std::move(s));
        return true;
    }
    if (c == '[') return parse_array(out, depth);
    if (c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
        bool is_int = false;
        int64_t iv = 0;
        if (!parse_number(out, is_int, iv)) return false;
        if (is_int) {
            const int64_t num = iv;
            if (try_parse_ref(out)) {
                out.i = num;
                return true;
            }
            out = PDFValue::make_int(num);
        }
        return true;
    }
    // 关键字：true / false / null
    const std::size_t start = pos_;
    while (pos_ < size_ && !is_space(data_[pos_]) && !is_delim(data_[pos_])) ++pos_;
    if (start == pos_) return false;
    const std::string word(reinterpret_cast<const char*>(data_ + start), pos_ - start);
    if (word == "true") { out = PDFValue::make_bool(true); return true; }
    if (word == "false") { out = PDFValue::make_bool(false); return true; }
    if (word == "null") { out = PDFValue{}; return true; }
    return false;
}

bool PDFLexer::parse_indirect(PDFValue& out, int* objnum, int* gen) {
    skip_space();
    int64_t num = 0, g = 0;
    if (!read_int64(num)) return false;
    skip_space();
    if (!read_int64(g)) return false;
    if (!consume("obj")) return false;
    if (!parse_value(out, 0)) return false;
    if (objnum) *objnum = static_cast<int>(num);
    if (gen) *gen = static_cast<int>(g);

    if (out.is_dict()) {
        const std::size_t save = pos_;
        skip_space();
        if (pos_ + 6 <= size_ && std::memcmp(data_ + pos_, "stream", 6) == 0 &&
            (pos_ + 6 >= size_ || is_space(data_[pos_ + 6]) || is_delim(data_[pos_ + 6]))) {
            pos_ += 6;
            if (pos_ < size_ && data_[pos_] == '\r') {
                ++pos_;
                if (pos_ < size_ && data_[pos_] == '\n') ++pos_;
            } else if (pos_ < size_ && data_[pos_] == '\n') {
                ++pos_;
            }
            out.type = PDFValueType::Stream;
            out.stream_offset = base_offset_ + pos_;
            const PDFValue* len = out.find("Length");
            if (len && len->is_int() && len->i >= 0) {
                out.stream_length = static_cast<uint64_t>(len->i);
            } else {
                out.stream_len_unknown = true;
            }
        } else {
            pos_ = save;
        }
    }
    return true;
}

}  // namespace pdfdoc
