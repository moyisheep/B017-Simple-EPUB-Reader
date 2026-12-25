#include "PDFFontFile.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "PDFFont.h"
#include "PDFResolver.h"

namespace pdfdoc {

namespace {

std::string lower_ascii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) out.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c));
    return out;
}

// 由字体字典取嵌入字体程序字节（FontFile2/FontFile3/FontFile）。
std::vector<uint8_t> load_font_program(PDFResolver& resolver, const PDFFont& font) {
    std::vector<uint8_t> out;
    std::shared_ptr<const PDFValue> dict_keep;
    const PDFValue* holder = font.is_composite() ? font.cid_font_dict() : font.font_dict();
    if (!holder || !holder->is_dict()) return out;
    const PDFValue* desc_raw = holder->find("FontDescriptor");
    if (!desc_raw) return out;
    dict_keep = resolver.deref(desc_raw);
    const PDFValue* desc = dict_keep.get();
    if (!desc || !desc->is_dict()) return out;
    const char* keys[3] = {"FontFile2", "FontFile3", "FontFile"};
    for (const char* key : keys) {
        const PDFValue* ff_raw = desc->find(key);
        if (!ff_raw) continue;
        std::shared_ptr<const PDFValue> ff = resolver.deref(ff_raw);
        if (!ff || !ff->is_stream()) continue;
        std::string stopped, err;
        std::vector<uint8_t> bytes;
        if (resolver.decode_stream(*ff, bytes, &stopped, &err) && !bytes.empty() && stopped.empty()) {
            return bytes;
        }
    }
    return out;
}

bool read_file_bytes(const std::string& path, std::vector<uint8_t>& out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    uint8_t buf[1 << 16];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.insert(out.end(), buf, buf + n);
    std::fclose(f);
    return !out.empty();
}

// 跨平台系统字体目录（不依赖具体平台的 API，只列候选目录）。
std::vector<std::string> system_font_dirs() {
    std::vector<std::string> dirs;
#if defined(_WIN32)
    dirs.push_back("C:/Windows/Fonts");
    dirs.push_back("C:/WINNT/Fonts");
#elif defined(__APPLE__)
    dirs.push_back("/System/Library/Fonts");
    dirs.push_back("/System/Library/Fonts/Supplemental");
    dirs.push_back("/Library/Fonts");
    dirs.push_back("~/Library/Fonts");
#else
    dirs.push_back("/usr/share/fonts");
    dirs.push_back("/usr/local/share/fonts");
    dirs.push_back("~/.local/share/fonts");
    dirs.push_back("~/.fonts");
#endif
    return dirs;
}

// 系统字体回退：按 base_font 名的粗分类给出候选文件名（小写比较）。
std::vector<std::string> fallback_file_names(const std::string& base_font) {
    const std::string n = lower_ascii(base_font);
    std::vector<std::string> names;
    if (n.find("simsun") != std::string::npos || n.find("song") != std::string::npos ||
        n.find("ming") != std::string::npos || n.find("fangsong") != std::string::npos ||
        n.find("noto serif cjk") != std::string::npos) {
        names = {"simsun.ttc", "simsun.ttf", "notoserifcjk-regular.ttc", "notosanscjk-regular.ttc",
                 "wqy-zenhei.ttc", "droid-sans-fallback.ttf"};
    } else if (n.find("simhei") != std::string::npos || n.find("heiti") != std::string::npos ||
               n.find("yahei") != std::string::npos || n.find("noto sans cjk") != std::string::npos) {
        names = {"simhei.ttf", "msyh.ttc", "notosanscjk-regular.ttc", "wqy-zenhei.ttc"};
    } else if (n.find("kai") != std::string::npos) {
        names = {"simkai.ttf", "simsun.ttc"};
    } else if (n.find("courier") != std::string::npos) {
        names = {"cour.ttf", "cour.ttc", "dejavusansmono.ttf", "liberationmono-regular.ttf",
                 "consola.ttf"};
    } else if (n.find("times") != std::string::npos) {
        names = {"times.ttf", "times new roman.ttf", "dejavuserif.ttf", "liberationserif-regular.ttf"};
    } else if (n.find("symbol") != std::string::npos || n.find("zapfdingbats") != std::string::npos) {
        names = {"seguisym.ttf", "symbol.ttf", "dejavusans.ttf"};
    } else {
        names = {"arial.ttf", "segoeui.ttf", "dejavusans.ttf", "liberationsans-regular.ttf",
                 "helvetica.ttc", "helvetica.ttf"};
    }
    return names;
}

// 在系统字体目录里找第一个命中的候选文件（先直接拼路径，再有限深度递归）。
bool load_system_fallback_font(const std::string& base_font, std::vector<uint8_t>& bytes) {
    const std::vector<std::string> names = fallback_file_names(base_font);
    namespace fs = std::filesystem;
    for (const std::string& dir : system_font_dirs()) {
        for (const std::string& name : names) {
            std::error_code ec;
            fs::path p = fs::path(dir) / name;
            if (fs::is_regular_file(p, ec) && read_file_bytes(p.string(), bytes)) return true;
        }
    }
    for (const std::string& dir : system_font_dirs()) {
        std::error_code ec;
        fs::path base(dir);
        if (!fs::is_directory(base, ec)) continue;
        for (fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec),
             end;
             !ec && it != end; it.increment(ec)) {
            if (it.depth() > 4) continue;
            std::error_code fec;
            if (!it->is_regular_file(fec)) continue;
            const std::string fn = lower_ascii(it->path().filename().string());
            for (const std::string& name : names) {
                if (fn == name && read_file_bytes(it->path().string(), bytes)) return true;
            }
        }
    }
    return false;
}

struct DecomposeCtx {
    PDFPathCommand* out;
    float scale;
    float cur_x, cur_y;
    bool contour_open;
};

int cb_move_to(const FT_Vector* to, void* user) {
    auto* c = static_cast<DecomposeCtx*>(user);
    c->out->verbs.push_back(0);
    c->out->pts.push_back(static_cast<float>(to->x) * c->scale);
    c->out->pts.push_back(static_cast<float>(to->y) * c->scale);
    c->cur_x = static_cast<float>(to->x);
    c->cur_y = static_cast<float>(to->y);
    c->contour_open = true;
    return 0;
}

int cb_line_to(const FT_Vector* to, void* user) {
    auto* c = static_cast<DecomposeCtx*>(user);
    c->out->verbs.push_back(1);
    c->out->pts.push_back(static_cast<float>(to->x) * c->scale);
    c->out->pts.push_back(static_cast<float>(to->y) * c->scale);
    c->cur_x = static_cast<float>(to->x);
    c->cur_y = static_cast<float>(to->y);
    return 0;
}

int cb_conic_to(const FT_Vector* ctrl, const FT_Vector* to, void* user) {
    auto* c = static_cast<DecomposeCtx*>(user);
    // 二次 → 三次：c1 = p0 + 2/3 (ctrl - p0)，c2 = p2 + 2/3 (ctrl - p2)
    const float x0 = c->cur_x, y0 = c->cur_y;
    const float cx = static_cast<float>(ctrl->x), cy = static_cast<float>(ctrl->y);
    const float tx = static_cast<float>(to->x), ty = static_cast<float>(to->y);
    const float c1x = x0 + (2.f / 3.f) * (cx - x0);
    const float c1y = y0 + (2.f / 3.f) * (cy - y0);
    const float c2x = tx + (2.f / 3.f) * (cx - tx);
    const float c2y = ty + (2.f / 3.f) * (cy - ty);
    c->out->verbs.push_back(2);
    c->out->pts.push_back(c1x * c->scale);
    c->out->pts.push_back(c1y * c->scale);
    c->out->pts.push_back(c2x * c->scale);
    c->out->pts.push_back(c2y * c->scale);
    c->out->pts.push_back(tx * c->scale);
    c->out->pts.push_back(ty * c->scale);
    c->cur_x = tx;
    c->cur_y = ty;
    return 0;
}

int cb_cubic_to(const FT_Vector* c1, const FT_Vector* c2, const FT_Vector* to, void* user) {
    auto* c = static_cast<DecomposeCtx*>(user);
    c->out->verbs.push_back(2);
    c->out->pts.push_back(static_cast<float>(c1->x) * c->scale);
    c->out->pts.push_back(static_cast<float>(c1->y) * c->scale);
    c->out->pts.push_back(static_cast<float>(c2->x) * c->scale);
    c->out->pts.push_back(static_cast<float>(c2->y) * c->scale);
    c->out->pts.push_back(static_cast<float>(to->x) * c->scale);
    c->out->pts.push_back(static_cast<float>(to->y) * c->scale);
    c->cur_x = static_cast<float>(to->x);
    c->cur_y = static_cast<float>(to->y);
    return 0;
}

uint32_t glyph_index_for(FT_Face face, const PDFFont& font, uint32_t code, bool fallback) {
    if (!face) return 0;
    if (font.is_composite() && !fallback) return code;  // Identity-H/V：CID = GID
    uint32_t uni = font.to_unicode(code);
    if (uni == 0 || uni == 0xFFFD || uni > 0x10FFFF) uni = (code >= 32 && code < 127) ? code : 0;
    if (uni == 0) return 0;
    return static_cast<uint32_t>(FT_Get_Char_Index(face, uni));
}

}  // namespace

struct PDFFontFile::Impl {
    FT_Library lib = nullptr;
    FT_Face face = nullptr;
    std::vector<uint8_t> bytes;
    int upem = 1000;
    bool fallback = false;
    // FT_Load_Glyph 会改动 face 内部状态；同一文档的字体槽在多线程渲染间共享，
    // 必须在此串行化（库内保证线程安全，不把约定推给宿主）。
    mutable std::mutex glyph_mtx;
    // 字形轮廓缓存（gid → em 归一后的 PDFPathCommand）：重复渲染同页时省掉 FreeType 加载与分解。
    mutable std::unordered_map<uint32_t, PDFPathCommand> outline_cache;
};

PDFFontFile::PDFFontFile() : impl_(new Impl()) {}

PDFFontFile::~PDFFontFile() {
    if (impl_ && impl_->face) FT_Done_Face(impl_->face);
    if (impl_ && impl_->lib) FT_Done_FreeType(impl_->lib);
}

std::shared_ptr<PDFFontFile> PDFFontFile::load(PDFResolver& resolver, const PDFFont& font) {
    std::shared_ptr<PDFFontFile> out(new PDFFontFile());
    Impl* im = out->impl_.get();
    if (FT_Init_FreeType(&im->lib) != 0) return out;
    im->bytes = load_font_program(resolver, font);
    if (!im->bytes.empty()) {
        if (FT_New_Memory_Face(im->lib, im->bytes.data(), static_cast<FT_Long>(im->bytes.size()), 0,
                               &im->face) != 0) {
            im->face = nullptr;
            im->bytes.clear();
        }
    }
    if (!im->face) {
        if (load_system_fallback_font(font.base_font(), im->bytes)) {
            if (FT_New_Memory_Face(im->lib, im->bytes.data(), static_cast<FT_Long>(im->bytes.size()), 0,
                                   &im->face) == 0) {
                im->fallback = true;
            } else {
                im->face = nullptr;
            }
        }
    }
    if (im->face) {
        im->upem = im->face->units_per_EM > 0 ? static_cast<int>(im->face->units_per_EM) : 1000;
        if (im->upem <= 0) im->upem = 1000;
    }
    return out;
}

bool PDFFontFile::valid() const { return impl_ && impl_->face != nullptr; }
bool PDFFontFile::is_fallback() const { return impl_ && impl_->fallback; }
int PDFFontFile::units_per_em() const { return impl_ ? impl_->upem : 1000; }

bool PDFFontFile::outline(const PDFFont& font, uint32_t code, PDFPathCommand& out) const {
    out = PDFPathCommand{};
    if (!impl_ || !impl_->face) return false;
    std::lock_guard<std::mutex> lock(impl_->glyph_mtx);
    const uint32_t gid = glyph_index_for(impl_->face, font, code, impl_->fallback);
    if (gid == 0) return false;
    auto cit = impl_->outline_cache.find(gid);
    if (cit != impl_->outline_cache.end()) {
        out = cit->second;
        return !out.verbs.empty();
    }
    if (FT_Load_Glyph(impl_->face, gid, FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP) != 0) return false;
    const FT_Outline& ol = impl_->face->glyph->outline;
    if (ol.n_points == 0 || ol.n_contours == 0) return false;
    PDFPathCommand built;
    DecomposeCtx ctx{&built, 1.f / static_cast<float>(impl_->upem), 0, 0, false};
    FT_Outline_Funcs funcs{};
    funcs.move_to = cb_move_to;
    funcs.line_to = cb_line_to;
    funcs.conic_to = cb_conic_to;
    funcs.cubic_to = cb_cubic_to;
    if (FT_Outline_Decompose(const_cast<FT_Outline*>(&ol), &funcs, &ctx) != 0) return false;
    if (built.verbs.empty()) return false;
    if (impl_->outline_cache.size() >= 4096) impl_->outline_cache.clear();  // 简单封顶
    impl_->outline_cache.emplace(gid, built);
    out = std::move(built);
    return !out.verbs.empty();
}

double PDFFontFile::advance_em(const PDFFont& font, uint32_t code) const {
    if (!impl_ || !impl_->face) return 0.0;
    std::lock_guard<std::mutex> lock(impl_->glyph_mtx);
    const uint32_t gid = glyph_index_for(impl_->face, font, code, impl_->fallback);
    if (gid == 0) return 0.0;
    if (FT_Load_Glyph(impl_->face, gid, FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP) != 0) return 0.0;
    return static_cast<double>(impl_->face->glyph->metrics.horiAdvance) /
           static_cast<double>(impl_->upem);
}

}  // namespace pdfdoc
