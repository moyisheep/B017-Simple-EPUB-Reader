// PdfBook.cpp —— PDFBook 的 pdfdoc 后端（自研解析库；M6 起唯一实现，pdfium 已移除）。
//
// 与 PdfBook.h 声明的接口一一对应：load / 页面渲染 / 页文本 / 目录 / 格式信息。
// 文件访问走 PDFSource（文件按需 seek/read；内存来源直接引用调用方缓冲）。

#include "PdfBook.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "PDFDocument.h"

namespace {

constexpr double PDF_RENDER_SCALE = 2.0;
constexpr int PDF_RENDER_MAX_DIM = 1600;
constexpr double PDF_RENDER_MAX_PIXELS = 40.0e6;

void compute_page_dims(double page_w, double page_h, int target, int& width, int& height) {
    width = 0;
    height = 0;
    const double native_long = std::max(page_w, page_h);
    if (native_long <= 0.0) return;
    const double wanted = target > 0
        ? std::min(static_cast<double>(target), static_cast<double>(PDF_RENDER_MAX_DIM))
        : std::min(static_cast<double>(PDF_RENDER_MAX_DIM), native_long * PDF_RENDER_SCALE);
    double sw = page_w * (wanted / native_long);
    double sh = page_h * (wanted / native_long);
    if (sw * sh > PDF_RENDER_MAX_PIXELS) {
        const double s = std::sqrt(PDF_RENDER_MAX_PIXELS / (sw * sh));
        sw *= s;
        sh *= s;
    }
    width = std::max(1, static_cast<int>(std::lround(sw)));
    height = std::max(1, static_cast<int>(std::lround(sh)));
}

// 文件来源：按需 fseek + fread，不把整册读进内存。
class FilePdfSource : public pdfdoc::PDFSource {
 public:
    ~FilePdfSource() override {
        if (f_) std::fclose(f_);
    }
    bool open(const std::string& path) {
        f_ = std::fopen(path.c_str(), "rb");
        if (!f_) return false;
        if (std::fseek(f_, 0, SEEK_END) != 0) return false;
        const long sz = std::ftell(f_);
        if (sz < 0) return false;
        size_ = static_cast<uint64_t>(sz);
        return true;
    }
    uint64_t size() const override { return size_; }
    bool read_at(uint64_t off, void* out, size_t n) const override {
        if (!f_ || off > size_ || n > size_ - off) return false;
        if (std::fseek(f_, static_cast<long>(off), SEEK_SET) != 0) return false;
        return std::fread(out, 1, n, f_) == n;
    }

 private:
    mutable std::FILE* f_ = nullptr;
    uint64_t size_ = 0;
};

class MemPdfSource : public pdfdoc::PDFSource {
 public:
    explicit MemPdfSource(std::shared_ptr<const std::vector<uint8_t>> bytes)
        : bytes_(std::move(bytes)) {}
    uint64_t size() const override { return bytes_ ? bytes_->size() : 0; }
    bool read_at(uint64_t off, void* out, size_t n) const override {
        if (!bytes_ || off > bytes_->size() || n > bytes_->size() - off) return false;
        std::memcpy(out, bytes_->data() + off, n);
        return true;
    }

 private:
    std::shared_ptr<const std::vector<uint8_t>> bytes_;
};

// ---- RGBA → PNG（stored deflate，无第三方依赖）----

void be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void be32_at(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

uint32_t crc32_of(const uint8_t* p, size_t n) {
    // C++11 静态局部初始化是线程安全的（原手写 init 标志在并发下是数据竞争）。
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

uint32_t adler32_of(const uint8_t* p, size_t n) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; ++i) {
        a = (a + p[i]) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

void png_chunk(std::vector<uint8_t>& out, const char* type, const uint8_t* data, size_t n) {
    be32(out, static_cast<uint32_t>(n));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    if (data && n) out.insert(out.end(), data, data + n);
    be32(out, crc32_of(out.data() + start, n + 4));
}

bool png_encode_rgba(int w, int h, const uint8_t* rgba, std::vector<uint8_t>& out) {
    if (w <= 0 || h <= 0 || !rgba) return false;
    const size_t row = static_cast<size_t>(w) * 4;
    const size_t raw = row * static_cast<size_t>(h) + static_cast<size_t>(h);
    std::vector<uint8_t> raw_data(raw);
    uint8_t* dst = raw_data.data();
    for (int y = 0; y < h; ++y) {
        *dst++ = 0;
        std::memcpy(dst, rgba + row * static_cast<size_t>(y), row);
        dst += row;
    }
    out.clear();
    out.reserve(raw + (raw / 65535 + 2) * 5 + 64);
    const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    out.insert(out.end(), sig, sig + 8);
    uint8_t ihdr[13] = {};
    be32_at(ihdr, static_cast<uint32_t>(w));
    be32_at(ihdr + 4, static_cast<uint32_t>(h));
    ihdr[8] = 8;
    ihdr[9] = 6;
    png_chunk(out, "IHDR", ihdr, 13);
    std::vector<uint8_t> z;
    z.reserve(raw + (raw / 65535 + 2) * 5 + 8);
    z.push_back(0x78);
    z.push_back(0x01);
    size_t pos = 0;
    while (pos < raw) {
        const size_t len = std::min<size_t>(65535, raw - pos);
        const bool last = (pos + len == raw);
        z.push_back(last ? 0x01 : 0x00);
        z.push_back(static_cast<uint8_t>(len & 0xFF));
        z.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        z.push_back(static_cast<uint8_t>(~len & 0xFF));
        z.push_back(static_cast<uint8_t>((~len >> 8) & 0xFF));
        z.insert(z.end(), raw_data.data() + pos, raw_data.data() + pos + len);
        pos += len;
    }
    be32(z, adler32_of(raw_data.data(), raw));
    png_chunk(out, "IDAT", z.data(), z.size());
    png_chunk(out, "IEND", nullptr, 0);
    return true;
}

}  // namespace

struct PDFBook::Impl {
    std::string book_path;
    std::string current_dir;
    std::string title;
    std::string author;
    std::string last_error;
    LoadErrorKind error_kind = LoadErrorKind::None;
    std::string version;          // "1.7" 之类
    int page_count = 0;

    std::shared_ptr<pdfdoc::PDFDocument> doc;
    std::vector<OCFRef> spine;
    OCFPackage package;
    int bookmark_count = 0;
    int bookmark_depth = 0;
    bool has_metadata = false;
    bool has_text_layer = false;
    bool loaded = false;

    mutable std::recursive_mutex mtx;

    void set_error(const std::string& e, LoadErrorKind kind = LoadErrorKind::None) {
        last_error = e;
        error_kind = kind;
    }

    bool detect_text_layer() const {
        if (!doc) return false;
        const int n = std::min(page_count, 8);
        for (int i = 0; i < n; ++i) {
            const std::string t = doc->page_text(i);
            for (char c : t) {
                if (c != ' ' && c != '\n' && c != '\r' && c != '\t') return true;
            }
        }
        return false;
    }

    // 渲染整页 RGBA（白底），调用方给像素尺寸。
    bool render_rgba(int page0, int width, int height, std::vector<uint8_t>& out) {
        if (!doc || page0 < 0 || page0 >= page_count) return false;
        return doc->render_band(page0, width, height, 0, height, out);
    }
};

PDFBook::PDFBook() : impl(new Impl()) {}
PDFBook::~PDFBook() = default;

bool PDFBook::load(const bookio::Source& source) {
    if (!source.has_path() && !source.has_memory()) {
        impl->set_error("PDF 需要文件路径或内存来源", LoadErrorKind::UnsupportedInMemory);
        return false;
    }
    const bool from_memory = source.has_memory();
    const std::string path = from_memory
        ? (source.name_hint().empty() ? std::string("memory.pdf") : source.name_hint())
        : source.path();
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    clear();
    if (path.empty()) {
        impl->set_error("路径为空");
        return false;
    }

    std::shared_ptr<pdfdoc::PDFSource> src;
    if (from_memory) {
        const auto& mem = source.memory_ref();
        if (!mem || mem->empty()) {
            impl->set_error("内存来源为空，不是有效的 PDF", LoadErrorKind::Corrupt);
            return false;
        }
        src = std::make_shared<MemPdfSource>(mem);
    } else {
        auto fsrc = std::make_shared<FilePdfSource>();
        if (!fsrc->open(path)) {
            impl->set_error("无法打开文件：" + path, LoadErrorKind::NotFound);
            return false;
        }
        if (fsrc->size() == 0) {
            impl->set_error("文件为空或不可读：" + path, LoadErrorKind::Corrupt);
            return false;
        }
        src = fsrc;
    }

    pdfdoc::PDFOptions opt;
    opt.max_pages = 20000;
    std::string detail;
    impl->doc = pdfdoc::PDFDocument::open(src, opt, &detail);
    if (!impl->doc) {
        impl->set_error("PDF 打开失败：" + path + (detail.empty() ? "" : "（" + detail + "）"),
                        LoadErrorKind::Corrupt);
        return false;
    }
    const pdfdoc::PDFStatus st = impl->doc->status();
    if (st == pdfdoc::PDFStatus::Encrypted || st == pdfdoc::PDFStatus::PasswordRequired) {
        impl->set_error("PDF 已加密，暂不支持（" + path + "）", LoadErrorKind::Encrypted);
        impl->doc.reset();
        return false;
    }
    if (st == pdfdoc::PDFStatus::Io) {
        impl->set_error("PDF 读取失败：" + path, LoadErrorKind::Io);
        impl->doc.reset();
        return false;
    }
    if (st == pdfdoc::PDFStatus::UnsupportedFilter || st == pdfdoc::PDFStatus::UnsupportedFeature) {
        impl->set_error("PDF 使用了暂不支持的编码：" + path, LoadErrorKind::Unsupported);
        impl->doc.reset();
        return false;
    }
    if (st != pdfdoc::PDFStatus::Ok) {
        impl->set_error("PDF 结构损坏：" + path, LoadErrorKind::Corrupt);
        impl->doc.reset();
        return false;
    }

    impl->page_count = impl->doc->page_count();
    if (impl->page_count <= 0) {
        impl->set_error("PDF 没有可读页面：" + path, LoadErrorKind::Corrupt);
        impl->doc.reset();
        return false;
    }
    impl->version = impl->doc->format_version();
    impl->title = impl->doc->title();
    impl->author = impl->doc->author();
    impl->has_metadata = !impl->title.empty() || !impl->author.empty();

    // 路径与标题回退（文件名去扩展名，与 CBZBook 一致）
    impl->book_path = path;
    std::string name = path;
    const size_t ps = name.find_last_of("/\\");
    impl->current_dir = (ps != std::string::npos) ? path.substr(0, ps + 1) : "./";
    if (ps != std::string::npos) name = name.substr(ps + 1);
    const size_t dot = name.find_last_of('.');
    const std::string stem = (dot != std::string::npos) ? name.substr(0, dot) : name;
    if (impl->title.empty()) impl->title = stem;

    // OCF/spine：spine = #p1..#pN
    OCFPackage& pkg = impl->package;
    pkg.rootfile = path;
    pkg.opf_dir = impl->current_dir;
    pkg.version = "PDF";
    pkg.meta["dc:title"] = impl->title;
    if (!impl->author.empty()) pkg.meta["dc:creator"] = impl->author;
    OCFItem main_item;
    main_item.id = "pdf_main";
    main_item.href = name;
    main_item.media_type = "application/pdf";
    pkg.manifest.push_back(main_item);
    for (int i = 0; i < impl->page_count; ++i) {
        const std::string id = "p" + std::to_string(i + 1);
        OCFItem it;
        it.id = id;
        it.href = "#" + id;
        it.media_type = "image/png";
        pkg.manifest.push_back(it);
        OCFRef ref;
        ref.idref = id;
        ref.href = "#" + id;
        ref.linear = "yes";
        impl->spine.push_back(ref);
        pkg.spine.push_back(ref);
    }

    // 书签目录（order = 深度）
    const std::vector<pdfdoc::PDFOutlineItem> outline = impl->doc->outline();
    for (const auto& o : outline) {
        OCFNavPoint nav;
        nav.label = o.title;
        nav.href = (o.page >= 0) ? ("#p" + std::to_string(o.page + 1)) : "#p1";
        nav.order = o.depth;
        if (nav.label.empty()) {
            const int page = (nav.href.size() > 2) ? std::atoi(nav.href.c_str() + 2) : 1;
            nav.label = "第 " + std::to_string(std::max(1, page)) + " 页";
        }
        impl->bookmark_depth = std::max(impl->bookmark_depth, o.depth);
        pkg.toc.push_back(std::move(nav));
    }
    impl->bookmark_count = static_cast<int>(pkg.toc.size());
    if (pkg.toc.empty()) {
        OCFNavPoint nav;
        nav.label = impl->title;
        nav.href = "#p1";
        nav.order = 0;
        pkg.toc.push_back(nav);
    }
    pkg.toc_path = "#toc";
    booktoc::resolve_targets(pkg.toc, pkg.spine);

    impl->has_text_layer = impl->detect_text_layer();
    impl->loaded = true;
    return true;
}

std::vector<uint8_t> PDFBook::get_binary(std::string base_url, std::string url) {
    (void)base_url;
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->loaded || !impl->doc) return {};
    if (url.compare(0, 5, "#img=") == 0) {
        const std::string num = url.substr(5);
        if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
        const int idx = std::atoi(num.c_str());
        if (idx < 1 || idx > impl->page_count) return {};
        const pdfdoc::PDFPageSize ps = impl->doc->page_size(idx - 1);
        int w = 0, h = 0;
        compute_page_dims(ps.width_pt, ps.height_pt, 0, w, h);
        std::vector<uint8_t> rgba;
        if (!impl->render_rgba(idx - 1, w, h, rgba)) return {};
        std::vector<uint8_t> png;
        if (!png_encode_rgba(w, h, rgba.data(), png)) return {};
        return png;
    }
    if (url.compare(0, 6, "#text=") == 0) {
        const std::string num = url.substr(6);
        if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
        const int idx = std::atoi(num.c_str());
        if (idx < 1 || idx > impl->page_count) return {};
        const std::string text = impl->doc->page_text(idx - 1);
        return std::vector<uint8_t>(text.begin(), text.end());
    }
    return {};
}

std::string PDFBook::get_string(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (path.compare(0, 2, "#p") != 0) return {};
    const std::string num = path.substr(2);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
    const int idx = std::atoi(num.c_str());
    if (idx < 1 || idx > impl->page_count) return {};
    std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
        "body{margin:0;}img.comic{max-width:100%;height:auto;display:block;"
        "margin:0 auto;}</style></head><body><img class=\"comic\" src=\"#img=";
    html += std::to_string(idx);
    html += "\" alt=\"page ";
    html += std::to_string(idx);
    html += "\"></body></html>";
    return html;
}

std::string PDFBook::get_book_path() { return impl->book_path; }
std::string PDFBook::get_current_dir() { return impl->current_dir; }
std::string PDFBook::get_title() { return impl->title; }
std::string PDFBook::get_author() { return impl->author; }
std::string PDFBook::get_version() { return "PDF"; }

std::string PDFBook::get_chapter_name_by_id(int spine_id) {
    if (spine_id == 0) return impl->title;
    std::string best;
    for (const auto& t : impl->package.toc)
        if (t.spine == spine_id) best = t.label;
    return best;
}

BookFormatInfo PDFBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "PDF";
    if (!impl->version.empty()) info.format_version = "v" + impl->version;
    info.features.push_back(bookfmt::kPaged);
    if (impl->has_text_layer) info.features.push_back(bookfmt::kTextLayer);
    if (impl->bookmark_count > 0) info.features.push_back(bookfmt::kOutline);
    if (impl->bookmark_depth > 0) info.features.push_back(bookfmt::kTocHierarchy);
    if (impl->has_metadata) info.features.push_back(bookfmt::kMetadata);
    info.raw_info["pdf_file_version"] = impl->version;
    info.raw_info["page_count"] = std::to_string(impl->page_count);
    info.raw_info["bookmark_count"] = std::to_string(impl->bookmark_count);
    info.raw_info["backend"] = "pdfdoc";
    if (!impl->title.empty()) info.raw_info["title"] = impl->title;
    if (!impl->author.empty()) info.raw_info["author"] = impl->author;
    return info;
}

const std::vector<OCFRef>& PDFBook::get_spine() const { return impl->spine; }
const OCFPackage& PDFBook::get_ocf_package() const { return impl->package; }

std::string PDFBook::resolve_path(std::string base_url, std::string href) {
    (void)href;
    return base_url;
}

int PDFBook::get_page_count() const { return impl->page_count; }

std::vector<pdfdoc::PDFLink> PDFBook::get_page_links(int page_1based) const {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->doc || page_1based < 1 || page_1based > impl->page_count) return {};
    return impl->doc->page_links(page_1based - 1);
}

std::string PDFBook::get_page_text(int page_1based) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->doc || page_1based < 1 || page_1based > impl->page_count) return {};
    return impl->doc->page_text(page_1based - 1);
}

std::string PDFBook::get_plain_text(int spine) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->loaded || !impl->doc || spine < 0 || spine >= impl->page_count) return {};
    return impl->doc->page_text(spine);
}

bool PDFBook::supports_text_search() const {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    return impl->loaded && impl->has_text_layer;
}

bool PDFBook::get_page_bgra(int page_1based, int* width, int* height,
                            std::vector<uint8_t>& out_bgra) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (width) *width = 0;
    if (height) *height = 0;
    if (!impl->doc || page_1based < 1 || page_1based > impl->page_count) return false;
    const pdfdoc::PDFPageSize ps = impl->doc->page_size(page_1based - 1);
    int w = 0, h = 0;
    compute_page_dims(ps.width_pt, ps.height_pt, 0, w, h);
    std::vector<uint8_t> rgba;
    if (!impl->render_rgba(page_1based - 1, w, h, rgba)) return false;
    out_bgra.resize(rgba.size());
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        out_bgra[i + 0] = rgba[i + 2];
        out_bgra[i + 1] = rgba[i + 1];
        out_bgra[i + 2] = rgba[i + 0];
        out_bgra[i + 3] = rgba[i + 3];
    }
    if (width) *width = w;
    if (height) *height = h;
    return true;
}

bool PDFBook::page_rgba(const std::string& url, int target_long_side,
                        std::vector<uint8_t>& rgba, int& w, int& h) {
    rgba.clear();
    w = 0;
    h = 0;
    int page_1based = 0;
    if (url.compare(0, 5, "#img=") == 0) page_1based = std::atoi(url.c_str() + 5);
    else if (url.compare(0, 2, "#p") == 0) page_1based = std::atoi(url.c_str() + 2);
    if (page_1based < 1) return false;
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->doc || page_1based > impl->page_count) return false;
    const pdfdoc::PDFPageSize ps = impl->doc->page_size(page_1based - 1);
    int width = 0, height = 0;
    compute_page_dims(ps.width_pt, ps.height_pt, target_long_side, width, height);
    if (width <= 0 || height <= 0) return false;
    if (!impl->render_rgba(page_1based - 1, width, height, rgba)) return false;
    w = width;
    h = height;
    return !rgba.empty();
}

bool PDFBook::image_size_hint(const std::string& url, int& w, int& h) const {
    w = 0;
    h = 0;
    int page_1based = 0;
    if (url.compare(0, 5, "#img=") == 0) page_1based = std::atoi(url.c_str() + 5);
    else if (url.compare(0, 2, "#p") == 0) page_1based = std::atoi(url.c_str() + 2);
    if (page_1based < 1) return false;
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->doc || page_1based > impl->page_count) return false;
    const pdfdoc::PDFPageSize ps = impl->doc->page_size(page_1based - 1);
    compute_page_dims(ps.width_pt, ps.height_pt, 0, w, h);
    return w > 0 && h > 0;
}

bool PDFBook::render_page_to(int page_1based, int width, int height, int band_top,
                             int band_height, RenderPath path,
                             std::vector<uint8_t>& out_rgba) {
    (void)path;
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    out_rgba.clear();
    if (!impl->doc || page_1based < 1 || page_1based > impl->page_count) return false;
    return impl->doc->render_band(page_1based - 1, width, height, band_top, band_height, out_rgba);
}

bool PDFBook::get_page_text_lines(int page_index, std::vector<sel::PageTextLine>& out) const {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    out.clear();
    if (!impl->doc || page_index < 0 || page_index >= impl->page_count) return false;
    std::vector<pdfdoc::PDFTextLine> lines;
    if (!impl->doc->page_text_lines(page_index, lines) || lines.empty()) return false;
    out.reserve(lines.size());
    for (const auto& l : lines) {
        sel::PageTextLine pl;
        pl.x = l.x;
        pl.y = l.y;
        pl.w = l.w;
        pl.h = l.h;
        pl.text = l.text;
        out.push_back(std::move(pl));
    }
    return !out.empty();
}

bool PDFBook::has_matrix_render() const { return true; }

const std::string& PDFBook::last_error() const { return impl->last_error; }
std::string PDFBook::get_error() { return impl->last_error; }
LoadErrorKind PDFBook::load_error_kind() const { return impl->error_kind; }

void PDFBook::clear() {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    impl->loaded = false;
    impl->doc.reset();
    impl->book_path.clear();
    impl->current_dir.clear();
    impl->title.clear();
    impl->author.clear();
    impl->last_error.clear();
    impl->error_kind = LoadErrorKind::None;
    impl->version.clear();
    impl->page_count = 0;
    impl->spine.clear();
    impl->package = OCFPackage();
    impl->bookmark_count = 0;
    impl->bookmark_depth = 0;
    impl->has_metadata = false;
    impl->has_text_layer = false;
}
