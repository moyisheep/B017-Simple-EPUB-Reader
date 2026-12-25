#include "PDFCMap.h"

#include <cctype>
#include <cstdlib>

namespace pdfdoc {

namespace {

struct Token {
  enum class Kind { Word, Hex, Array, End } kind = Kind::End;
  std::string word;
  std::string bytes;
  std::vector<std::string> items;
};

class Scanner {
 public:
  explicit Scanner(const std::string& s) : s_(s) {}

  bool next(Token& t) {
    t = Token{};
    skip();
    if (p_ >= s_.size()) {
      t.kind = Token::Kind::End;
      return false;
    }
    const char c = s_[p_];
    if (c == '<') {
      if (p_ + 1 < s_.size() && s_[p_ + 1] == '<') {
        p_ += 2;
        t.kind = Token::Kind::Word;
        t.word = "<<";
        return true;
      }
      p_++;
      t.kind = Token::Kind::Hex;
      int hi = -1;
      while (p_ < s_.size() && s_[p_] != '>') {
        const char d = s_[p_++];
        int v = -1;
        if (d >= '0' && d <= '9') v = d - '0';
        else if (d >= 'a' && d <= 'f') v = d - 'a' + 10;
        else if (d >= 'A' && d <= 'F') v = d - 'A' + 10;
        if (v < 0) continue;
        if (hi < 0) hi = v;
        else {
          t.bytes.push_back(static_cast<char>((hi << 4) | v));
          hi = -1;
        }
      }
      if (hi >= 0) t.bytes.push_back(static_cast<char>(hi << 4));
      if (p_ < s_.size() && s_[p_] == '>') ++p_;
      return true;
    }
    if (c == '[') {
      p_++;
      t.kind = Token::Kind::Array;
      for (;;) {
        skip();
        if (p_ >= s_.size()) break;
        if (s_[p_] == ']') {
          ++p_;
          break;
        }
        if (s_[p_] == '<') {
          Token inner;
          if (!next(inner)) break;
          if (inner.kind == Token::Kind::Hex) t.items.push_back(inner.bytes);
        } else {
          ++p_;
        }
      }
      return true;
    }
    if (c == '/') {
      p_++;
      std::string name;
      while (p_ < s_.size() && !isspace(static_cast<unsigned char>(s_[p_])) && s_[p_] != '/' &&
             s_[p_] != '[' && s_[p_] != ']' && s_[p_] != '<' && s_[p_] != '>' && s_[p_] != '(' &&
             s_[p_] != ')') {
        name.push_back(s_[p_++]);
      }
      t.kind = Token::Kind::Word;
      t.word = name;
      return true;
    }
    if (c == '(') {
      // 跳过字面串（CMap 里偶见）
      p_++;
      int depth = 1;
      while (p_ < s_.size() && depth > 0) {
        const char d = s_[p_++];
        if (d == '\\' && p_ < s_.size()) {
          ++p_;
        } else if (d == '(') {
          ++depth;
        } else if (d == ')') {
          --depth;
        }
      }
      t.kind = Token::Kind::Word;
      return true;
    }
    std::string w;
    while (p_ < s_.size() && !isspace(static_cast<unsigned char>(s_[p_])) && s_[p_] != '<' &&
           s_[p_] != '>' && s_[p_] != '[' && s_[p_] != ']' && s_[p_] != '/' && s_[p_] != '(' &&
           s_[p_] != ')') {
      w.push_back(s_[p_++]);
    }
    if (w.empty()) {
      ++p_;
      t.kind = Token::Kind::Word;
      return true;
    }
    t.kind = Token::Kind::Word;
    t.word = w;
    return true;
  }

 private:
  void skip() {
    while (p_ < s_.size()) {
      const unsigned char c = static_cast<unsigned char>(s_[p_]);
      if (isspace(c)) {
        ++p_;
      } else if (c == '%') {
        while (p_ < s_.size() && s_[p_] != '\n' && s_[p_] != '\r') ++p_;
      } else {
        break;
      }
    }
  }
  const std::string& s_;
  std::size_t p_ = 0;
};

uint32_t bytes_to_u32(const std::string& s) {
  uint32_t v = 0;
  const std::size_t start = s.size() > 4 ? s.size() - 4 : 0;
  for (std::size_t i = start; i < s.size(); ++i) v = (v << 8) | static_cast<unsigned char>(s[i]);
  return v;
}

uint32_t utf16_bytes_to_cp(const std::string& s) {
  if (s.size() >= 4) {
    const uint32_t u = (static_cast<unsigned char>(s[0]) << 8) | static_cast<unsigned char>(s[1]);
    const uint32_t lo = (static_cast<unsigned char>(s[2]) << 8) | static_cast<unsigned char>(s[3]);
    if (u >= 0xD800 && u <= 0xDBFF && lo >= 0xDC00 && lo <= 0xDFFF) {
      return 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
    }
  }
  if (s.size() >= 2) {
    return (static_cast<uint32_t>(static_cast<unsigned char>(s[0])) << 8) |
           static_cast<unsigned char>(s[1]);
  }
  if (s.size() == 1) return static_cast<unsigned char>(s[0]);
  return 0;
}

uint32_t utf16_increment(const std::string& dst, uint32_t delta) {
    std::vector<uint16_t> units;
    if (dst.size() >= 2) {
        for (std::size_t i = 0; i + 1 < dst.size(); i += 2) {
            units.push_back(static_cast<uint16_t>((static_cast<unsigned char>(dst[i]) << 8) |
                                                  static_cast<unsigned char>(dst[i + 1])));
        }
    } else if (dst.size() == 1) {
        units.push_back(static_cast<unsigned char>(dst[0]));
    }
    if (units.empty()) return delta;
    std::vector<uint16_t> out = units;
    uint32_t carry = delta;
    for (std::size_t i = out.size(); i-- > 0 && carry > 0;) {
        const uint32_t v = out[i] + carry;
        out[i] = static_cast<uint16_t>(v & 0xffff);
        carry = v >> 16;
    }
    if (out.size() >= 2 && out[0] >= 0xD800 && out[0] <= 0xDBFF && out[1] >= 0xDC00 && out[1] <= 0xDFFF) {
        return 0x10000 + ((out[0] - 0xD800) << 10) + (out[1] - 0xDC00);
    }
    return out.back();
}

}  // namespace

void PDFCMap::set_identity(bool vertical) {
    identity_ = true;
    vertical_ = vertical;
}

PDFCMap PDFCMap::identity(bool vertical) {
    PDFCMap m;
    m.set_identity(vertical);
    return m;
}

void PDFCMap::parse(const std::string& text) {
    Scanner sc(text);
    Token t;
    while (sc.next(t)) {
        if (t.kind != Token::Kind::Word) continue;
        if (t.word == "begincodespacerange") {
            while (sc.next(t) && !(t.kind == Token::Kind::Word && t.word == "endcodespacerange")) {
                if (t.kind != Token::Kind::Hex) continue;
                Token hi;
                if (!sc.next(hi) || hi.kind != Token::Kind::Hex) break;
                CodeRange r;
                r.lo = bytes_to_u32(t.bytes);
                r.hi = bytes_to_u32(hi.bytes);
                r.len = static_cast<int>(t.bytes.empty() ? hi.bytes.size() : t.bytes.size());
                codespace_.push_back(r);
            }
        } else if (t.word == "beginbfchar") {
            while (sc.next(t) && !(t.kind == Token::Kind::Word && t.word == "endbfchar")) {
                if (t.kind != Token::Kind::Hex) continue;
                Token dst;
                if (!sc.next(dst)) break;
                if (dst.kind == Token::Kind::Hex) map_[bytes_to_u32(t.bytes)] = utf16_bytes_to_cp(dst.bytes);
            }
        } else if (t.word == "beginbfrange") {
            while (sc.next(t) && !(t.kind == Token::Kind::Word && t.word == "endbfrange")) {
                const uint32_t lo = bytes_to_u32(t.bytes);
                Token hi;
                if (!sc.next(hi)) break;
                const uint32_t high = bytes_to_u32(hi.bytes);
                Token dst;
                if (!sc.next(dst)) break;
                if (high < lo || high - lo > 65535) continue;
                if (dst.kind == Token::Kind::Hex) {
                    for (uint32_t c = lo; c <= high; ++c) {
                        map_[c] = utf16_increment(dst.bytes, c - lo);
                        if (c == 0xFFFFFFFFu) break;
                    }
                } else if (dst.kind == Token::Kind::Array) {
                    for (uint32_t i = 0; i < dst.items.size() && lo + i <= high; ++i) {
                        map_[lo + i] = utf16_bytes_to_cp(dst.items[i]);
                    }
                }
            }
        } else if (t.word == "begincidchar") {
            while (sc.next(t) && !(t.kind == Token::Kind::Word && t.word == "endcidchar")) {
                if (t.kind != Token::Kind::Hex) continue;
                Token cid;
                if (!sc.next(cid)) break;
                map_[bytes_to_u32(t.bytes)] = static_cast<uint32_t>(std::strtoul(cid.word.c_str(), nullptr, 10));
            }
        } else if (t.word == "begincidrange") {
            while (sc.next(t) && !(t.kind == Token::Kind::Word && t.word == "endcidrange")) {
                if (t.kind != Token::Kind::Hex) continue;
                Token hi;
                if (!sc.next(hi) || hi.kind != Token::Kind::Hex) break;
                Token cid;
                if (!sc.next(cid)) break;
                const uint32_t lo = bytes_to_u32(t.bytes);
                const uint32_t high = bytes_to_u32(hi.bytes);
                const uint32_t base = static_cast<uint32_t>(std::strtoul(cid.word.c_str(), nullptr, 10));
                if (high >= lo && high - lo <= 65535) {
                    Range r;
                    r.lo = lo;
                    r.hi = high;
                    r.dst = base;
                    ranges_.push_back(r);
                }
            }
        } else if (t.word == "usecmap") {
            // 预定义 CMap 的继承：M5 处理；M3 忽略
        }
    }
}

void PDFCMap::split(const std::string& bytes, std::vector<uint32_t>& codes) const {
    codes.clear();
    if (!has_codespace()) {
        // 缺省：2 字节大端（Identity 口径）
        std::size_t i = 0;
        while (i < bytes.size()) {
            uint32_t v = static_cast<unsigned char>(bytes[i]);
            if (i + 1 < bytes.size()) v = (v << 8) | static_cast<unsigned char>(bytes[i + 1]);
            codes.push_back(v);
            i += 2;
        }
        return;
    }
    std::size_t i = 0;
    while (i < bytes.size()) {
        uint32_t matched = 0;
        bool found = false;
        for (const CodeRange& r : codespace_) {
            if (r.len <= 0 || r.len > 4) continue;
            if (i + static_cast<std::size_t>(r.len) > bytes.size()) continue;
            uint32_t v = 0;
            for (int k = 0; k < r.len; ++k) v = (v << 8) | static_cast<unsigned char>(bytes[i + k]);
            if (v >= r.lo && v <= r.hi) {
                matched = v;
                found = true;
                i += static_cast<std::size_t>(r.len);
                break;
            }
        }
        if (!found) {
            matched = static_cast<unsigned char>(bytes[i]);
            ++i;
        }
        codes.push_back(matched);
    }
}

bool PDFCMap::lookup(uint32_t code, uint32_t& out) const {
    auto it = map_.find(code);
    if (it != map_.end()) {
        out = it->second;
        return true;
    }
    for (const Range& r : ranges_) {
        if (code >= r.lo && code <= r.hi) {
            out = r.dst + (code - r.lo);
            return true;
        }
    }
    return false;
}

}  // namespace pdfdoc
