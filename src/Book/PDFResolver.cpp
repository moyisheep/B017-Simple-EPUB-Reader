#include "PDFResolver.h"

#include <algorithm>

#include "PDFLexer.h"
#include "PDFObjectStream.h"
#include "PDFSecurityHandler.h"

namespace pdfdoc {

namespace {

std::size_t value_bytes(const PDFValue& v) {
    std::size_t n = sizeof(PDFValue) + v.s.size();
    for (const PDFValue& e : v.arr) n += value_bytes(e);
    for (const auto& kv : v.dict) n += kv.first.size() + value_bytes(kv.second);
    return n;
}

void set_err(std::string* err, const std::string& s) {
    if (err) *err = s;
}

void decrypt_strings(PDFValue& v, int objnum, int gen, const PDFSecurityHandler& sec) {
    if (v.is_string()) {
        sec.decrypt_string(objnum, gen, v.s);
        return;
    }
    for (PDFValue& e : v.arr) decrypt_strings(e, objnum, gen, sec);
    for (auto& kv : v.dict) decrypt_strings(kv.second, objnum, gen, sec);
}

}  // namespace

PDFResolver::PDFResolver(std::shared_ptr<const PDFSource> src, PDFXref xref, std::size_t cache_bytes)
    : src_(std::move(src)), xref_(std::move(xref)), cache_(cache_bytes, true) {}

std::shared_ptr<const PDFValue> PDFResolver::deref(const PDFValue* v) {
    if (!v) return nullptr;
    if (!v->is_ref()) {
        // 非 Ref：返回一个不拥有入参的别名 shared_ptr，生命周期由调用方保证。
        return std::shared_ptr<const PDFValue>(v, [](const PDFValue*) {});
    }
    return get(static_cast<int>(v->i));
}

bool PDFResolver::read_range(uint64_t off, std::size_t len, std::vector<uint8_t>& out) {
    out.resize(len);
    const bool ok = len == 0 || src_->read_at(off, out.data(), len);
    {
        std::lock_guard<std::mutex> lock(mtx_);
        ++stats_.reads;
        stats_.read_bytes += len;
    }
    return ok;
}

PDFResolver::Stats PDFResolver::stats() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return stats_;
}

std::shared_ptr<const PDFValue> PDFResolver::parse_at(uint64_t offset) {
    const uint64_t file_size = src_->size();
    if (offset >= file_size) return nullptr;
    std::size_t window = 512;
    std::vector<uint8_t> buf;
    for (;;) {
        const std::size_t want = static_cast<std::size_t>(std::min<uint64_t>(window, file_size - offset));
        buf.resize(want);
        if (want > 0 && !src_->read_at(offset, buf.data(), want)) return nullptr;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            ++stats_.reads;
            stats_.read_bytes += want;
        }
        PDFLexer lex(buf.data(), want, 0, offset);
        PDFValue v;
        int num = 0, gen = 0;
        if (lex.parse_indirect(v, &num, &gen)) {
            {
                std::lock_guard<std::mutex> lock(mtx_);
                ++stats_.objects_parsed;
            }
            v.obj_num = num;
            v.obj_gen = gen;
            if (sec_ && num > 0 && num != encrypt_objnum_) decrypt_strings(v, num, gen, *sec_);
            return std::make_shared<const PDFValue>(std::move(v));
        }
        if (!lex.truncated()) return nullptr;
        if (want < window || window >= (1u << 20)) return nullptr;
        window *= 2;
    }
}

bool PDFResolver::load_objstm(int container, std::shared_ptr<const std::vector<uint8_t>>& data,
                              std::shared_ptr<const PDFObjectStream>& table, int& first) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (last_objstm_num_ == container && last_objstm_data_ && last_objstm_table_) {
            data = last_objstm_data_;
            table = last_objstm_table_;
            first = last_objstm_first_;
            return true;
        }
    }
    auto sp = get(container);
    if (!sp || !sp->is_stream()) return false;
    const PDFValue* nv = sp->find("N");
    const PDFValue* fv = sp->find("First");
    if (!nv || !nv->is_int() || !fv || !fv->is_int()) return false;
    std::vector<uint8_t> decoded;
    std::string stopped, err;
    if (!decode_stream(*sp, decoded, &stopped, &err)) return false;
    if (!stopped.empty()) return false;
    auto shared = std::make_shared<const std::vector<uint8_t>>(std::move(decoded));
    const int first_i = static_cast<int>(fv->i);
    // 对象流表只解析一次并随解码数据一起缓存（原先每个成员都要重解析整张表）。
    auto tbl = std::make_shared<PDFObjectStream>();
    if (!tbl->parse(*shared, static_cast<int>(nv->i), first_i, &err)) return false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        last_objstm_num_ = container;
        last_objstm_data_ = shared;
        last_objstm_table_ = tbl;
        last_objstm_first_ = first_i;
    }
    data = shared;
    table = tbl;
    first = first_i;
    return true;
}

std::shared_ptr<const PDFValue> PDFResolver::parse_objstm_member(int container, int index) {
    std::shared_ptr<const std::vector<uint8_t>> data;
    std::shared_ptr<const PDFObjectStream> table;
    int first = 0;
    if (!load_objstm(container, data, table, first)) return nullptr;
    int objnum = 0;
    uint64_t rel = 0;
    if (!table || !table->at(index, objnum, rel)) return nullptr;
    const std::size_t pos = static_cast<std::size_t>(first) + static_cast<std::size_t>(rel);
    if (pos >= data->size()) return nullptr;
    PDFLexer lex(data->data(), data->size(), pos, 0);
    PDFValue v;
    if (!lex.parse_value(v, 0)) return nullptr;
    v.obj_num = objnum;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        ++stats_.objects_parsed;
    }
    return std::make_shared<const PDFValue>(std::move(v));
}

std::shared_ptr<const PDFValue> PDFResolver::get(int objnum) {
    if (objnum <= 0) return nullptr;
    std::shared_ptr<const PDFValue> hit;
    if (cache_.get(objnum, hit)) return hit;
    const PDFXrefEntry* e = xref_.find(objnum);
    if (!e) return nullptr;
    std::shared_ptr<const PDFValue> v;
    switch (e->kind) {
        case PDFXrefEntry::Kind::Offset:
            v = parse_at(e->offset);
            break;
        case PDFXrefEntry::Kind::InObjStm:
            v = parse_objstm_member(e->container, e->index);
            break;
        case PDFXrefEntry::Kind::Free:
        default:
            return nullptr;
    }
    if (v) cache_.put(objnum, v, value_bytes(*v));
    return v;
}

bool PDFResolver::decode_stream(const PDFValue& stream_in, std::vector<uint8_t>& out,
                                std::string* stopped_at, std::string* err) {
    if (!stream_in.is_stream()) {
        set_err(err, "not a stream");
        return false;
    }
    PDFValue s = stream_in;
    if (s.stream_len_unknown) {
        const PDFValue* lv = s.find("Length");
        if (lv && lv->is_ref()) {
            auto sp = get(static_cast<int>(lv->i));
            if (sp && sp->is_int() && sp->i >= 0) {
                s.stream_length = static_cast<uint64_t>(sp->i);
                s.stream_len_unknown = false;
            }
        }
    }
    std::vector<uint8_t> raw;
    if (!pdf_stream_raw_bytes(*src_, s, raw, err, limits_.max_out)) return false;
    bool skip_decrypt = stream_in.obj_num <= 0 || stream_in.obj_num == encrypt_objnum_;
    if (sec_ && !skip_decrypt && !sec_->encrypt_metadata() && s.name_of("Type") == "Metadata") {
        skip_decrypt = true;  // EncryptMetadata=false：元数据流不加密
    }
    if (sec_ && !skip_decrypt) {
        if (!sec_->decrypt_stream(stream_in.obj_num, stream_in.obj_gen, raw)) {
            set_err(err, "stream decryption failed");
            return false;
        }
    }

    std::vector<std::shared_ptr<const PDFValue>> keep;
    auto resolve = [&](const PDFValue* v) -> const PDFValue* {
        if (!v) return nullptr;
        if (v->is_ref()) {
            auto sp = get(static_cast<int>(v->i));
            keep.push_back(sp);
            return sp.get();
        }
        return v;
    };

    std::vector<std::string> names;
    std::vector<const PDFValue*> parms;
    const PDFValue* fv = resolve(s.find("Filter"));
    const PDFValue* dp = resolve(s.find("DecodeParms"));
    if (fv) {
        if (fv->is_name()) {
            names.push_back(fv->s);
            parms.push_back(dp);
        } else if (fv->is_array()) {
            for (std::size_t i = 0; i < fv->arr.size(); ++i) {
                const PDFValue* el = resolve(&fv->arr[i]);
                if (el && el->is_name()) names.push_back(el->s);
                if (dp && dp->is_array() && i < dp->arr.size()) {
                    parms.push_back(resolve(&dp->arr[i]));
                } else {
                    parms.push_back(nullptr);
                }
            }
        }
    }
    out.swap(raw);
    if (!names.empty()) {
        if (!pdf_decode_filters(names, parms, out, limits_, stopped_at, err)) return false;
    }
    {
        std::lock_guard<std::mutex> lock(mtx_);
        ++stats_.streams_decoded;
    }
    return true;
}

}  // namespace pdfdoc
