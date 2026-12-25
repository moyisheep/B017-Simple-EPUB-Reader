#include "PDFDocument.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "PDFContent.h"
#include "PDFDisplayList.h"
#include "PDFMetadata.h"
#include "PDFOutline.h"
#include "PDFPages.h"
#include "PDFResolver.h"
#include "PDFText.h"
#include "PDFXref.h"

namespace pdfdoc {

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

  mutable std::mutex dl_mtx;
  mutable std::unordered_map<int, std::shared_ptr<const PDFDisplayList>> dl_cache;
  mutable std::atomic<uint64_t> content_interprets{0};
  mutable std::atomic<uint64_t> page_errors{0};
};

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
    auto impl = std::make_unique<Impl>();
    impl->opt = opt;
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
    impl->encrypted = impl->xref.trailer("Encrypt") != nullptr;
    impl->resolver = std::make_shared<PDFResolver>(impl->source, impl->xref, opt.object_cache_bytes);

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
std::string PDFDocument::title() const { return impl_->meta.title; }
std::string PDFDocument::author() const { return impl_->meta.author; }
std::string PDFDocument::format_version() const { return impl_->version; }
bool PDFDocument::encrypted() const { return impl_->encrypted; }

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
    return s;
}

std::shared_ptr<const PDFDisplayList> PDFDocument::display_list(int page) const {
    if (page < 0 || page >= impl_->page_count || !impl_->resolver) return nullptr;
    {
        std::lock_guard<std::mutex> lock(impl_->dl_mtx);
        auto it = impl_->dl_cache.find(page);
        if (it != impl_->dl_cache.end()) return it->second;
    }
    auto dl = std::make_shared<PDFDisplayList>();
    PDFContent interp(*impl_->resolver, impl_->pages);
    std::string err;
    const bool ok = interp.interpret(page, *dl, &err);
    if (!ok) impl_->page_errors.fetch_add(1);
    impl_->content_interprets.fetch_add(1);
    {
        std::lock_guard<std::mutex> lock(impl_->dl_mtx);
        impl_->dl_cache[page] = dl;
    }
    return dl;
}

std::string PDFDocument::page_text(int page) const {
    auto dl = display_list(page);
    if (!dl) return {};
    return pdf_lines_to_text(pdf_extract_text_lines(*dl));
}

bool PDFDocument::page_text_lines(int page, std::vector<PDFTextLine>& out) const {
    out.clear();
    auto dl = display_list(page);
    if (!dl) return false;
    const auto lines = pdf_extract_text_lines(*dl);
    if (lines.empty()) return false;
    out = pdf_normalize_text_lines(lines, *dl);
    return true;
}

}  // namespace pdfdoc
