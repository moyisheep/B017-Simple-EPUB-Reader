#include "PDFImage.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#include <stb_image.h>

#include "DjvuCodec.h"
#include "PDFDocument.h"
#include "PDFResolver.h"

namespace pdfdoc {

namespace {

// 未设置上限（0）时退回默认值：不能用"0 = 无限制"，否则一张声明尺寸巨大的图像
// 会直接尝试分配 w*h*4 字节。
constexpr uint64_t kDefaultMaxImagePixels = 80ull * 1024 * 1024;

uint64_t image_pixel_cap(const PDFOptions& opt) {
    return opt.max_image_pixels > 0 ? static_cast<uint64_t>(opt.max_image_pixels)
                                    : kDefaultMaxImagePixels;
}

// 解析器适配：内联图像（BI）的字典/取值不经过 resolver（可能为 nullptr）。
struct Res {
    PDFResolver* r = nullptr;
    std::shared_ptr<const PDFValue> deref(const PDFValue* v) const {
        if (!v) return nullptr;
        if (r) return r->deref(v);
        return std::shared_ptr<const PDFValue>(v, [](const PDFValue*) {});
    }
};

int dict_int(const Res& res, const PDFValue& dict, const char* key, int def) {
    const PDFValue* v = dict.find(key);
    if (!v) return def;
    std::shared_ptr<const PDFValue> keep = res.deref(v);
    if (!keep || !keep->is_number()) return def;
    return static_cast<int>(keep->to_int());
}

std::string dict_name(const Res& res, const PDFValue& dict, const char* key) {
    const PDFValue* v = dict.find(key);
    if (!v) return std::string();
    std::shared_ptr<const PDFValue> keep = res.deref(v);
    if (!keep || !keep->is_name()) return std::string();
    return keep->s;
}

double pdf_opt(const PDFValue* arr, int idx, double def) {
    if (!arr || !arr->is_array() || idx >= static_cast<int>(arr->arr.size())) return def;
    const PDFValue& e = arr->arr[static_cast<size_t>(idx)];
    if (!e.is_number()) return def;
    return e.number();
}

// 解析颜色空间 → 分量数 + Indexed 调色板信息。
struct ColorSpaceInfo {
    int components = 1;   // 灰度 1 / RGB 3 / CMYK 4
    bool indexed = false;
    int hival = 0;
    std::vector<uint8_t> lookup;  // 调色板原始样本
    std::string base;             // Indexed 的基础空间名（灰度/RGB/CMYK）
    int base_components = 3;
};

bool parse_colorspace(const Res& res, const PDFValue* cs, ColorSpaceInfo& info) {
    if (!cs) {
        info.components = 1;
        return true;
    }
    std::shared_ptr<const PDFValue> keep = res.deref(cs);
    if (!keep) return false;
    const PDFValue* v = keep.get();
    if (v->is_name()) {
        const std::string& n = v->s;
        if (n == "DeviceGray" || n == "G") { info.components = 1; return true; }
        if (n == "DeviceRGB" || n == "RGB") { info.components = 3; return true; }
        if (n == "DeviceCMYK" || n == "CMYK") { info.components = 4; return true; }
        return true;  // 未知：按灰度处理，不崩
    }
    if (v->is_array() && !v->arr.empty()) {
        const PDFValue& head = v->arr[0];
        if (!head.is_name()) return false;
        const std::string& n = head.s;
        if (n == "Indexed" || n == "I") {
            info.indexed = true;
            info.components = 1;
            info.base_components = 3;
            if (v->arr.size() >= 2) {
                std::shared_ptr<const PDFValue> base = res.deref(&v->arr[1]);
                if (base && base->is_name()) {
                    if (base->s == "DeviceGray") info.base_components = 1;
                    else if (base->s == "DeviceCMYK") info.base_components = 4;
                    else info.base_components = 3;
                }
            }
            if (v->arr.size() >= 3) info.hival = static_cast<int>(v->arr[2].to_int());
            if (v->arr.size() >= 4) {
                std::shared_ptr<const PDFValue> lut = res.deref(&v->arr[3]);
                if (lut && lut->is_string()) info.lookup.assign(lut->s.begin(), lut->s.end());
            }
            return true;
        }
        if (n == "ICCBased") {
            if (v->arr.size() >= 2) {
                std::shared_ptr<const PDFValue> st = res.deref(&v->arr[1]);
                if (st && st->is_stream()) {
                    const int nn = dict_int(res, *st, "N", 3);
                    info.components = nn == 1 ? 1 : (nn == 4 ? 4 : 3);
                    return true;
                }
            }
            info.components = 3;
            return true;
        }
        if (n == "CalRGB" || n == "Lab") { info.components = 3; return true; }
        if (n == "CalGray") { info.components = 1; return true; }
        if (n == "DeviceN" && v->arr.size() >= 2 && v->arr[1].is_array()) {
            const std::size_t nc = v->arr[1].arr.size();
            info.components = static_cast<int>(nc > 32 ? 32 : nc);
            return true;
        }
        return true;
    }
    return false;
}

void cmyk_to_rgb(float c, float m, float y, float k, uint8_t& r, uint8_t& g, uint8_t& b) {
    const float rr = (1.f - c) * (1.f - k);
    const float gg = (1.f - m) * (1.f - k);
    const float bb = (1.f - y) * (1.f - k);
    r = static_cast<uint8_t>(std::clamp(rr, 0.f, 1.f) * 255.f + 0.5f);
    g = static_cast<uint8_t>(std::clamp(gg, 0.f, 1.f) * 255.f + 0.5f);
    b = static_cast<uint8_t>(std::clamp(bb, 0.f, 1.f) * 255.f + 0.5f);
}

// 未压缩 / Flate 解出的原始样本 → RGBA。
bool samples_to_rgba(const std::vector<uint8_t>& data, int w, int h, int bpc, int ncomp,
                     const ColorSpaceInfo& cs, const std::vector<double>& decode, bool invert,
                     std::vector<uint8_t>& out) {
    if (w <= 0 || h <= 0 || bpc <= 0 || bpc > 16 || ncomp <= 0 || ncomp > 32) return false;
    // 位宽用 size_t 计算：ncomp 来自文件的 /DeviceN，int 乘法原会溢出（UB）。
    const std::size_t row_bits = static_cast<std::size_t>(w) * static_cast<std::size_t>(ncomp) *
                                 static_cast<std::size_t>(bpc);
    const std::size_t row_bytes = (row_bits + 7) / 8;
    if (row_bytes == 0 || row_bytes > data.size() ||
        static_cast<std::size_t>(h) > data.size() / row_bytes)
        return false;
    if (data.size() < row_bytes * static_cast<std::size_t>(h)) return false;
    const double sample_max = static_cast<double>((1 << bpc) - 1);
    out.assign(static_cast<size_t>(w) * h * 4, 255);
    std::vector<double> comp(static_cast<size_t>(ncomp), 0.0);
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = data.data() + static_cast<size_t>(y) * row_bytes;
        for (int x = 0; x < w; ++x) {
            for (int c = 0; c < ncomp; ++c) {
                const std::size_t bitpos =
                    (static_cast<std::size_t>(x) * static_cast<std::size_t>(ncomp) +
                     static_cast<std::size_t>(c)) *
                    static_cast<std::size_t>(bpc);
                double val = 0.0;
                if (bpc == 8) {
                    val = row[bitpos >> 3];
                } else if (bpc == 16) {
                    const std::size_t bi = bitpos >> 3;
                    val = static_cast<double>((row[bi] << 8) | row[bi + 1]);
                } else {
                    const std::size_t bi = bitpos >> 3;
                    const int shift = 8 - bpc - static_cast<int>(bitpos & 7);
                    const int msk = (1 << bpc) - 1;
                    val = (row[bi] >> shift) & msk;
                }
                double norm = sample_max > 0 ? val / sample_max : 0.0;
                if (static_cast<int>(decode.size()) >= 2 * ncomp) {
                    const double dmin = decode[static_cast<size_t>(c) * 2];
                    const double dmax = decode[static_cast<size_t>(c) * 2 + 1];
                    norm = dmin + (dmax - dmin) * norm;
                }
                comp[static_cast<size_t>(c)] = std::clamp(norm, 0.0, 1.0);
            }
            uint8_t r = 0, g = 0, b = 0;
            if (cs.indexed) {
                const int idx = std::clamp(static_cast<int>(comp[0] * (cs.hival + 1)), 0, cs.hival);
                const int bc = cs.base_components;
                const size_t off = static_cast<size_t>(idx) * static_cast<size_t>(bc);
                auto pal = [&](int k) -> float {
                    const size_t p = off + static_cast<size_t>(k);
                    return p < cs.lookup.size() ? cs.lookup[p] / 255.f : 0.f;
                };
                if (bc == 1) {
                    const uint8_t v = static_cast<uint8_t>(pal(0) * 255.f + 0.5f);
                    r = g = b = v;
                } else if (bc == 4) {
                    cmyk_to_rgb(pal(0), pal(1), pal(2), pal(3), r, g, b);
                } else {
                    r = static_cast<uint8_t>(pal(0) * 255.f + 0.5f);
                    g = static_cast<uint8_t>(pal(1) * 255.f + 0.5f);
                    b = static_cast<uint8_t>(pal(2) * 255.f + 0.5f);
                }
            } else if (ncomp >= 4) {
                cmyk_to_rgb(static_cast<float>(comp[0]), static_cast<float>(comp[1]),
                            static_cast<float>(comp[2]), static_cast<float>(comp[3]), r, g, b);
            } else if (ncomp >= 3) {
                r = static_cast<uint8_t>(comp[0] * 255.f + 0.5f);
                g = static_cast<uint8_t>(comp[1] * 255.f + 0.5f);
                b = static_cast<uint8_t>(comp[2] * 255.f + 0.5f);
            } else {
                const uint8_t v = static_cast<uint8_t>(comp[0] * 255.f + 0.5f);
                r = g = b = v;
            }
            if (invert) {
                r = static_cast<uint8_t>(255 - r);
                g = static_cast<uint8_t>(255 - g);
                b = static_cast<uint8_t>(255 - b);
            }
            const size_t di = (static_cast<size_t>(y) * w + x) * 4;
            out[di + 0] = r;
            out[di + 1] = g;
            out[di + 2] = b;
            out[di + 3] = 255;
        }
    }
    return true;
}

bool decode_image_rec(const Res& res, const PDFValue& stream, const PDFOptions& opt,
                      PDFImageData& out, std::string* err, int depth);

bool decode_image_core(const Res& res, const PDFValue& stream, std::vector<uint8_t>& data,
                       const std::string& stopped, const PDFOptions& opt, PDFImageData& out,
                       std::string* err, int depth) {
    const int w = dict_int(res, stream, "Width", 0);
    const int h = dict_int(res, stream, "Height", 0);
    if (w <= 0 || h <= 0 || w > 65536 || h > 65536) {
        if (err) *err = "bad image dimensions";
        return false;
    }
    const uint64_t pixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    if (pixels > image_pixel_cap(opt)) {
        if (err) *err = "image too large";
        return false;
    }
    const bool is_mask = stream.has("ImageMask") && stream.find("ImageMask")->is_bool() &&
                         stream.find("ImageMask")->b;
    const int bpc = is_mask ? 1 : dict_int(res, stream, "BitsPerComponent", 8);

    ColorSpaceInfo cs;
    if (!is_mask) {
        const PDFValue* csval = stream.find("ColorSpace");
        if (!parse_colorspace(res, csval, cs)) {
            if (err) *err = "bad colorspace";
            return false;
        }
    } else {
        cs.components = 1;
    }

    std::vector<double> decode;
    const PDFValue* decval = stream.find("Decode");
    if (decval) {
        std::shared_ptr<const PDFValue> dk = res.deref(decval);
        if (dk && dk->is_array()) {
            for (const PDFValue& e : dk->arr)
                if (e.is_number()) decode.push_back(e.number());
        }
    }
    bool decode_invert = false;
    if (!decode.empty() && decode.size() >= 2) decode_invert = decode[0] > decode[1];

    if (!stopped.empty()) {
        if (stopped == "DCTDecode") {
            int iw = 0, ih = 0, ic = 0;
            stbi_uc* pix = stbi_load_from_memory(data.data(), static_cast<int>(data.size()), &iw, &ih,
                                                 &ic, 4);
            if (!pix) {
                if (err) *err = "dct decode failed";
                return false;
            }
            if (static_cast<uint64_t>(iw) * static_cast<uint64_t>(ih) > image_pixel_cap(opt)) {
                stbi_image_free(pix);
                if (err) *err = "image too large";
                return false;
            }
            out.width = iw;
            out.height = ih;
            out.rgba.assign(pix, pix + static_cast<size_t>(iw) * ih * 4);
            stbi_image_free(pix);
            if (decode_invert) {
                for (size_t i = 0; i < out.rgba.size(); i += 4) {
                    out.rgba[i + 0] = static_cast<uint8_t>(255 - out.rgba[i + 0]);
                    out.rgba[i + 1] = static_cast<uint8_t>(255 - out.rgba[i + 1]);
                    out.rgba[i + 2] = static_cast<uint8_t>(255 - out.rgba[i + 2]);
                }
            }
            return true;
        }
        if (stopped == "CCITTFaxDecode") {
            int mw = 0, mh = 0;
            std::vector<uint8_t> mask;
            try {
                djc::mmr_decode(data.data(), data.size(), mw, mh, mask);
            } catch (...) {
                if (err) *err = "ccitt decode failed";
                return false;
            }
            if (mw <= 0 || mh <= 0 || mask.size() < static_cast<size_t>(mw) * mh) {
                if (err) *err = "ccitt decode failed";
                return false;
            }
            out.width = mw;
            out.height = mh;
            out.is_mask = true;
            out.rgba.assign(static_cast<size_t>(mw) * mh * 4, 255);
            // mmr_decode 行 0 = 底行 → 翻转成顶行为 0。
            for (int y = 0; y < mh; ++y) {
                const int src_row = mh - 1 - y;
                for (int x = 0; x < mw; ++x) {
                    const bool bit = mask[static_cast<size_t>(src_row) * mw + x] != 0;
                    const uint8_t v = bit ? 0 : 255;
                    const size_t di = (static_cast<size_t>(y) * mw + x) * 4;
                    out.rgba[di + 0] = v;
                    out.rgba[di + 1] = v;
                    out.rgba[di + 2] = v;
                    out.rgba[di + 3] = 255;
                }
            }
            return true;
        }
        if (err) *err = "unsupported:" + stopped;
        return false;
    }

    if (is_mask) {
        std::vector<uint8_t> rgba;
        const std::vector<double> dec = decode.empty() ? std::vector<double>{0.0, 1.0} : decode;
        if (!samples_to_rgba(data, w, h, 1, 1, cs, dec, false, rgba)) {
            if (err) *err = "mask samples too short";
            return false;
        }
        out.width = w;
        out.height = h;
        out.is_mask = true;
        out.rgba = std::move(rgba);
        return true;
    }

    const int ncomp = cs.indexed ? 1 : cs.components;
    std::vector<uint8_t> rgba;
    if (!samples_to_rgba(data, w, h, bpc, ncomp, cs, decode, false, rgba)) {
        if (err) *err = "samples too short";
        return false;
    }
    out.width = w;
    out.height = h;
    out.rgba = std::move(rgba);

    // /SMask：灰度 alpha 乘到 alpha（近似，不重解颜色）。
    const PDFValue* smval = stream.find("SMask");
    if (smval && res.r) {
        std::shared_ptr<const PDFValue> smk = res.deref(smval);
        if (smk && smk->is_stream()) {
            PDFImageData alpha;
            std::string aerr;
            // 深度上限：/SMask 自引用或循环引用时不再递归（原实现可栈溢出）。
            if (decode_image_rec(res, *smk, opt, alpha, &aerr, depth + 1) &&
                alpha.width == out.width && alpha.height == out.height) {
                for (size_t i = 0; i < out.rgba.size(); i += 4) out.rgba[i + 3] = alpha.rgba[i];
            }
        }
    }
    return true;
}

bool decode_image_rec(const Res& res, const PDFValue& stream, const PDFOptions& opt,
                      PDFImageData& out, std::string* err, int depth) {
    out = PDFImageData{};
    if (depth > 4) {
        if (err) *err = "smask nesting too deep";
        return false;
    }
    if (!stream.is_stream() || !res.r) {
        if (err) *err = "not a stream";
        return false;
    }
    std::vector<uint8_t> data;
    std::string stopped, derr;
    if (!res.r->decode_stream(stream, data, &stopped, &derr)) {
        if (err) *err = derr.empty() ? std::string("stream decode failed") : derr;
        return false;
    }
    return decode_image_core(res, stream, data, stopped, opt, out, err, depth);
}

}  // namespace

bool pdf_decode_image(PDFResolver& resolver, const PDFValue& stream, const PDFOptions& opt,
                      PDFImageData& out, std::string* err) {
    Res res;
    res.r = &resolver;
    return decode_image_rec(res, stream, opt, out, err, 0);
}

bool pdf_decode_image_mem(const PDFValue& dict, const std::vector<uint8_t>& raw,
                          const PDFOptions& opt, PDFImageData& out, std::string* err) {
    out = PDFImageData{};
    std::vector<std::string> names;
    std::vector<const PDFValue*> parms;
    const PDFValue* fv = dict.find("Filter");
    const PDFValue* dp = dict.find("DecodeParms");
    if (fv) {
        if (fv->is_name()) {
            names.push_back(fv->s);
            parms.push_back(dp);
        } else if (fv->is_array()) {
            for (std::size_t i = 0; i < fv->arr.size(); ++i) {
                const PDFValue& el = fv->arr[i];
                if (el.is_name()) names.push_back(el.s);
                parms.push_back(dp && dp->is_array() && i < dp->arr.size() ? &dp->arr[i] : nullptr);
            }
        }
    }
    std::vector<uint8_t> data = raw;
    std::string stopped, derr;
    if (!names.empty()) {
        PDFFilterLimits lim;
        lim.max_out = opt.max_stream_bytes;
        lim.max_ratio = opt.max_stream_ratio;
        if (!pdf_decode_filters(names, parms, data, lim, &stopped, &derr)) {
            if (err) *err = derr.empty() ? std::string("inline image filter failed") : derr;
            return false;
        }
    }

    Res res;
    return decode_image_core(res, dict, data, stopped, opt, out, err, 0);
}

}  // namespace pdfdoc
