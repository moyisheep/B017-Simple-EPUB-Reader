#include "PDFSecurityHandler.h"

#include <algorithm>
#include <cstring>

#include "PDFCrypt.h"

namespace pdfdoc {

namespace {

const uint8_t kPad[32] = {0x28, 0xBF, 0x4E, 0x5E, 0x4E, 0x75, 0x8A, 0x41, 0x64, 0x00, 0x4E,
                          0x56, 0xFF, 0xFA, 0x01, 0x08, 0x2E, 0x2E, 0x00, 0xB6, 0xD0, 0x68,
                          0x3E, 0x80, 0x2F, 0x0C, 0xA9, 0xFE, 0x64, 0x53, 0x69, 0x7A};

std::vector<uint8_t> pad_password(const std::string& pw) {
    std::vector<uint8_t> out(pw.begin(), pw.end());
    if (out.size() > 32) out.resize(32);
    out.insert(out.end(), kPad, kPad + (32 - out.size()));
    return out;
}

const PDFValue* dict_get(const PDFValue& d, const char* key) { return d.find(key); }

int int_of(const PDFValue& d, const char* key, int def) {
    const PDFValue* v = dict_get(d, key);
    if (!v || !v->is_number()) return def;
    return static_cast<int>(v->to_int());
}

bool bool_of(const PDFValue& d, const char* key, bool def) {
    const PDFValue* v = dict_get(d, key);
    if (!v || !v->is_bool()) return def;
    return v->b;
}

std::string str_of(const PDFValue& d, const char* key) {
    const PDFValue* v = dict_get(d, key);
    if (!v || !v->is_string()) return std::string();
    return v->s;
}

std::string name_of(const PDFValue& d, const char* key) {
    const PDFValue* v = dict_get(d, key);
    if (!v || !v->is_name()) return std::string();
    return v->s;
}

const PDFValue* find_str_filter(const PDFValue& cf, const std::string& name) {
    if (name.empty() || name == "Identity") return nullptr;
    if (!cf.is_dict()) return nullptr;
    const PDFValue* f = cf.find(name);
    if (!f || !f->is_dict()) return nullptr;
    return f;
}

}  // namespace

PDFSecurityHandler::~PDFSecurityHandler() {
    if (!key_.empty()) pdf_secure_zero(key_.data(), key_.size());
}

bool PDFSecurityHandler::init(const PDFValue& enc, const std::string& file_id,
                              const std::string& password) {
    ready_ = false;
    password_required_ = false;
    error_.clear();
    key_.clear();
    if (!enc.is_dict()) {
        error_ = "encrypt dict is not a dictionary";
        return false;
    }
    v_ = int_of(enc, "V", 0);
    r_ = int_of(enc, "R", 2);
    p_ = int_of(enc, "P", 0);
    encrypt_metadata_ = bool_of(enc, "EncryptMetadata", true);
    o_ = str_of(enc, "O");
    u_ = str_of(enc, "U");
    file_id_ = file_id;
    if (r_ >= 5) return init_aes256(enc, password);
    return init_legacy(enc, file_id, password);
}

bool PDFSecurityHandler::init_legacy(const PDFValue& enc, const std::string& file_id,
                                     const std::string& password) {
    int len_bits = 40;
    if (r_ >= 3) {
        len_bits = int_of(enc, "Length", 128);
        if (len_bits < 40 || len_bits > 128) len_bits = 128;
        len_bits = (len_bits / 8) * 8;
    }
    key_len_ = static_cast<std::size_t>(len_bits / 8);
    if (key_len_ < 5) key_len_ = 5;

    if (v_ < 4) {
        str_method_ = stm_method_ = Method::RC4;
    } else {
        const PDFValue* cf = enc.find("CF");
        const PDFValue empty_dict = PDFValue::make_dict();
        const PDFValue& cf_dict = (cf && cf->is_dict()) ? *cf : empty_dict;
        auto lookup = [&](const std::string& fname) -> Method {
            if (v_ < 4) return Method::RC4;
            const PDFValue* f = find_str_filter(cf_dict, fname);
            if (!f) return fname.empty() ? Method::RC4 : Method::None;
            const std::string cfm = name_of(*f, "CFM");
            if (cfm == "AESV2") return Method::AESV2;
            if (cfm == "V2") return Method::RC4;
            if (cfm == "None") return Method::None;
            return Method::RC4;
        };
        const std::string stmf = name_of(enc, "StmF");
        const std::string strf = name_of(enc, "StrF");
        stm_method_ = lookup(stmf);
        str_method_ = lookup(strf);
    }

    if (o_.size() < 32 || u_.size() < 16) {
        error_ = "bad /O or /U in encrypt dict";
        return false;
    }
    if (check_user_password(password, o_, u_, file_id)) {
        ready_ = true;
        return true;
    }
    // 用户口令不中：把传入口令当 owner 口令再试一次（空口令时也试）
    if (derive_user_from_owner(password, o_, u_)) {
        ready_ = true;
        return true;
    }
    password_required_ = true;
    error_ = "password required";
    return false;
}

void PDFSecurityHandler::compute_legacy_key(const std::vector<uint8_t>& padded_pw, const std::string& o_enc,
                                            const std::string& file_id) {
    std::vector<uint8_t> buf;
    buf.reserve(32 + 32 + 4 + file_id.size() + 4);
    buf.insert(buf.end(), padded_pw.begin(), padded_pw.end());
    buf.insert(buf.end(), o_enc.begin(), o_enc.end());
    const uint32_t p = static_cast<uint32_t>(p_);
    for (int i = 0; i < 4; ++i) buf.push_back(static_cast<uint8_t>((p >> (8 * i)) & 0xFF));
    buf.insert(buf.end(), file_id.begin(), file_id.end());
    if (r_ >= 4 && !encrypt_metadata_) {
        buf.push_back(0xFF);
        buf.push_back(0xFF);
        buf.push_back(0xFF);
        buf.push_back(0xFF);
    }
    uint8_t d[16];
    pdf_md5(buf.data(), buf.size(), d);
    if (r_ >= 3) {
        for (int i = 0; i < 50; ++i) pdf_md5(d, key_len_, d);
    }
    key_.assign(d, d + key_len_);
    pdf_secure_zero(buf.data(), buf.size());
    pdf_secure_zero(d, sizeof(d));
}

bool PDFSecurityHandler::user_key_matches(const std::string& u_enc) const {
    if (key_.empty()) return false;
    if (r_ == 2) {
        uint8_t calc[32];
        pdf_rc4(key_.data(), key_.size(), kPad, 32, calc);
        return u_enc.size() >= 32 && std::memcmp(calc, u_enc.data(), 32) == 0;
    }
    uint8_t in[32 + 64];
    std::size_t n = 32;
    std::memcpy(in, kPad, 32);
    const std::size_t idn = std::min<std::size_t>(file_id_.size(), 60);
    std::memcpy(in + 32, file_id_.data(), idn);
    n += idn;
    uint8_t d[16];
    pdf_md5(in, n, d);
    for (int i = 0; i < 20; ++i) {
        std::vector<uint8_t> k = key_;
        for (auto& b : k) b ^= static_cast<uint8_t>(i);
        pdf_rc4(k.data(), k.size(), d, 16, d);
    }
    return u_enc.size() >= 16 && std::memcmp(d, u_enc.data(), 16) == 0;
}

bool PDFSecurityHandler::check_user_password(const std::string& password, const std::string& o_enc,
                                             const std::string& u_enc, const std::string& file_id) {
    std::vector<uint8_t> padded = pad_password(password);
    compute_legacy_key(padded, o_enc, file_id);
    pdf_secure_zero(padded.data(), padded.size());
    return user_key_matches(u_enc);
}

bool PDFSecurityHandler::derive_user_from_owner(const std::string& owner_pw, const std::string& o_enc,
                                                const std::string& u_enc) {
    std::vector<uint8_t> padded = pad_password(owner_pw);
    uint8_t d[16];
    pdf_md5(padded.data(), padded.size(), d);
    if (r_ >= 3) {
        for (int i = 0; i < 50; ++i) pdf_md5(d, key_len_, d);
    }
    std::vector<uint8_t> key(d, d + key_len_);
    std::vector<uint8_t> x(o_enc.begin(), o_enc.end());
    if (r_ == 2) {
        pdf_rc4(key.data(), key.size(), x.data(), x.size(), x.data());
    } else {
        for (int i = 19; i >= 0; --i) {
            std::vector<uint8_t> k = key;
            for (auto& b : k) b ^= static_cast<uint8_t>(i);
            pdf_rc4(k.data(), k.size(), x.data(), x.size(), x.data());
        }
    }
    if (x.size() != 32) return false;
    compute_legacy_key(x, o_enc, file_id_);
    pdf_secure_zero(x.data(), x.size());
    pdf_secure_zero(padded.data(), padded.size());
    return user_key_matches(u_enc);
}

std::vector<uint8_t> PDFSecurityHandler::hash_r6(const std::string& password,
                                                 const std::vector<uint8_t>& salt,
                                                 const std::vector<uint8_t>& udata) {
    std::vector<uint8_t> k(32, 0);
    std::vector<uint8_t> input(password.begin(), password.end());
    input.insert(input.end(), salt.begin(), salt.end());
    input.insert(input.end(), udata.begin(), udata.end());
    pdf_sha256(input.data(), input.size(), k.data());

    std::vector<uint8_t> e;
    std::vector<uint8_t> k1;
    for (int round = 0;; ++round) {
        k1.clear();
        k1.reserve(64 * (password.size() + k.size() + udata.size()));
        for (int i = 0; i < 64; ++i) {
            k1.insert(k1.end(), password.begin(), password.end());
            k1.insert(k1.end(), k.begin(), k.end());
            k1.insert(k1.end(), udata.begin(), udata.end());
        }
        if (!pdf_aes_cbc_encrypt(k.data(), 16, k.data() + 16, k1.data(), k1.size(), false, e))
            return k;
        uint32_t sum = 0;
        for (int i = 0; i < 16; ++i) sum += e[static_cast<std::size_t>(i)];
        const int mod = static_cast<int>(sum % 3);
        uint8_t digest[64];
        if (mod == 0) {
            pdf_sha256(e.data(), e.size(), digest);
        } else if (mod == 1) {
            pdf_sha384(e.data(), e.size(), digest);
        } else {
            pdf_sha512(e.data(), e.size(), digest);
        }
        k.assign(digest, digest + 32);
        if (round + 1 >= 64 && static_cast<int>(e.back()) <= round + 1 - 32) break;
    }
    return k;
}

bool PDFSecurityHandler::init_aes256(const PDFValue& enc, const std::string& password) {
    key_len_ = 32;
    str_method_ = stm_method_ = Method::AESV3;
    const std::string u = str_of(enc, "U");
    const std::string o = str_of(enc, "O");
    if (u.size() < 48 || o.size() < 48) {
        error_ = "bad /U or /O";
        return false;
    }
    const std::string ue = str_of(enc, "UE");
    const std::string oe = str_of(enc, "OE");
    if (ue.size() < 32 || oe.size() < 32) {
        error_ = "missing /UE or /OE";
        return false;
    }
    auto hash_pw = [&](const std::string& pw, const std::vector<uint8_t>& salt,
                       const std::vector<uint8_t>& udata) -> std::vector<uint8_t> {
        if (r_ == 5) {
            std::vector<uint8_t> in(pw.begin(), pw.end());
            in.insert(in.end(), salt.begin(), salt.end());
            in.insert(in.end(), udata.begin(), udata.end());
            std::vector<uint8_t> d(32);
            pdf_sha256(in.data(), in.size(), d.data());
            return d;
        }
        return hash_r6(pw, salt, udata);
    };
    const std::vector<uint8_t> empty_udata;
    const std::vector<uint8_t> u48(u.begin(), u.begin() + 48);
    // 用户口令
    std::vector<uint8_t> vsalt(u.begin() + 32, u.begin() + 40);
    std::vector<uint8_t> h = hash_pw(password, vsalt, empty_udata);
    if (std::memcmp(h.data(), u.data(), 32) == 0) {
        std::vector<uint8_t> ksalt(u.begin() + 40, u.begin() + 48);
        std::vector<uint8_t> k = hash_pw(password, ksalt, empty_udata);
        const uint8_t iv[16] = {};
        std::vector<uint8_t> out;
        if (!pdf_aes_cbc_decrypt(k.data(), 32, iv, reinterpret_cast<const uint8_t*>(ue.data()), 32,
                                 out, false) || out.size() < 32) {
            error_ = "cannot decrypt /UE";
            return false;
        }
        key_.assign(out.begin(), out.begin() + 32);
        ready_ = true;
        return true;
    }
    // 拥有者口令
    std::vector<uint8_t> osalt(o.begin() + 32, o.begin() + 40);
    std::vector<uint8_t> ho = hash_pw(password, osalt, u48);
    if (std::memcmp(ho.data(), o.data(), 32) == 0) {
        std::vector<uint8_t> ksalt(o.begin() + 40, o.begin() + 48);
        std::vector<uint8_t> k = hash_pw(password, ksalt, u48);
        const uint8_t iv[16] = {};
        std::vector<uint8_t> out;
        if (!pdf_aes_cbc_decrypt(k.data(), 32, iv, reinterpret_cast<const uint8_t*>(oe.data()), 32,
                                 out, false) || out.size() < 32) {
            error_ = "cannot decrypt /OE";
            return false;
        }
        key_.assign(out.begin(), out.begin() + 32);
        ready_ = true;
        return true;
    }
    password_required_ = true;
    error_ = "password required";
    return false;
}

PDFSecurityHandler::Method PDFSecurityHandler::method_for(bool is_stream) const {
    return is_stream ? stm_method_ : str_method_;
}

std::vector<uint8_t> PDFSecurityHandler::object_key(int objnum, int gen, bool aes_salt) const {
    std::vector<uint8_t> buf = key_;
    buf.push_back(static_cast<uint8_t>(objnum & 0xFF));
    buf.push_back(static_cast<uint8_t>((objnum >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>((objnum >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>(gen & 0xFF));
    buf.push_back(static_cast<uint8_t>((gen >> 8) & 0xFF));
    if (aes_salt) {
        buf.push_back('s');
        buf.push_back('A');
        buf.push_back('l');
        buf.push_back('T');
    }
    uint8_t d[16];
    pdf_md5(buf.data(), buf.size(), d);
    const std::size_t n = std::min<std::size_t>(key_.size() + 5, 16);
    return std::vector<uint8_t>(d, d + n);
}

bool PDFSecurityHandler::decrypt_bytes(int objnum, int gen, bool is_stream,
                                       std::vector<uint8_t>& data) const {
    if (!ready_ || key_.empty()) return false;
    const Method m = method_for(is_stream);
    if (m == Method::None) return true;
    if (m == Method::AESV3) {
        if (data.size() < 32 || (data.size() % 16) != 0) return false;
        std::vector<uint8_t> out;
        if (!pdf_aes_cbc_decrypt(key_.data(), key_.size(), data.data(), data.data() + 16,
                                 data.size() - 16, out, true))
            return false;
        data.swap(out);
        return true;
    }
    std::vector<uint8_t> k = object_key(objnum, gen, m == Method::AESV2);
    if (m == Method::AESV2) {
        if (data.size() < 32 || (data.size() % 16) != 0) {
            pdf_secure_zero(k.data(), k.size());
            return false;
        }
        std::vector<uint8_t> out;
        if (!pdf_aes_cbc_decrypt(k.data(), k.size(), data.data(), data.data() + 16, data.size() - 16,
                                 out, true)) {
            pdf_secure_zero(k.data(), k.size());
            return false;
        }
        pdf_secure_zero(k.data(), k.size());
        data.swap(out);
        return true;
    }
    pdf_rc4(k.data(), k.size(), data.data(), data.size(), data.data());
    pdf_secure_zero(k.data(), k.size());
    return true;
}

bool PDFSecurityHandler::decrypt_string(int objnum, int gen, std::string& s) const {
    if (s.empty()) return true;
    std::vector<uint8_t> data(s.begin(), s.end());
    if (!decrypt_bytes(objnum, gen, false, data)) return false;
    s.assign(data.begin(), data.end());
    return true;
}

bool PDFSecurityHandler::decrypt_stream(int objnum, int gen, std::vector<uint8_t>& data) const {
    if (data.empty()) return true;
    return decrypt_bytes(objnum, gen, true, data);
}

}  // namespace pdfdoc
