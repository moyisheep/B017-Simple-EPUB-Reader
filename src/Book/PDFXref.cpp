#include "PDFXref.h"

#include <algorithm>
#include <cstring>
#include <set>

#include "PDFFilter.h"
#include "PDFLexer.h"

namespace pdfdoc {

namespace {

constexpr std::size_t kMaxXrefSize = 5000000;
constexpr int kMaxXrefDepth = 64;

void set_err(std::string* err, const std::string& s) {
    if (err) *err = s;
}

bool read_window(const PDFSource& src, uint64_t off, std::size_t want, std::vector<uint8_t>& buf) {
    if (off >= src.size()) return false;
    const std::size_t n = static_cast<std::size_t>(std::min<uint64_t>(want, src.size() - off));
    buf.resize(n);
    return n == 0 || src.read_at(off, buf.data(), n);
}

// 在 buffer 里从 end 往前找 "startxref"，取其后的整数。
bool find_startxref(const std::vector<uint8_t>& tail, uint64_t tail_base, uint64_t& out_off) {
    const std::string s(reinterpret_cast<const char*>(tail.data()), tail.size());
    const std::size_t p = s.rfind("startxref");
    if (p == std::string::npos) return false;
    std::size_t q = p + 9;
    while (q < s.size() && (s[q] == ' ' || s[q] == '\r' || s[q] == '\n' || s[q] == '\t')) ++q;
    std::size_t r = q;
    while (r < s.size() && s[r] >= '0' && s[r] <= '9') ++r;
    if (r == q) return false;
    out_off = std::strtoull(s.c_str() + q, nullptr, 10);
    (void)tail_base;
    return true;
}

uint64_t be_uint(const uint8_t* p, int w) {
    uint64_t v = 0;
    for (int i = 0; i < w; ++i) v = (v << 8) | p[i];
    return v;
}

}  // namespace

void PDFXref::set_entry(int idx, const PDFXrefEntry& e, bool overwrite) {
    if (idx < 0 || static_cast<std::size_t>(idx) >= kMaxXrefSize) return;
    const std::size_t u = static_cast<std::size_t>(idx);
    if (entries_.size() <= u) {
        entries_.resize(u + 1);
        present_.resize(u + 1, 0);
    }
    if (!overwrite && present_[u]) return;
    if (!present_[u]) ++count_;
    entries_[u] = e;
    present_[u] = 1;
}

void PDFXref::merge_trailer(const std::map<std::string, PDFValue>& t) {
    for (const auto& kv : t) {
        if (trailer_.find(kv.first) == trailer_.end()) trailer_.insert(kv);
    }
}

const PDFXrefEntry* PDFXref::find(int objnum) const {
    if (objnum < 0 || static_cast<std::size_t>(objnum) >= entries_.size()) return nullptr;
    if (!present_[static_cast<std::size_t>(objnum)]) return nullptr;
    return &entries_[static_cast<std::size_t>(objnum)];
}

const PDFValue* PDFXref::trailer(const std::string& key) const {
    auto it = trailer_.find(key);
    return it == trailer_.end() ? nullptr : &it->second;
}

bool PDFXref::rebuild_by_scan(const PDFSource& src, std::string* err) {
    // 恢复路径（§8.3）：全文扫 `N G obj`，出现同名对象取靠后者。
    const uint64_t fs = src.size();
    if (fs > (256ull << 20)) {
        set_err(err, "repair: file too large for scan");
        return false;
    }
    std::vector<uint8_t> all;
    if (!read_window(src, 0, static_cast<std::size_t>(fs), all)) {
        set_err(err, "repair: read failed");
        return false;
    }
    const std::string s(reinterpret_cast<const char*>(all.data()), all.size());
    std::size_t p = 0;
    std::size_t found = 0;
    while ((p = s.find("obj", p)) != std::string::npos) {
        const std::size_t obj_end = p + 3;
        if (obj_end < s.size()) {
            const char after = s[obj_end];
            const bool boundary = after == ' ' || after == '\r' || after == '\n' || after == '\t' ||
                                  after == '<' || after == '(' || after == '[' || after == '/';
            if (!boundary) {
                p = obj_end;
                continue;
            }
        }
        // 往前解析 gen 与 num
        std::size_t q = p;
        auto skip_ws_back = [&]() {
            while (q > 0 && (s[q - 1] == ' ' || s[q - 1] == '\t')) --q;
        };
        skip_ws_back();
        std::size_t gen_end = q;
        while (q > 0 && s[q - 1] >= '0' && s[q - 1] <= '9') --q;
        if (q == gen_end) {
            p = obj_end;
            continue;
        }
        const int gen = std::atoi(s.substr(q, gen_end - q).c_str());
        skip_ws_back();
        std::size_t num_end = q;
        while (q > 0 && s[q - 1] >= '0' && s[q - 1] <= '9') --q;
        if (q == num_end) {
            p = obj_end;
            continue;
        }
        const int num = std::atoi(s.substr(q, num_end - q).c_str());
        if (num > 0 && num < static_cast<int>(kMaxXrefSize)) {
            PDFXrefEntry e;
            e.kind = PDFXrefEntry::Kind::Offset;
            e.offset = static_cast<uint64_t>(q);
            e.gen = gen;
            set_entry(num, e, true);
            ++found;
        }
        p = obj_end;
    }
    if (found == 0) {
        set_err(err, "repair: no objects found");
        return false;
    }
    // 找 Catalog 作为 /Root 候选：在全文里定位 /Type /Catalog（容忍空白），
    // 取它之前最近的对象头作为对象号，写入 trailer 的 /Root。
    std::size_t cat = s.find("/Type /Catalog");
    if (cat == std::string::npos) cat = s.find("/Type/Catalog");
    if (cat != std::string::npos) {
        int root_num = 0, root_gen = 0;
        std::size_t best_off = 0;
        bool have = false;
        std::size_t p2 = 0;
        while ((p2 = s.find("obj", p2)) != std::string::npos) {
            const std::size_t obj_end = p2 + 3;
            std::size_t q = p2;
            while (q > 0 && (s[q - 1] == ' ' || s[q - 1] == '\t')) --q;
            const std::size_t gen_end = q;
            while (q > 0 && s[q - 1] >= '0' && s[q - 1] <= '9') --q;
            if (q == gen_end) {
                p2 = obj_end;
                continue;
            }
            const int g = std::atoi(s.substr(q, gen_end - q).c_str());
            while (q > 0 && (s[q - 1] == ' ' || s[q - 1] == '\t')) --q;
            const std::size_t num_end = q;
            while (q > 0 && s[q - 1] >= '0' && s[q - 1] <= '9') --q;
            if (q == num_end) {
                p2 = obj_end;
                continue;
            }
            const int nn = std::atoi(s.substr(q, num_end - q).c_str());
            if (nn > 0 && q < cat && (!have || q > best_off)) {
                root_num = nn;
                root_gen = g;
                best_off = q;
                have = true;
            }
            p2 = obj_end;
        }
        if (have) {
            trailer_["Root"] = PDFValue::make_ref(root_num, root_gen);
        }
    }
    repaired_ = true;
    return true;
}

bool PDFXref::parse_classic(const PDFSource& src, uint64_t offset, uint64_t* prev_out,
                            bool* has_prev_out, std::string* err) {
    std::size_t window = 64u << 10;
    for (;;) {
        std::vector<uint8_t> buf;
        if (!read_window(src, offset, window, buf)) {
            set_err(err, "xref: read failed");
            return false;
        }
        PDFLexer lex(buf.data(), buf.size(), 0, offset);
        if (!lex.consume("xref")) {
            set_err(err, "xref: missing xref keyword");
            return false;
        }
        bool need_more = false;
        bool done = false;
        std::map<std::string, PDFValue> trailer;
        while (!done) {
            lex.skip_space();
            if (lex.eof()) {
                need_more = true;
                break;
            }
            const std::size_t save = lex.pos();
            if (lex.consume("trailer")) {
                PDFValue t;
                if (!lex.parse_value(t, 0)) {
                    if (lex.truncated()) {
                        need_more = true;
                        break;
                    }
                    set_err(err, "xref: bad trailer");
                    return false;
                }
                if (t.is_dict()) trailer = std::move(t.dict);
                done = true;
                break;
            }
            lex.set_pos(save);
            int64_t first = 0, count = 0;
            if (!lex.read_int64(first) || !lex.read_int64(count) || count < 0 || count > 5000000) {
                if (lex.truncated()) {
                    need_more = true;
                    break;
                }
                set_err(err, "xref: bad subsection header");
                return false;
            }
            for (int64_t i = 0; i < count; ++i) {
                int64_t off = 0, gen = 0;
                if (!lex.read_int64(off)) {
                    if (lex.truncated()) { need_more = true; break; }
                    set_err(err, "xref: bad entry offset");
                    return false;
                }
                if (!lex.read_int64(gen)) {
                    if (lex.truncated()) { need_more = true; break; }
                    set_err(err, "xref: bad entry gen");
                    return false;
                }
                if (!lex.consume("n") && !lex.consume("f")) {
                    if (lex.truncated()) { need_more = true; break; }
                    set_err(err, "xref: bad entry type");
                    return false;
                }
                const char kind = buf[lex.pos() - 1];
                PDFXrefEntry e;
                if (kind == 'n') {
                    e.kind = PDFXrefEntry::Kind::Offset;
                    e.offset = static_cast<uint64_t>(off);
                    e.gen = static_cast<int>(gen);
                } else {
                    e.kind = PDFXrefEntry::Kind::Free;
                }
                set_entry(static_cast<int>(first + i), e, false);
            }
            if (need_more) break;
        }
        if (need_more) {
            if (window >= (16u << 20)) {
                set_err(err, "xref: table too large");
                return false;
            }
            window *= 4;
            continue;
        }
        // 同一段的 /XRefStm 流优先于经典表
        merge_trailer(trailer);
        if (auto it = trailer.find("XRefStm"); it != trailer.end() && it->second.is_int()) {
            uint64_t dummy_prev = 0;
            bool dummy_has = false;
            if (!parse_xref_stream(src, static_cast<uint64_t>(it->second.i), true, &dummy_prev,
                                   &dummy_has, err)) {
                return false;
            }
        }
        if (has_prev_out) *has_prev_out = false;
        if (auto it = trailer.find("Prev"); it != trailer.end() && it->second.is_int()) {
            if (prev_out) *prev_out = static_cast<uint64_t>(it->second.i);
            if (has_prev_out) *has_prev_out = true;
        }
        return true;
    }
}

bool PDFXref::parse_xref_stream_data(const std::vector<uint8_t>& data, const PDFValue& dict,
                                     bool overwrite, std::string* err) {
    const PDFValue* w = dict.find("W");
    if (!w || !w->is_array() || w->arr.size() < 3) {
        set_err(err, "xref stream: missing /W");
        return false;
    }
    int widths[3] = {0, 0, 0};
    for (int k = 0; k < 3; ++k) {
        if (!w->arr[static_cast<std::size_t>(k)].is_int()) {
            set_err(err, "xref stream: bad /W");
            return false;
        }
        widths[k] = static_cast<int>(w->arr[static_cast<std::size_t>(k)].i);
        if (widths[k] < 0 || widths[k] > 8) {
            set_err(err, "xref stream: bad /W width");
            return false;
        }
    }
    const std::size_t row = static_cast<std::size_t>(widths[0] + widths[1] + widths[2]);
    if (row == 0) {
        set_err(err, "xref stream: zero row");
        return false;
    }
    std::vector<std::pair<int64_t, int64_t>> ranges;
    const PDFValue* index = dict.find("Index");
    if (index && index->is_array() && index->arr.size() >= 2) {
        for (std::size_t i = 0; i + 1 < index->arr.size(); i += 2) {
            ranges.emplace_back(index->arr[i].to_int(), index->arr[i + 1].to_int());
        }
    } else {
        const PDFValue* sz = dict.find("Size");
        const int64_t size = sz ? sz->to_int() : 0;
        ranges.emplace_back(0, size);
    }
    std::size_t pos = 0;
    for (const auto& r : ranges) {
        for (int64_t i = 0; i < r.second; ++i) {
            if (pos + row > data.size()) {
                set_err(err, "xref stream: truncated entries");
                return false;
            }
            const uint8_t* p = data.data() + pos;
            const int type = widths[0] == 0 ? 1 : static_cast<int>(be_uint(p, widths[0]));
            const uint64_t f2 = be_uint(p + widths[0], widths[1]);
            const uint64_t f3 = be_uint(p + widths[0] + widths[1], widths[2]);
            pos += row;
            PDFXrefEntry e;
            if (type == 0) {
                e.kind = PDFXrefEntry::Kind::Free;
            } else if (type == 1) {
                e.kind = PDFXrefEntry::Kind::Offset;
                e.offset = f2;
                e.gen = static_cast<int>(f3);
            } else if (type == 2) {
                e.kind = PDFXrefEntry::Kind::InObjStm;
                e.container = static_cast<int>(f2);
                e.index = static_cast<int>(f3);
            } else {
                continue;  // 未知类型：按空条目处理
            }
            set_entry(static_cast<int>(r.first + i), e, overwrite);
        }
    }
    return true;
}

bool PDFXref::parse_xref_stream(const PDFSource& src, uint64_t offset, bool overwrite,
                                uint64_t* prev_out, bool* has_prev_out, std::string* err) {
    std::vector<uint8_t> buf;
    if (!read_window(src, offset, 4096, buf)) {
        set_err(err, "xref stream: read failed");
        return false;
    }
    PDFLexer lex(buf.data(), buf.size(), 0, offset);
    PDFValue obj;
    int num = 0, gen = 0;
    if (!lex.parse_indirect(obj, &num, &gen) || !obj.is_stream()) {
        set_err(err, "xref stream: not a stream object");
        return false;
    }
    if (obj.name_of("Type") != "XRef") {
        set_err(err, "xref stream: missing /Type /XRef");
        return false;
    }
    std::vector<uint8_t> data;
    std::string stopped;
    PDFFilterLimits lim;
    if (!pdf_decode_stream_direct(src, obj, lim, data, &stopped, err)) return false;
    if (!stopped.empty()) {
        set_err(err, "xref stream: unsupported filter " + stopped);
        return false;
    }
    if (!parse_xref_stream_data(data, obj, overwrite, err)) return false;
    merge_trailer(obj.dict);
    if (has_prev_out) *has_prev_out = false;
    if (auto it = obj.dict.find("Prev"); it != obj.dict.end() && it->second.is_int()) {
        if (prev_out) *prev_out = static_cast<uint64_t>(it->second.i);
        if (has_prev_out) *has_prev_out = true;
    }
    return true;
}

bool PDFXref::parse_section(const PDFSource& src, uint64_t offset, uint64_t* prev_out,
                            bool* has_prev_out, std::string* err) {
    std::vector<uint8_t> probe;
    if (!read_window(src, offset, 16, probe)) {
        set_err(err, "xref: offset out of range");
        return false;
    }
    std::size_t i = 0;
    while (i < probe.size() && (probe[i] == ' ' || probe[i] == '\r' || probe[i] == '\n' || probe[i] == '\t')) ++i;
    const bool classic = (i + 4 <= probe.size() && std::memcmp(probe.data() + i, "xref", 4) == 0 &&
                          (i + 4 == probe.size() || probe[i + 4] == '\r' || probe[i + 4] == '\n' ||
                           probe[i + 4] == ' ' || probe[i + 4] == '\t'));
    if (classic) return parse_classic(src, offset, prev_out, has_prev_out, err);
    return parse_xref_stream(src, offset, false, prev_out, has_prev_out, err);
}

bool PDFXref::load(const PDFSource& src, std::string* err) {
    entries_.clear();
    present_.clear();
    trailer_.clear();
    count_ = 0;
    repaired_ = false;
    startxref_ = 0;

    const uint64_t fs = src.size();
    if (fs < 16) {
        set_err(err, "file too small");
        return false;
    }
    {
        std::vector<uint8_t> head;
        if (!read_window(src, 0, 1024, head) || head.size() < 5 ||
            std::memcmp(head.data(), "%PDF-", 5) != 0) {
            set_err(err, "not a PDF (missing %PDF header)");
            return false;
        }
    }
    const std::size_t tail_n = static_cast<std::size_t>(std::min<uint64_t>(4096, fs));
    std::vector<uint8_t> tail;
    if (!read_window(src, fs - tail_n, tail_n, tail)) {
        set_err(err, "cannot read file tail");
        return false;
    }
    uint64_t xref_off = 0;
    if (!find_startxref(tail, fs - tail_n, xref_off) || xref_off == 0 || xref_off >= fs) {
        if (!rebuild_by_scan(src, err)) return false;
        return true;
    }
    startxref_ = xref_off;

    std::set<uint64_t> seen;
    uint64_t off = xref_off;
    for (int depth = 0; depth < kMaxXrefDepth; ++depth) {
        if (off == 0 || off >= fs) break;
        if (!seen.insert(off).second) break;
        uint64_t prev = 0;
        bool has_prev = false;
        if (!parse_section(src, off, &prev, &has_prev, err)) {
            // 解析失败：回退修复扫描（只当还没有任何有效条目时）
            if (count_ == 0) {
                entries_.clear();
                present_.clear();
                trailer_.clear();
                count_ = 0;
                if (!rebuild_by_scan(src, err)) return false;
                return true;
            }
            return false;
        }
        if (!has_prev) break;
        off = prev;
    }
    return count_ > 0;
}

}  // namespace pdfdoc
