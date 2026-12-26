#include "PDFDocument.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "PDFAnnot.h"
#include "PDFCache.h"
#include "PDFContent.h"
#include "PDFDisplayList.h"
#include "PDFFont.h"
#include "PDFFontFile.h"
#include "PDFImage.h"
#include "PDFMetadata.h"
#include "PDFOutline.h"
#include "PDFPages.h"
#include "PDFRaster.h"
#include "PDFResolver.h"
#include "PDFSecurityHandler.h"
#include "PDFText.h"
#include "PDFXref.h"

namespace pdfdoc {

namespace {

// 缓存条目的近似字节数（供 PDFCache 做上限淘汰）。
std::size_t display_list_bytes(const PDFDisplayList& dl) {
    std::size_t n = sizeof(PDFDisplayList) + dl.order.size() * sizeof(PDFDrawItem);
    n += dl.runs.size() * sizeof(PDFTextRun);
    for (const PDFTextRun& r : dl.runs) n += r.glyphs.size() * sizeof(PDFDisplayGlyph);
    n += dl.paths.size() * sizeof(PDFPathCommand);
    for (const PDFPathCommand& p : dl.paths) n += p.verbs.size() + p.pts.size() * sizeof(float);
    n += dl.images.size() * sizeof(PDFImageDraw);
    for (const PDFImageDraw& im : dl.images) n += im.inline_data.size();
    n += dl.shadings.size() * sizeof(PDFShadingDraw);
    for (const PDFShadingDraw& sh : dl.shadings) n += sh.ramp.size() * sizeof(PDFColor);
    n += dl.clips.size() * sizeof(PDFClipDraw);
    for (const PDFClipDraw& c : dl.clips) {
        n += c.paths.size() * sizeof(int) + c.even_odd.size() + c.widths.size() * sizeof(float);
    }
    return n;
}

std::size_t image_bytes(const PDFImageData& im) {
    return sizeof(PDFImageData) + im.rgba.size();
}

std::size_t text_lines_bytes(const std::vector<PDFTextLineInternal>& lines) {
    std::size_t n = lines.size() * sizeof(PDFTextLineInternal);
    for (const PDFTextLineInternal& l : lines) {
        n += l.text.size() + l.words.size() * sizeof(PDFTextSpan);
        for (const PDFTextSpan& w : l.words) n += w.text.size();
    }
    return n;
}

}  // namespace

struct PDFFontSlot {
  std::shared_ptr<PDFFont> font;
  std::shared_ptr<PDFFontFile> file;
};

struct PDFDocument::Impl {
  PDFOptions opt;
  std::shared_ptr<PDFSource> source;
  PDFXref xref;
  std::shared_ptr<PDFResolver> resolver;
  PDFPages pages;
  PDFMetadata meta;
  std::vector<PDFOutlineItem> outline_items;
  PDFStatus status = PDFStatus::Ok;
  int page_count = 0;
  std::string version;
  std::string error;
  bool encrypted = false;

  mutable std::atomic<uint64_t> content_interprets{0};
  mutable std::atomic<uint64_t> page_errors{0};
  mutable std::atomic<uint64_t> image_decodes{0};
  mutable std::atomic<uint64_t> unsupported_ops{0};
  mutable std::atomic<uint64_t> text_extracts{0};

  // 上限全部来自 PDFOptions（字节口径）；font_slots 按条数封顶（每条记 1 字节）。
  mutable PDFCache<int, std::shared_ptr<const PDFDisplayList>> dl_cache;
  mutable PDFCache<int, std::shared_ptr<PDFFontSlot>> font_slots;
  mutable PDFCache<int, std::shared_ptr<PDFImageData>> img_cache;
  mutable PDFCache<uint64_t, std::shared_ptr<PDFImageData>> inline_cache;
  mutable PDFCache<int, std::shared_ptr<const std::vector<PDFTextLineInternal>>> text_cache;

  explicit Impl(const PDFOptions& o)
      : opt(o),
        dl_cache(o.display_list_cache_bytes, true),
        font_slots(64, true),
        img_cache(o.image_cache_bytes, true),
        inline_cache(o.image_cache_bytes, true),
        text_cache(o.display_list_cache_bytes, true) {}

  std::shared_ptr<PDFFontSlot> get_font(int objnum) const;
  std::shared_ptr<PDFImageData> get_image(int objnum) const;
  std::shared_ptr<PDFImageData> get_inline_image(int page, int index, const PDFImageDraw& draw) const;
};

std::shared_ptr<PDFFontSlot> PDFDocument::Impl::get_font(int objnum) const {
    std::shared_ptr<PDFFontSlot> hit;
    if (font_slots.get(objnum, hit)) return hit;
    std::shared_ptr<PDFFontSlot> slot;
    auto dict = resolver ? resolver->get(objnum) : nullptr;
    if (dict && dict->is_dict()) {
        slot = std::make_shared<PDFFontSlot>();
        slot->font = std::make_shared<PDFFont>();
        if (slot->font->init(*resolver, objnum, dict)) {
            if (!slot->font->is_type3()) slot->file = PDFFontFile::load(*resolver, *slot->font);
        }
    }
    font_slots.put(objnum, slot, 1);
    return slot;
}

std::shared_ptr<PDFImageData> PDFDocument::Impl::get_image(int objnum) const {
    std::shared_ptr<PDFImageData> hit;
    if (img_cache.get(objnum, hit)) return hit;
    auto out = std::make_shared<PDFImageData>();
    auto st = resolver ? resolver->get(objnum) : nullptr;
    if (st && st->is_stream()) {
        std::string err;
        if (!pdf_decode_image(*resolver, *st, opt, *out, &err)) out->rgba.clear();
        image_decodes.fetch_add(1);
    }
    img_cache.put(objnum, out, image_bytes(*out));
    return out;
}

std::shared_ptr<PDFImageData> PDFDocument::Impl::get_inline_image(int page, int index,
                                                                  const PDFImageDraw& draw) const {
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(page)) << 32) |
                         static_cast<uint32_t>(index);
    std::shared_ptr<PDFImageData> hit;
    if (inline_cache.get(key, hit)) return hit;
    auto out = std::make_shared<PDFImageData>();
    std::string err;
    if (!pdf_decode_image_mem(draw.inline_dict, draw.inline_data, opt, *out, &err)) out->rgba.clear();
    image_decodes.fetch_add(1);
    inline_cache.put(key, out, image_bytes(*out));
    return out;
}

PDFDocument::PDFDocument(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
PDFDocument::~PDFDocument() = default;

namespace {

std::string read_pdf_version(const PDFSource& src) {
    uint8_t head[64] = {0};
    const std::size_t n = static_cast<std::size_t>(std::min<uint64_t>(sizeof(head), src.size()));
    if (n < 8 || !src.read_at(0, head, n)) return {};
    if (std::memcmp(head, "%PDF-", 5) != 0) return {};
    std::string v;
    for (std::size_t i = 5; i < n; ++i) {
        const char c = static_cast<char>(head[i]);
        if ((c >= '0' && c <= '9') || c == '.') v.push_back(c);
        else break;
    }
    return v;
}

}  // namespace

std::shared_ptr<PDFDocument> PDFDocument::open(std::shared_ptr<PDFSource> src,
                                               const PDFOptions& opt,
                                               std::string* error_detail) {
    auto impl = std::make_unique<Impl>(opt);
    impl->source = std::move(src);
    auto set_error = [&](PDFStatus st, const std::string& msg) -> std::shared_ptr<PDFDocument> {
        impl->status = st;
        impl->error = msg;
        if (error_detail) *error_detail = msg;
        return nullptr;
    };
    if (!impl->source || impl->source->size() < 8) {
        return set_error(PDFStatus::BadHeader, "empty source");
    }
    impl->version = read_pdf_version(*impl->source);
    if (impl->version.empty()) {
        return set_error(PDFStatus::BadHeader, "missing %PDF header");
    }
    std::string err;
    if (!impl->xref.load(*impl->source, &err)) {
        const bool header_err = err.find("header") != std::string::npos;
        return set_error(header_err ? PDFStatus::BadHeader : PDFStatus::BadXref, err);
    }
    impl->resolver = std::make_shared<PDFResolver>(impl->source, impl->xref, opt.object_cache_bytes);
    if (const PDFValue* encv = impl->xref.trailer("Encrypt")) {
        impl->encrypted = true;
        int enc_objnum = 0;
        std::shared_ptr<const PDFValue> enc_dict;
        if (encv->is_ref()) {
            enc_objnum = static_cast<int>(encv->i);
            enc_dict = impl->resolver->get(enc_objnum);
        } else if (encv->is_dict()) {
            enc_dict = impl->resolver->deref(encv);
        }
        std::string file_id;
        if (const PDFValue* idv = impl->xref.trailer("ID")) {
            if (idv->is_array() && !idv->arr.empty() && idv->arr[0].is_string())
                file_id = idv->arr[0].s;
        }
        auto sec = std::make_shared<PDFSecurityHandler>();
        if (!enc_dict || !sec->init(*enc_dict, file_id, opt.password)) {
            if (sec->password_required()) {
                return set_error(PDFStatus::PasswordRequired, "password required");
            }
            return set_error(PDFStatus::UnsupportedFeature,
                             "encryption not supported: " + sec->error());
        }
        impl->resolver->set_security(sec, enc_objnum);
        impl->opt.password.clear();  // 派生完密钥后不再保留明文口令
    }

    auto catalog = std::shared_ptr<const PDFValue>();
    if (const PDFValue* root = impl->xref.trailer("Root"); root) {
        catalog = impl->resolver->deref(root);
    }
    if (!catalog || !catalog->is_dict()) {
        return set_error(PDFStatus::NoCatalog, "missing or invalid /Root catalog");
    }
    if (!impl->pages.init(*impl->resolver, catalog, &err)) {
        return set_error(PDFStatus::NoPages, err);
    }
    impl->page_count = impl->pages.count();
    if (opt.max_pages > 0 && impl->page_count > opt.max_pages) impl->page_count = opt.max_pages;

    pdf_read_metadata(*impl->resolver, impl->xref, catalog.get(), impl->meta);
    {
        PDFOutline reader;
        impl->outline_items = reader.read(*impl->resolver, catalog, impl->pages);
    }
    impl->status = PDFStatus::Ok;
    if (error_detail) error_detail->clear();
    return std::shared_ptr<PDFDocument>(new PDFDocument(std::move(impl)));
}

PDFStatus PDFDocument::status() const { return impl_->status; }
int PDFDocument::page_count() const { return impl_->page_count; }

PDFPageSize PDFDocument::page_size(int page) const {
    if (page < 0 || page >= impl_->page_count) return PDFPageSize{};
    return impl_->pages.page_size(page);
}

std::vector<PDFOutlineItem> PDFDocument::outline() const { return impl_->outline_items; }

std::vector<PDFLink> PDFDocument::page_links(int page) const {
    if (page < 0 || page >= impl_->page_count || !impl_->resolver) return {};
    std::shared_ptr<const PDFValue> pd = impl_->pages.page_dict(page);
    return pdf_collect_page_links(pd.get(), impl_->pages, *impl_->resolver);
}
std::string PDFDocument::title() const { return impl_->meta.title; }
std::string PDFDocument::author() const { return impl_->meta.author; }
std::string PDFDocument::format_version() const { return impl_->version; }
bool PDFDocument::encrypted() const { return impl_->encrypted; }
bool PDFDocument::repaired() const { return impl_->xref.repaired(); }

PDFStats PDFDocument::stats() const {
    PDFStats s;
    if (impl_->resolver) {
        const PDFResolver::Stats rs = impl_->resolver->stats();
        s.reads = rs.reads;
        s.read_bytes = rs.read_bytes;
        s.objects_parsed = rs.objects_parsed;
        s.streams_decoded = rs.streams_decoded;
    }
    s.content_interprets = impl_->content_interprets.load();
    s.page_errors = impl_->page_errors.load();
    s.image_decodes = impl_->image_decodes.load();
    s.unsupported_ops = impl_->unsupported_ops.load();
    s.text_extracts = impl_->text_extracts.load();
    return s;
}

std::shared_ptr<const PDFDisplayList> PDFDocument::display_list(int page) const {
    if (page < 0 || page >= impl_->page_count || !impl_->resolver) return nullptr;
    std::shared_ptr<const PDFDisplayList> hit;
    if (impl_->dl_cache.get(page, hit)) return hit;
    auto dl = std::make_shared<PDFDisplayList>();
    PDFContent interp(*impl_->resolver, impl_->pages);
    std::string err;
    const bool ok = interp.interpret(page, *dl, &err);
    if (!ok) impl_->page_errors.fetch_add(1);
    if (interp.unsupported_ops() > 0)
        impl_->unsupported_ops.fetch_add(static_cast<uint64_t>(interp.unsupported_ops()));
    impl_->content_interprets.fetch_add(1);
    impl_->dl_cache.put(page, dl, display_list_bytes(*dl));
    return dl;
}

std::shared_ptr<const std::vector<PDFTextLineInternal>> PDFDocument::text_lines(int page) const {
    std::shared_ptr<const std::vector<PDFTextLineInternal>> hit;
    if (impl_->text_cache.get(page, hit)) return hit;
    auto lines = std::make_shared<std::vector<PDFTextLineInternal>>();
    if (auto dl = display_list(page)) *lines = pdf_extract_text_lines(*dl);
    impl_->text_extracts.fetch_add(1);
    impl_->text_cache.put(page, lines, text_lines_bytes(*lines));
    return lines;
}

std::string PDFDocument::page_text(int page) const {
    auto lines = text_lines(page);
    if (!lines || lines->empty()) return {};
    return pdf_lines_to_text(*lines);
}

bool PDFDocument::page_text_lines(int page, std::vector<PDFTextLine>& out) const {
    out.clear();
    auto dl = display_list(page);
    auto lines = text_lines(page);
    if (!dl || !lines || lines->empty()) return false;
    out = pdf_normalize_text_lines(*lines, *dl);
    return true;
}

bool PDFDocument::render_band(int page, int out_w, int out_h, int band_top, int band_h,
                              std::vector<uint8_t>& rgba8) const {
    rgba8.clear();
    if (out_w <= 0 || out_h <= 0 || band_h <= 0) return false;
    if (band_top < 0 || band_top > out_h || band_h > out_h - band_top) return false;
    auto dl = display_list(page);
    if (!dl) return false;
    const double W = dl->width_pt > 0 ? dl->width_pt : 612.0;
    const double H = dl->height_pt > 0 ? dl->height_pt : 792.0;
    const int rot = ((dl->rotate % 360) + 360) % 360;
    const double RW = (rot == 90 || rot == 270) ? H : W;
    const double RH = (rot == 90 || rot == 270) ? W : H;
    const double sx = out_w / RW;
    const double sy = out_h / RH;
    PDFRaster raster(out_w, band_h);
    raster.clear(PDFColor{1.f, 1.f, 1.f});
    auto clamp_i = [](double v, int lo, int hi) -> int {
        if (!(v == v)) return lo;  // NaN
        if (v <= static_cast<double>(lo)) return lo;
        if (v >= static_cast<double>(hi)) return hi;
        return static_cast<int>(v);
    };
    auto to_device = [&](float px, float py, float& dx, float& dy) {
        double rx = px, ry = py;
        if (rot == 90) {
            rx = py;
            ry = W - px;
        } else if (rot == 180) {
            rx = W - px;
            ry = H - py;
        } else if (rot == 270) {
            rx = H - py;
            ry = px;
        }
        dx = static_cast<float>(rx * sx);
        dy = static_cast<float>((RH - ry) * sy - band_top);
    };
    for (const PDFDrawItem& item : dl->order) {
        if (item.kind == PDFDrawKind::Clip) {
            if (item.index < 0 || item.index >= static_cast<int>(dl->clips.size())) continue;
            raster.reset_clips();
            const PDFClipDraw& cd = dl->clips[static_cast<std::size_t>(item.index)];
            for (std::size_t k = 0; k < cd.paths.size(); ++k) {
                const int pi = cd.paths[k];
                if (pi < 0 || pi >= static_cast<int>(dl->paths.size())) continue;
                PDFPathCommand dev = dl->paths[static_cast<std::size_t>(pi)];
                float cminx = 1e30f, cminy = 1e30f, cmaxx = -1e30f, cmaxy = -1e30f;
                for (std::size_t i = 0; i + 1 < dev.pts.size(); i += 2) {
                    float dx = 0, dy = 0;
                    to_device(dev.pts[i], dev.pts[i + 1], dx, dy);
                    dev.pts[i] = dx;
                    dev.pts[i + 1] = dy;
                    cminx = std::min(cminx, dx);
                    cminy = std::min(cminy, dy);
                    cmaxx = std::max(cmaxx, dx);
                    cmaxy = std::max(cmaxy, dy);
                }
                const std::vector<PDFSubpath> sps = pdf_flatten_path(dev);
                if (sps.empty()) continue;
                const float sw = (k < cd.widths.size()) ? cd.widths[k] : 0.f;
                if (sw > 0.f) {
                    // 描边区域裁剪（图案描边）：线宽由页面单位换算到设备像素。
                    const float wdev = sw * static_cast<float>((sx + sy) * 0.5);
                    const float grow = wdev * 0.5f + 1.f;
                    raster.set_clip_box(cminx - grow, cminy - grow, cmaxx + grow, cmaxy + grow);
                    raster.set_clip_stroke(sps, wdev);
                } else {
                    raster.set_clip_box(cminx, cminy, cmaxx, cmaxy);
                    raster.set_clip_path(sps, k < cd.even_odd.size() && cd.even_odd[k] != 0);
                }
            }
            continue;
        }
        if (item.kind == PDFDrawKind::Text) {
            if (item.index < 0 || item.index >= static_cast<int>(dl->runs.size())) continue;
            const PDFTextRun& run = dl->runs[item.index];
            if (run.render_mode == 3 || run.render_mode == 7) continue;
            auto slot = impl_->get_font(run.font_id);
            if (!slot || !slot->font) continue;
            const bool type3 = slot->font->is_type3();
            if (!type3 && (!slot->file || !slot->file->valid())) continue;
            const bool do_fill = run.render_mode == 0 || run.render_mode == 2 || run.render_mode == 4 ||
                                 run.render_mode == 6;
            const bool do_stroke = run.render_mode == 1 || run.render_mode == 2 || run.render_mode == 5 ||
                                   run.render_mode == 6;
            for (const PDFDisplayGlyph& gl : run.glyphs) {
                PDFPathCommand gly;
                if (type3) {
                    if (!pdf_type3_outline(*impl_->resolver, *slot->font, gl.code, gly)) continue;
                } else if (!slot->file->outline(*slot->font, gl.code, gly)) {
                    continue;
                }
                for (size_t i = 0; i + 1 < gly.pts.size(); i += 2) {
                    const float ex = gly.pts[i], ey = gly.pts[i + 1];
                    const float px = gl.x + gl.size * (ex * gl.dir_x - ey * gl.dir_y);
                    const float py = gl.y + gl.size * (ex * gl.dir_y + ey * gl.dir_x);
                    float dx = 0, dy = 0;
                    to_device(px, py, dx, dy);
                    gly.pts[i] = dx;
                    gly.pts[i + 1] = dy;
                }
                const std::vector<PDFSubpath> subpaths = pdf_flatten_path(gly);
                if (subpaths.empty()) continue;
                if (do_fill) raster.fill_subpaths(subpaths, false, run.fill_color, run.alpha);
                if (do_stroke) raster.stroke_subpaths(subpaths, 1.f, run.stroke_color, run.alpha);
            }
            continue;
        }
        if (item.kind == PDFDrawKind::Image) {
            if (item.index < 0 || item.index >= static_cast<int>(dl->images.size())) continue;
            const PDFImageDraw& idraw = dl->images[item.index];
            std::shared_ptr<PDFImageData> img;
            if (idraw.inline_image) {
                img = impl_->get_inline_image(page, item.index, idraw);
            } else if (idraw.xobject > 0) {
                img = impl_->get_image(idraw.xobject);
            }
            if (!img || img->rgba.empty() || img->width <= 0 || img->height <= 0) continue;
            const float a = idraw.ctm[0], b = idraw.ctm[1], c = idraw.ctm[2], d = idraw.ctm[3];
            const float e = idraw.ctm[4], f = idraw.ctm[5];
            const float det = a * d - b * c;
            if (std::fabs(det) < 1e-12f) continue;
            const float us[4] = {0, 1, 1, 0}, vs[4] = {0, 0, 1, 1};
            float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
            for (int k = 0; k < 4; ++k) {
                const float ppx = a * us[k] + c * vs[k] + e;
                const float ppy = b * us[k] + d * vs[k] + f;
                float dx = 0, dy = 0;
                to_device(ppx, ppy, dx, dy);
                minx = std::min(minx, dx);
                miny = std::min(miny, dy);
                maxx = std::max(maxx, dx);
                maxy = std::max(maxy, dy);
            }
            const int x0 = clamp_i(std::floor(static_cast<double>(minx)), 0, out_w - 1);
            const int x1 = clamp_i(std::ceil(static_cast<double>(maxx)), 0, out_w - 1);
            const int y0 = clamp_i(std::floor(static_cast<double>(miny)), 0, band_h - 1);
            const int y1 = clamp_i(std::ceil(static_cast<double>(maxy)), 0, band_h - 1);
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const double rx = (x + 0.5) / sx;
                    const double ry = RH - (y + 0.5 + band_top) / sy;
                    double px = rx, py = ry;
                    if (rot == 90) {
                        px = W - ry;
                        py = rx;
                    } else if (rot == 180) {
                        px = W - rx;
                        py = H - ry;
                    } else if (rot == 270) {
                        px = ry;
                        py = H - rx;
                    }
                    const double ux = (d * (px - e) - c * (py - f)) / det;
                    const double uy = (-b * (px - e) + a * (py - f)) / det;
                    if (ux < 0.0 || ux >= 1.0 || uy < 0.0 || uy >= 1.0) continue;
                    int ix = static_cast<int>(ux * img->width);
                    int iy = static_cast<int>((1.0 - uy) * img->height);
                    ix = std::clamp(ix, 0, img->width - 1);
                    iy = std::clamp(iy, 0, img->height - 1);
                    const uint8_t* sp =
                        &img->rgba[(static_cast<size_t>(iy) * img->width + ix) * 4];
                    if (img->is_mask) {
                        // 1-bit 模板（ImageMask）：灰度 0 = 涂色，255 = 透明；用当前填充色着色。
                        const float ink = 1.f - static_cast<float>(sp[0]) / 255.f;
                        if (ink <= 0.f) continue;
                        const uint8_t mc[4] = {
                            static_cast<uint8_t>(std::clamp(idraw.mask_color.r, 0.f, 1.f) * 255.f + 0.5f),
                            static_cast<uint8_t>(std::clamp(idraw.mask_color.g, 0.f, 1.f) * 255.f + 0.5f),
                            static_cast<uint8_t>(std::clamp(idraw.mask_color.b, 0.f, 1.f) * 255.f + 0.5f), 255};
                        raster.blend_pixel(x, y, mc, ink * idraw.alpha);
                    } else {
                        raster.blend_pixel(x, y, sp, idraw.alpha);
                    }
                }
            }
            continue;
        }
        if (item.kind == PDFDrawKind::Shading) {
            if (item.index < 0 || item.index >= static_cast<int>(dl->shadings.size())) continue;
            const PDFShadingDraw& sd = dl->shadings[item.index];
            if (sd.ramp.empty()) continue;
            const float a = sd.ctm[0], b = sd.ctm[1], c = sd.ctm[2], d = sd.ctm[3];
            const float e = sd.ctm[4], f = sd.ctm[5];
            const float det = a * d - b * c;
            if (std::fabs(det) < 1e-12f) continue;
            for (int y = 0; y < band_h; ++y) {
                for (int x = 0; x < out_w; ++x) {
                    const double rx = (x + 0.5) / sx;
                    const double ry = RH - (y + 0.5 + band_top) / sy;
                    double px = rx, py = ry;
                    if (rot == 90) {
                        px = W - ry;
                        py = rx;
                    } else if (rot == 180) {
                        px = W - rx;
                        py = H - ry;
                    } else if (rot == 270) {
                        px = ry;
                        py = H - rx;
                    }
                    const double ux = (d * (px - e) - c * (py - f)) / det;
                    const double uy = (-b * (px - e) + a * (py - f)) / det;
                    double tt = 0.0;
                    if (sd.type == 2) {
                        const double ax = sd.x1 - sd.x0, ay = sd.y1 - sd.y0;
                        const double len2 = ax * ax + ay * ay;
                        if (len2 < 1e-12) continue;
                        tt = ((ux - sd.x0) * ax + (uy - sd.y0) * ay) / len2;
                    } else {
                        const double dx0 = ux - sd.x0, dy0 = uy - sd.y0;
                        const double ddx = sd.x1 - sd.x0, ddy = sd.y1 - sd.y0;
                        const double dr = sd.r1 - sd.r0;
                        const double A = ddx * ddx + ddy * ddy - dr * dr;
                        const double B = -2.0 * (dx0 * ddx + dy0 * ddy + sd.r0 * dr);
                        const double C = dx0 * dx0 + dy0 * dy0 - sd.r0 * sd.r0;
                        bool found = false;
                        double best = 0.0;
                        if (std::fabs(A) < 1e-12) {
                            if (std::fabs(B) > 1e-12) {
                                best = -C / B;
                                found = best >= -1e-9 && best <= 1.0 + 1e-9;
                            }
                        } else {
                            const double disc = B * B - 4.0 * A * C;
                            if (disc >= 0.0) {
                                const double sq = std::sqrt(disc);
                                const double t1 = (-B + sq) / (2.0 * A);
                                const double t2 = (-B - sq) / (2.0 * A);
                                const double hi = std::max(t1, t2), lo = std::min(t1, t2);
                                if (hi >= -1e-9 && hi <= 1.0 + 1e-9) {
                                    best = hi;
                                    found = true;
                                } else if (lo >= -1e-9 && lo <= 1.0 + 1e-9) {
                                    best = lo;
                                    found = true;
                                }
                            }
                        }
                        if (!found) continue;
                        tt = best;
                    }
                    if (tt < 0.0) {
                        if (!sd.extend0) continue;
                        tt = 0.0;
                    }
                    if (tt > 1.0) {
                        if (!sd.extend1) continue;
                        tt = 1.0;
                    }
                    const int idx = std::clamp(static_cast<int>(tt * 255.0 + 0.5), 0,
                                               static_cast<int>(sd.ramp.size()) - 1);
                    const PDFColor& col = sd.ramp[static_cast<size_t>(idx)];
                    const uint8_t px4[4] = {
                        static_cast<uint8_t>(std::clamp(col.r, 0.f, 1.f) * 255.f + 0.5f),
                        static_cast<uint8_t>(std::clamp(col.g, 0.f, 1.f) * 255.f + 0.5f),
                        static_cast<uint8_t>(std::clamp(col.b, 0.f, 1.f) * 255.f + 0.5f), 255};
                    raster.blend_pixel(x, y, px4, sd.alpha);
                }
            }
            continue;
        }
        if (item.kind != PDFDrawKind::Path) continue;
        if (item.index < 0 || item.index >= static_cast<int>(dl->paths.size())) continue;
        const PDFPathCommand& pc = dl->paths[item.index];
        PDFPathCommand dev = pc;
        float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
        for (size_t i = 0; i + 1 < dev.pts.size(); i += 2) {
            float dx = 0, dy = 0;
            to_device(dev.pts[i], dev.pts[i + 1], dx, dy);
            dev.pts[i] = dx;
            dev.pts[i + 1] = dy;
            minx = std::min(minx, dx);
            miny = std::min(miny, dy);
            maxx = std::max(maxx, dx);
            maxy = std::max(maxy, dy);
        }
        const std::vector<PDFSubpath> subpaths = pdf_flatten_path(dev);
        if (subpaths.empty()) continue;
        if (pc.clip) raster.set_clip_box(minx, miny, maxx, maxy);
        if (pc.fill) raster.fill_subpaths(subpaths, pc.even_odd, pc.fill_color, pc.fill_alpha);
        if (pc.stroke) {
            const float k = static_cast<float>((sx + sy) * 0.5);
            const float w = static_cast<float>(pc.line_width * k);
            if (!dev.dash.empty()) {
                for (float& dv : dev.dash) dv *= k;
                dev.dash_phase *= k;
                raster.stroke_subpaths(subpaths, w, pc.stroke_color, pc.stroke_alpha, &dev.dash,
                                       dev.dash_phase, pc.line_cap, pc.line_join, pc.miter_limit);
            } else {
                raster.stroke_subpaths(subpaths, w, pc.stroke_color, pc.stroke_alpha, nullptr, 0.f,
                                       pc.line_cap, pc.line_join, pc.miter_limit);
            }
        }
    }
    rgba8 = raster.rgba();
    return true;
}

}  // namespace pdfdoc
