#include "PDFFilter.h"

#include "PDFDocument.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <miniz/miniz.h>

namespace pdfdoc {

namespace {

bool ratio_ok(std::size_t out_bytes, std::size_t in_bytes, const PDFFilterLimits& limits) {
    if (out_bytes > limits.max_out) return false;
    const std::size_t allowed = std::max<std::size_t>(in_bytes * limits.max_ratio, 1u << 20);
    return out_bytes <= allowed;
}

void set_err(std::string* err, const std::string& s) {
    if (err) *err = s;
}

int parm_int(const PDFValue* parms, const char* key, int def) {
    if (!parms) return def;
    const PDFValue* v = parms->find(key);
    return (v && v->is_int()) ? static_cast<int>(v->i) : def;
}

bool is_png_predictor(int p) { return p >= 10 && p <= 15; }

}  // namespace

bool pdf_flate_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out,
                      const PDFFilterLimits& limits, std::string* err) {
    out.clear();
    if (n == 0) return true;
    z_stream s;
    std::memset(&s, 0, sizeof(s));
    if (inflateInit(&s) != Z_OK) {
        set_err(err, "flate: init failed");
        return false;
    }
    s.next_in = const_cast<Bytef*>(in);
    s.avail_in = static_cast<uInt>(n);
    uint8_t buf[8192];
    for (;;) {
        s.next_out = buf;
        s.avail_out = sizeof(buf);
        const int rc = inflate(&s, Z_NO_FLUSH);
        const std::size_t produced = sizeof(buf) - s.avail_out;
        if (produced > 0) {
            if (!ratio_ok(out.size() + produced, n, limits)) {
                inflateEnd(&s);
                set_err(err, "flate: output exceeds limit");
                return false;
            }
            out.insert(out.end(), buf, buf + produced);
        }
        if (rc == Z_STREAM_END) break;
        if (rc != Z_OK && rc != Z_BUF_ERROR) {
            inflateEnd(&s);
            set_err(err, "flate: invalid stream");
            return false;
        }
        if (rc == Z_BUF_ERROR && s.avail_in == 0) break;
    }
    inflateEnd(&s);
    return true;
}

bool pdf_lzw_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out,
                    const PDFFilterLimits& limits, int early_change, std::string* err) {
    out.clear();
    std::vector<std::vector<uint8_t>> table(4096);
    auto reset_table = [&table]() {
        table.clear();
        table.resize(4096);
        for (int i = 0; i < 256; ++i) table[static_cast<std::size_t>(i)].assign(1, static_cast<uint8_t>(i));
    };
    reset_table();
    int code_width = 9;
    int next_code = 258;
    std::size_t bit_pos = 0;  // 以 MSB 优先
    auto read_code = [&](int width, int& code) -> bool {
        if (bit_pos + static_cast<std::size_t>(width) > n * 8) return false;
        int v = 0;
        for (int k = 0; k < width; ++k) {
            const std::size_t bp = bit_pos + static_cast<std::size_t>(k);
            const int bit = (in[bp >> 3] >> (7 - (bp & 7))) & 1;
            v = (v << 1) | bit;
        }
        bit_pos += static_cast<std::size_t>(width);
        code = v;
        return true;
    };
    std::vector<uint8_t> prev;
    int code = 0;
    bool have_prev = false;
    for (;;) {
        if (!read_code(code_width, code)) break;
        if (code == 256) {
            reset_table();
            code_width = 9;
            next_code = 258;
            have_prev = false;
            prev.clear();
            continue;
        }
        if (code == 257) break;
        std::vector<uint8_t> entry;
        if (code < next_code && !table[static_cast<std::size_t>(code)].empty()) {
            entry = table[static_cast<std::size_t>(code)];
        } else if (code == next_code && have_prev) {
            entry = prev;
            entry.push_back(prev[0]);
        } else {
            set_err(err, "lzw: invalid code");
            return false;
        }
        if (!ratio_ok(out.size() + entry.size(), n, limits)) {
            set_err(err, "lzw: output exceeds limit");
            return false;
        }
        out.insert(out.end(), entry.begin(), entry.end());
        if (have_prev && next_code < 4096) {
            std::vector<uint8_t> ne = prev;
            ne.push_back(entry[0]);
            table[static_cast<std::size_t>(next_code)] = std::move(ne);
            ++next_code;
            if (code_width < 12 && next_code + early_change == (1 << code_width)) ++code_width;
        }
        prev = std::move(entry);
        have_prev = true;
    }
    return true;
}

bool pdf_ascii_hex_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out, std::string* err) {
    out.clear();
    int hi = -1;
    for (std::size_t i = 0; i < n; ++i) {
        const uint8_t c = in[i];
        if (c == '>') break;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == 0) continue;
        int v = -1;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        if (v < 0) {
            set_err(err, "asciihex: invalid character");
            return false;
        }
        if (hi < 0) {
            hi = v;
        } else {
            out.push_back(static_cast<uint8_t>((hi << 4) | v));
            hi = -1;
        }
    }
    if (hi >= 0) out.push_back(static_cast<uint8_t>(hi << 4));
    return true;
}

bool pdf_ascii85_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out, std::string* err) {
    out.clear();
    uint32_t tuple = 0;
    int count = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const uint8_t c = in[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == 0) continue;
        if (c == '~') break;
        if (c == 'z') {
            if (count != 0) {
                set_err(err, "ascii85: z inside group");
                return false;
            }
            out.insert(out.end(), 4, 0);
            continue;
        }
        if (c < '!' || c > 'u') {
            set_err(err, "ascii85: invalid character");
            return false;
        }
        tuple = tuple * 85 + static_cast<uint32_t>(c - '!');
        ++count;
        if (count == 5) {
            for (int k = 3; k >= 0; --k) out.push_back(static_cast<uint8_t>((tuple >> (k * 8)) & 0xff));
            tuple = 0;
            count = 0;
        }
    }
    if (count > 0) {
        if (count == 1) {
            set_err(err, "ascii85: truncated group");
            return false;
        }
        for (int k = count; k < 5; ++k) tuple = tuple * 85 + 84;
        for (int k = 0; k < count - 1; ++k) {
            out.push_back(static_cast<uint8_t>((tuple >> ((3 - k) * 8)) & 0xff));
        }
    }
    return true;
}

bool pdf_run_length_decode(const uint8_t* in, std::size_t n, std::vector<uint8_t>& out,
                           const PDFFilterLimits& limits, std::string* err) {
    out.clear();
    std::size_t i = 0;
    while (i < n) {
        const uint8_t len = in[i++];
        if (len == 128) break;
        if (len < 128) {
            const std::size_t cnt = static_cast<std::size_t>(len) + 1;
            if (i + cnt > n) {
                set_err(err, "runlength: truncated literal");
                return false;
            }
            if (!ratio_ok(out.size() + cnt, n, limits)) {
                set_err(err, "runlength: output exceeds limit");
                return false;
            }
            out.insert(out.end(), in + i, in + i + cnt);
            i += cnt;
        } else {
            if (i >= n) {
                set_err(err, "runlength: truncated repeat");
                return false;
            }
            const std::size_t cnt = 257 - static_cast<std::size_t>(len);
            if (!ratio_ok(out.size() + cnt, n, limits)) {
                set_err(err, "runlength: output exceeds limit");
                return false;
            }
            out.insert(out.end(), cnt, in[i]);
            ++i;
        }
    }
    return true;
}

bool pdf_apply_predictor(const PDFValue* parms, std::vector<uint8_t>& data, std::string* err) {
    if (!parms || !parms->is_dict()) return true;
    const int predictor = parm_int(parms, "Predictor", 1);
    if (predictor <= 1) return true;
    const int colors = parm_int(parms, "Colors", 1);
    const int bpc = parm_int(parms, "BitsPerComponent", 8);
    const int columns = parm_int(parms, "Columns", 1);
    if (colors <= 0 || bpc <= 0 || columns <= 0 || bpc > 16) {
        set_err(err, "predictor: bad parameters");
        return false;
    }
    const std::size_t bpp = static_cast<std::size_t>((colors * bpc + 7) / 8);
    const std::size_t row_len = (static_cast<std::size_t>(columns) * static_cast<std::size_t>(colors) *
                                 static_cast<std::size_t>(bpc) + 7) / 8;
    if (row_len == 0) return true;

    if (predictor == 2) {
        // TIFF 预测器：按行做差分（8-bit 样本；其它位深按字节差分近似）
        const std::size_t stride = std::max<std::size_t>(1, bpp);
        for (std::size_t row = 0; row + row_len <= data.size(); row += row_len) {
            for (std::size_t j = stride; j < row_len; ++j) {
                data[row + j] = static_cast<uint8_t>(data[row + j] + data[row + j - stride]);
            }
        }
        return true;
    }
    if (!is_png_predictor(predictor)) {
        set_err(err, "predictor: unsupported value");
        return false;
    }
    // PNG 预测器：每行首字节为 filter 类型
    std::vector<uint8_t> out;
    out.reserve(data.size() / (row_len + 1) * row_len + row_len);
    std::vector<uint8_t> prev(row_len, 0);
    std::vector<uint8_t> cur(row_len, 0);
    std::size_t pos = 0;
    while (pos < data.size()) {
        if (pos + 1 + row_len > data.size()) {
            set_err(err, "png predictor: truncated row");
            return false;
        }
        const uint8_t ftype = data[pos++];
        const uint8_t* src = data.data() + pos;
        pos += row_len;
        for (std::size_t i = 0; i < row_len; ++i) {
            const int x = src[i];
            const int a = (i >= bpp) ? cur[i - bpp] : 0;
            const int b = prev[i];
            const int c = (i >= bpp) ? prev[i - bpp] : 0;
            int v = 0;
            switch (ftype) {
                case 0: v = x; break;
                case 1: v = x + a; break;
                case 2: v = x + b; break;
                case 3: v = x + ((a + b) >> 1); break;
                case 4: {
                    const int p = a + b - c;
                    const int pa = std::abs(p - a);
                    const int pb = std::abs(p - b);
                    const int pc = std::abs(p - c);
                    const int pred = (pa <= pb && pa <= pc) ? a : ((pb <= pc) ? b : c);
                    v = x + pred;
                    break;
                }
                default:
                    set_err(err, "png predictor: bad filter type");
                    return false;
            }
            cur[i] = static_cast<uint8_t>(v & 0xff);
        }
        out.insert(out.end(), cur.begin(), cur.end());
        prev.swap(cur);
    }
    data.swap(out);
    return true;
}

bool pdf_decode_filters(const std::vector<std::string>& filters,
                        const std::vector<const PDFValue*>& parms,
                        std::vector<uint8_t>& data,
                        const PDFFilterLimits& limits,
                        std::string* stopped_at,
                        std::string* err) {
    for (std::size_t i = 0; i < filters.size(); ++i) {
        const std::string& f = filters[i];
        const PDFValue* p = (i < parms.size()) ? parms[i] : nullptr;
        const std::size_t in_len = data.size();
        std::vector<uint8_t> next;
        if (f == "FlateDecode" || f == "Fl") {
            if (!pdf_flate_decode(data.data(), data.size(), next, limits, err)) return false;
            data.swap(next);
        } else if (f == "LZWDecode" || f == "LZW") {
            const int early = (p && p->is_dict()) ? parm_int(p, "EarlyChange", 1) : 1;
            if (!pdf_lzw_decode(data.data(), data.size(), next, limits, early, err)) return false;
            data.swap(next);
        } else if (f == "ASCIIHexDecode" || f == "AHx") {
            if (!pdf_ascii_hex_decode(data.data(), data.size(), next, err)) return false;
            data.swap(next);
        } else if (f == "ASCII85Decode" || f == "A85") {
            if (!pdf_ascii85_decode(data.data(), data.size(), next, err)) return false;
            data.swap(next);
        } else if (f == "RunLengthDecode" || f == "RL") {
            if (!pdf_run_length_decode(data.data(), data.size(), next, limits, err)) return false;
            data.swap(next);
        } else if (f == "DCTDecode" || f == "DCT" || f == "CCITTFaxDecode" || f == "CCF" ||
                   f == "JPXDecode" || f == "JBIG2Decode" || f == "Crypt") {
            if (stopped_at) *stopped_at = f;
            return true;  // 留给图像/加密层：data 保持到目前为止的结果
        } else {
            set_err(err, "unsupported filter: " + f);
            return false;
        }
        if (f == "FlateDecode" || f == "Fl" || f == "LZWDecode" || f == "LZW") {
            if (!pdf_apply_predictor(p, data, err)) return false;
        }
        if (!ratio_ok(data.size(), in_len, limits)) {
            set_err(err, "filter output exceeds limit");
            return false;
        }
    }
    return true;
}

bool pdf_stream_raw_bytes(const PDFSource& src, const PDFValue& stream, std::vector<uint8_t>& raw, std::string* err,
                          std::size_t max_bytes) {
    raw.clear();
    if (!stream.is_stream()) {
        set_err(err, "not a stream");
        return false;
    }
    const uint64_t file_size = src.size();
    uint64_t len = stream.stream_length;
    if (stream.stream_len_unknown) {
        // 扫 endstream：从 stream_offset 起按块找。
        const std::size_t kChunk = 64u << 10;
        std::vector<uint8_t> buf;
        uint64_t pos = stream.stream_offset;
        uint64_t end = 0;
        bool found = false;
        std::string tail;
        while (pos < file_size) {
            const std::size_t n = static_cast<std::size_t>(std::min<uint64_t>(kChunk, file_size - pos));
            buf.resize(n);
            if (!src.read_at(pos, buf.data(), n)) {
                set_err(err, "stream scan read failed");
                return false;
            }
            std::string hay(tail);
            hay.append(reinterpret_cast<const char*>(buf.data()), n);
            const std::size_t hit = hay.find("endstream");
            if (hit != std::string::npos) {
                end = pos + hit - tail.size();
                found = true;
                break;
            }
            tail.assign(hay.end() - std::min<std::size_t>(hay.size(), 8), hay.end());
            pos += n;
        }
        if (!found) {
            set_err(err, "endstream not found");
            return false;
        }
        if (end > stream.stream_offset) {
            len = end - stream.stream_offset;
            // 去掉紧邻 endstream 的行尾（/Length 未知时的经验口径）
            while (len > 0) {
                std::vector<uint8_t> last(1);
                if (!src.read_at(stream.stream_offset + len - 1, last.data(), 1)) break;
                if (last[0] == '\n' || last[0] == '\r') --len; else break;
            }
        } else {
            len = 0;
        }
    }
    if (len > static_cast<uint64_t>(max_bytes)) {
        set_err(err, "stream too large");
        return false;
    }
    if (stream.stream_offset > file_size || len > file_size - stream.stream_offset) {
        set_err(err, "stream out of range");
        return false;
    }
    raw.resize(static_cast<std::size_t>(len));
    if (len > 0 && !src.read_at(stream.stream_offset, raw.data(), raw.size())) {
        set_err(err, "stream read failed");
        return false;
    }
    return true;
}

bool pdf_decode_stream_direct(const PDFSource& src, const PDFValue& stream,
                              const PDFFilterLimits& limits,
                              std::vector<uint8_t>& out, std::string* stopped_at, std::string* err) {
    std::vector<uint8_t> raw;
    if (!pdf_stream_raw_bytes(src, stream, raw, err, limits.max_out)) return false;
    std::vector<std::string> names;
    std::vector<const PDFValue*> parms;
    const PDFValue* fv = stream.find("Filter");
    const PDFValue* dp = stream.find("DecodeParms");
    if (fv) {
        if (fv->is_name()) {
            names.push_back(fv->s);
            parms.push_back(dp ? dp : nullptr);
        } else if (fv->is_array()) {
            for (std::size_t i = 0; i < fv->arr.size(); ++i) {
                if (fv->arr[i].is_name()) names.push_back(fv->arr[i].s);
                if (dp && dp->is_array() && i < dp->arr.size()) parms.push_back(&dp->arr[i]);
                else parms.push_back(nullptr);
            }
        } else {
            set_err(err, "bad /Filter");
            return false;
        }
    }
    if (names.empty()) {
        out.swap(raw);
        return true;
    }
    out.swap(raw);
    return pdf_decode_filters(names, parms, out, limits, stopped_at, err);
}

}  // namespace pdfdoc
