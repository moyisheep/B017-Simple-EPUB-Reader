#include "PDFObjectStream.h"

#include <cstdlib>

#include "PDFLexer.h"

namespace pdfdoc {

bool PDFObjectStream::parse(const std::vector<uint8_t>& data, int n, int first, std::string* err) {
    entries_.clear();
    first_ = first;
    if (n < 0 || n > 5000000) {
        if (err) *err = "objstm: bad /N";
        return false;
    }
    if (first < 0 || static_cast<std::size_t>(first) > data.size()) {
        if (err) *err = "objstm: bad /First";
        return false;
    }
    PDFLexer lex(data.data(), static_cast<std::size_t>(first), 0, 0);
    entries_.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        int64_t num = 0, off = 0;
        if (!lex.read_int64(num) || !lex.read_int64(off)) {
            if (err) *err = "objstm: truncated header";
            return false;
        }
        entries_.emplace_back(static_cast<int>(num), static_cast<uint64_t>(off));
    }
    return true;
}

bool PDFObjectStream::at(int index, int& objnum, uint64_t& offset) const {
    if (index < 0 || static_cast<std::size_t>(index) >= entries_.size()) return false;
    objnum = entries_[static_cast<std::size_t>(index)].first;
    offset = entries_[static_cast<std::size_t>(index)].second;
    return true;
}

int PDFObjectStream::index_of(int objnum) const {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].first == objnum) return static_cast<int>(i);
    }
    return -1;
}

}  // namespace pdfdoc
