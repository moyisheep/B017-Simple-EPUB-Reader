// epub_audit.cpp —— EPUB 语料批量审计探针（非 CTest；手动运行取证）。
// 用法：epub_audit <语料目录> <输出目录> [--scripts-only] [--limit N] [--chapters N]
//
// 每本书：BookFactory::create + load → 逐 spine 章（默认全部，--chapters 截断）
//   1) 脚本：含 <script> 的章走 run_and_persist（真实 quickjs 沙箱 + resolver），
//      记录 ran/scripts/dirty/error；dirty 章走 srjs2::reflow + render（J5 通道）。
//   2) CSS：import_css 回调计数请求/命中；@font-face 回调登记包内字体
//      （woff/woff2 经 FontDecode 解码）→ add_private_font_memory + 别名表。
//   3) 渲染：createFromString + render 计时；空文档/零高标记。
// 输出：audit_rows.txt（机器可读行）+ audit_summary.txt（汇总）+ stderr 进度。
#include "../Book/BookFactory.h"
#include "../Book/TextUtil.h"
#include "../Engine/JsBrowser.h"
#include "../Engine/FontDecode.h"
#include "../Engine/MathLayout.h"
#include "../Render/SkiaMetrics.h"
#include "../Render/SkiaBackend.h"
#include "../Render/LitehtmlClip.h"
#include "../Render/SvgCache.h"

#ifdef _WIN32
#include <windows.h>
#undef max
#undef min
#endif

#include <litehtml/document.h>
#include <litehtml/document_container.h>
#include <litehtml/element.h>
#include <litehtml/master_css.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
static double ms_since(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

// ---------------- 审计容器 ----------------
// 字体度量/绘制走 Skia 真实后端；CSS/字体回调计数并接书内资源。
class AuditContainer final : public litehtml::document_container {
public:
    AuditContainer(render::IMetrics* m, render::SkiaRenderTarget* rt, int w, int h)
        : m_(m), rt_(rt), w_(w), h_(h) {}

    void set_book(std::shared_ptr<Book> b) { book_ = std::move(b); }
    void set_base(std::string b) { base_ = std::move(b); }
    std::string image_key(const char* src, const char* baseurl) const {
        return std::string((baseurl && *baseurl) ? baseurl : base_) + "|" + src;
    }

    // 统计
    int css_requests = 0, css_hits = 0;
    int font_faces = 0, font_urls = 0, font_registered = 0, font_failed = 0;
    std::vector<std::string> font_fail_names;
    std::vector<std::string> css_miss_names;

    litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                   const litehtml::document*,
                                   litehtml::font_metrics* fm) override {
        return m_->create_font(descr, fm);
    }
    void delete_font(litehtml::uint_ptr hFont) override { m_->delete_font(hFont); }
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override {
        return m_->text_width(text, hFont);
    }
    void draw_text(litehtml::uint_ptr, const char* text, litehtml::uint_ptr hFont,
                   litehtml::web_color color, const litehtml::position& pos,
                   const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        rt_->draw_text(hFont, text, color, pos);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return m_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override { return m_->get_default_font_size(); }
    const char* get_default_font_name() const override { return m_->get_default_font_name(); }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker,
                          const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        rt_->draw_list_marker(marker);
    }
    void load_image(const char* src, const char* baseurl, bool) override {
        if (!src || !*src || !book_) return;
        const std::string key = image_key(src, baseurl);
        if (img_seen_.count(key)) return;
        img_seen_.insert(key);
        // 按解析后的包内绝对路径取字节并缓存（相对路径跨章会串）。
        const std::string abs = book_->resolve_path(
            (baseurl && *baseurl) ? baseurl : base_, src);
        (void)rt_->get_image(abs);
    }
    void get_image_size(const char* src, const char* baseurl, litehtml::size& sz) override {
        sz = { 0, 0 };
        if (!src || !*src || !book_) return;
        const std::string abs = book_->resolve_path(
            (baseurl && *baseurl) ? baseurl : base_, src);
        if (const auto* im = rt_->get_image(abs))
            sz = { litehtml::pixel_t(static_cast<float>(im->width)),
                   litehtml::pixel_t(static_cast<float>(im->height)) };
    }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer& layer,
                    const std::string& url, const std::string& base_url,
                    const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        if (url.empty() || !book_) return;
        const std::string abs = book_->resolve_path(
            !base_url.empty() ? base_url : base_, url);
        if (const auto* im = rt_->get_image(abs))
            rt_->draw_image(layer, abs, im->rgba.data(),
                            static_cast<std::size_t>(im->width) * 4, im->width, im->height);
    }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color,
                         const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        rt_->draw_solid_fill(layer, color);
    }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::linear_gradient& g,
                              const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        rt_->draw_linear_gradient(g, layer);
    }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::radial_gradient& g,
                              const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        rt_->draw_radial_gradient(g, layer);
    }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                             const litehtml::background_layer::conic_gradient& g,
                             const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        rt_->draw_conic_gradient(g, layer);
    }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders& borders,
                      const litehtml::position& draw_pos, bool root,
                      const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        rt_->draw_borders(borders, draw_pos, root);
    }
    void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position&,
                              const litehtml::web_color&, const litehtml::clipping*) override {}
    void draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position&,
                              const litehtml::web_color&, const litehtml::clipping*) override {}
    void set_caption(const char*) override {}
    void set_base_url(const char*) override {}
    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
    void on_anchor_click(const char*, const litehtml::element::ptr&) override {}
    void on_mouse_event(const litehtml::element::ptr&, litehtml::mouse_event) override {}
    void set_cursor(const char*) override {}
    void transform_text(std::string&, litehtml::text_transform) override {}

    void import_css(std::string& text, const std::string& url, std::string& baseurl) override {
        ++css_requests;
        if (!book_) return;
        const std::string base = baseurl.empty() ? base_ : baseurl;
        auto bin = book_->get_binary(base, url);
        if (!bin.empty()) {
            text.assign(bin.begin(), bin.end());
            ++css_hits;
            // 与生产 PortableContainer 同口径：回填 CSS 文件路径，嵌套资源相对其解析。
            baseurl = book_->resolve_path(base, url);
        }
        else if (css_miss_names.size() < 8) css_miss_names.push_back(url);
    }

    void on_font_face(const litehtml::font_face_descriptor& face,
                      const std::string& baseurl) override {
        ++font_faces;
        if (!book_ || face.family.empty()) return;
        const std::string base = baseurl.empty() ? base_ : baseurl;
        for (const auto& src : face.sources) {
            if (src.url.empty()) continue;
            ++font_urls;
            if (!seen_urls_.insert(src.url).second) continue;
            auto bin = book_->get_binary(base, src.url);
            if (bin.empty()) {
                ++font_failed;
                if (font_fail_names.size() < 8) font_fail_names.push_back(src.url + " (missing)");
                continue;
            }
            std::vector<std::uint8_t> bytes = std::move(bin);
            if (srfont::is_container_font(bytes.data(), bytes.size())) {
                std::vector<std::uint8_t> sfnt;
                std::string derr;
                if (srfont::decode_container_font(bytes, sfnt, &derr)) bytes = std::move(sfnt);
                else {
                    ++font_failed;
                    if (font_fail_names.size() < 8)
                        font_fail_names.push_back(src.url + " (decode: " + derr + ")");
                    continue;
                }
            }
            auto shared = std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes));
            if (m_->add_private_font_memory(shared->data(), shared->size())) {
                ++font_registered;
                alias_[face.family].push_back(shared);
            } else {
                ++font_failed;
                if (font_fail_names.size() < 8)
                    font_fail_names.push_back(src.url + " (register rejected)");
            }
        }
        m_->set_font_memory_alias_map(&alias_);
        m_->reset_font_cache();
    }

    void get_viewport(litehtml::position& client) const override {
        client = { 0, 0, static_cast<float>(w_), static_cast<float>(h_) };
    }
    litehtml::element::ptr create_element(const char*, const litehtml::string_map&,
                                          const std::shared_ptr<litehtml::document>&) override {
        return nullptr;
    }
    void get_media_features(litehtml::media_features& mf) const override {
        mf.type = litehtml::media_type_screen;
        mf.width = static_cast<float>(w_);
        mf.height = static_cast<float>(h_);
    }
    void get_language(std::string& language, std::string& culture) const override {
        language = "zh"; culture = "CN";
    }

    // 内联 SVG 三钩子（与生产 PortableContainer 同口径：包内 <image href> 先内联）。
    litehtml::uint_ptr svg_load(const char* code) override {
        if (!code || !*code) return 0;
        std::string svg(code);
        if (book_ && svg.find("href") != std::string::npos) {
            svg = srmath::inline_svg_external_images(
                svg, [&](const std::string& href, std::vector<std::uint8_t>& bytes) {
                    if (href.empty()) return false;
                    bytes = book_->get_binary(base_, href);
                    return !bytes.empty();
                });
        }
        return static_cast<litehtml::uint_ptr>(svg_cache_.load(svg));
    }
    litehtml::size svg_size(litehtml::uint_ptr id) override {
        litehtml::size sz{0, 0};
        int w = 0, h = 0;
        if (svg_cache_.size(static_cast<std::uint64_t>(id), w, h)) {
            sz.width = static_cast<litehtml::pixel_t>(w);
            sz.height = static_cast<litehtml::pixel_t>(h);
        }
        return sz;
    }
    void svg_draw(litehtml::uint_ptr, litehtml::uint_ptr id, const litehtml::position& pos,
                  const litehtml::web_color& color, const litehtml::clipping* clip) override {
        render::ScopedClip cs(rt_, clip);
        const render::SvgCache::Raster* r = svg_cache_.render(
            static_cast<std::uint64_t>(id),
            static_cast<int>(pos.width), static_cast<int>(pos.height), color.to_string());
        if (!r) return;
        const float ox = static_cast<float>(pos.x) + (static_cast<float>(pos.width) - r->width) * 0.5f;
        const float oy = static_cast<float>(pos.y) + (static_cast<float>(pos.height) - r->height) * 0.5f;
        rt_->draw_image_rgba(ox, oy, static_cast<float>(r->width), static_cast<float>(r->height),
                             r->rgba.data(), static_cast<std::size_t>(r->width) * 4,
                             static_cast<int>(r->height));
    }

    // 换书清零（私有字体集合 + 别名 + seen 表）。
    void reset_book_state() {
        m_->clear_private_fonts();
        alias_.clear();
        m_->set_font_memory_alias_map(&alias_);
        m_->reset_font_cache();
        seen_urls_.clear();
        img_seen_.clear();
        svg_cache_.clear();
    }

private:
    render::IMetrics* m_;
    render::SkiaRenderTarget* rt_;
    std::shared_ptr<Book> book_;
    std::string base_;
    int w_, h_;
    std::set<std::string> seen_urls_;
    std::set<std::string> img_seen_;
    render::FontMemoryAliasMap alias_;
    render::SvgCache svg_cache_;
};

// ---------------- 工具 ----------------
static bool has_script_tag(const std::string& html) {
    // 与 JsBrowser::collect_scripts 同口径的粗探测（审计用，不解析属性）。
    for (std::size_t i = 0; i + 7 <= html.size(); ++i) {
        if (html[i] != '<') continue;
        const char* p = html.c_str() + i;
        if (std::tolower(static_cast<unsigned char>(p[1])) == 's' &&
            std::tolower(static_cast<unsigned char>(p[2])) == 'c' &&
            std::tolower(static_cast<unsigned char>(p[3])) == 'r' &&
            std::tolower(static_cast<unsigned char>(p[4])) == 'i' &&
            std::tolower(static_cast<unsigned char>(p[5])) == 'p' &&
            std::tolower(static_cast<unsigned char>(p[6])) == 't') {
            const char c = (i + 7 < html.size()) ? html[i + 7] : ' ';
            if (c == '>' || c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '/')
                return true;
        }
    }
    return false;
}

static std::string sanitize(const std::string& s) {
    std::string out;
    for (char c : s) out += (c == '|' || c == '\n' || c == '\r') ? ' ' : c;
    return out;
}

struct BookResult {
    std::string rel;
    bool load_ok = false;
    std::string load_err;
    int load_kind = 0;
    double load_ms = 0;
    int spine = 0, chapters_done = 0, empty_chapters = 0;
    int script_chapters = 0, script_ran = 0, script_tags = 0, script_dirty = 0;
    int script_err_chapters = 0;
    std::vector<std::string> script_errors;   // 前 6 条
    int css_requests = 0, css_hits = 0;
    std::vector<std::string> css_miss;
    int font_faces = 0, font_urls = 0, font_ok = 0, font_fail = 0;
    std::vector<std::string> font_fail_names;
    double layout_ms_total = 0, layout_ms_max = 0;
    double js_ms_total = 0;
    int zero_height = 0;
};

int main(int argc, char** argv) {
#ifdef _WIN32
    // Windows：argv 按 ACP 解释会损毁中文路径；取宽字符命令行再转 UTF-8。
    std::vector<std::string> args_utf8;
    {
        int wargc = 0;
        wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
        if (wargv) {
            for (int i = 0; i < wargc; ++i) {
                const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
                std::string s(static_cast<std::size_t>(n > 0 ? n - 1 : 0), '\0');
                if (n > 0) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), n, nullptr, nullptr);
                args_utf8.push_back(std::move(s));
            }
            LocalFree(wargv);
        }
    }
    if (!args_utf8.empty()) {
        argc = static_cast<int>(args_utf8.size());
        // argv 指针在本函数内存活（args_utf8 生命周期覆盖）。
        static std::vector<char*> ptrs;
        ptrs.clear();
        for (auto& s : args_utf8) ptrs.push_back(s.data());
        argv = ptrs.data();
    }
#endif
    if (argc < 3) {
        std::fprintf(stderr, "usage: epub_audit <corpus_dir> <out_dir> [--scripts-only] [--limit N] [--chapters N]\n");
        return 2;
    }
    const fs::path corpus = fs::path(bookutil::os_path(argv[1]));
    const fs::path outdir = fs::path(bookutil::os_path(argv[2]));
    bool scripts_only = false;
    int limit = 0, max_chapters = 0;
    for (int i = 3; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--scripts-only")) scripts_only = true;
        else if (!std::strcmp(argv[i], "--limit") && i + 1 < argc) limit = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--chapters") && i + 1 < argc) max_chapters = std::atoi(argv[++i]);
    }
    std::error_code ec;
    fs::create_directories(outdir, ec);

    std::vector<fs::path> books;
    for (auto it = fs::recursive_directory_iterator(corpus, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file()) continue;
        auto ext = it->path().extension().string();
        for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".epub") books.push_back(it->path());
    }
    std::sort(books.begin(), books.end());
    if (limit > 0 && static_cast<int>(books.size()) > limit) books.resize(static_cast<std::size_t>(limit));
    std::fprintf(stderr, "[audit] %zu epubs under %s\n", books.size(), corpus.string().c_str());

    auto metrics = render::create_skia_metrics();
    auto target = render::create_skia_target(800, 1000);
    AuditContainer container(metrics.get(), target.get(), 800, 1000);
    // 图片字节：按解析后的包内绝对路径取（容器已把相对 src 解析为 abs）。
    std::shared_ptr<Book> cur_book;
    target->set_image_provider([&](const std::string& url) -> std::vector<std::uint8_t> {
        if (!cur_book) return {};
        return cur_book->get_binary("", url);
    });

    std::ofstream rows(outdir / "audit_rows.txt", std::ios::binary);
    std::vector<BookResult> results;
    int idx = 0;
    for (const auto& bp : books) {
        ++idx;
        BookResult r;
        const auto u8 = bp.u8string();
        const std::string utf8(reinterpret_cast<const char*>(u8.c_str()), u8.size());
        {
            const auto relu8 = fs::relative(bp, corpus, ec).u8string();
            r.rel.assign(reinterpret_cast<const char*>(relu8.c_str()), relu8.size());
        }
        if (ec) r.rel = utf8;

        auto t0 = Clock::now();
        auto book = BookFactory::create(utf8);
        if (!book) {
            r.load_err = "factory null";
        } else {
            r.load_ok = book->load(utf8);
            r.load_ms = ms_since(t0);
            if (!r.load_ok) {
                r.load_err = book->get_error();
                r.load_kind = static_cast<int>(book->load_error_kind());
            }
        }
        if (!r.load_ok) {
            std::fprintf(stderr, "[%d/%zu] LOAD-FAIL %s (%s)\n", idx, books.size(),
                         r.rel.c_str(), r.load_err.c_str());
            results.push_back(std::move(r));
            continue;
        }

        cur_book = book;
        container.set_book(book);
        container.reset_book_state();
        target->clear_image_cache();   // 换书清图片解码缓存（防跨书累积）
        // 统计按书清零（容器复用，累计值会串书）。
        container.css_requests = container.css_hits = 0;
        container.font_faces = container.font_urls = 0;
        container.font_registered = container.font_failed = 0;
        container.css_miss_names.clear();
        container.font_fail_names.clear();
        auto& spine = book->get_spine();
        r.spine = static_cast<int>(spine.size());
        const int nchap = (max_chapters > 0)
            ? std::min(max_chapters, static_cast<int>(spine.size()))
            : static_cast<int>(spine.size());

        for (int ci = 0; ci < nchap; ++ci) {
            const auto cc = book->get_content(spine[static_cast<std::size_t>(ci)].href);
            if (cc.html.empty()) { ++r.empty_chapters; continue; }
            container.set_base(cc.base_dir);
            const bool scripted = has_script_tag(cc.html);
            if (scripts_only && !scripted) continue;
            ++r.chapters_done;
            if (scripted) ++r.script_chapters;

            auto tl = Clock::now();
            auto doc = litehtml::document::createFromString(
                { cc.html.c_str(), litehtml::encoding::utf_8 },
                &container, litehtml::master_css);
            if (!doc) { ++r.empty_chapters; continue; }
            doc->render(600);
            const double lms = ms_since(tl);
            r.layout_ms_total += lms;
            r.layout_ms_max = std::max(r.layout_ms_max, lms);
            if (static_cast<float>(doc->height()) <= 1.0f) ++r.zero_height;

            if (scripted) {
                auto tj = Clock::now();
                srjs2::RunOptions ro;
                ro.resolver = [book, base = cc.base_dir](const std::string& href, std::string& out) {
                    out = book->get_string(book->resolve_path(base, href));
                    return !out.empty();
                };
                srjs2::RunResult jr;
                const bool ran = srjs2::run_and_persist(doc.get(), cc.html, ro, &jr);
                if (ran) {
                    ++r.script_ran;
                    r.script_tags += jr.scripts;
                    if (jr.dirty) {
                        ++r.script_dirty;
                        srjs2::reflow(doc.get());
                        doc->render(600);
                    }
                    if (!jr.error.empty()) {
                        ++r.script_err_chapters;
                        if (r.script_errors.size() < 6)
                            r.script_errors.push_back(
                                spine[static_cast<std::size_t>(ci)].href + " :: " + jr.error);
                    }
                }
                r.js_ms_total += ms_since(tj);
                srjs2::drop(doc.get());
            }
        }
        r.css_requests = container.css_requests;
        r.css_hits = container.css_hits;
        r.css_miss = container.css_miss_names;
        r.font_faces = container.font_faces;
        r.font_urls = container.font_urls;
        r.font_ok = container.font_registered;
        r.font_fail = container.font_failed;
        r.font_fail_names = container.font_fail_names;
        cur_book.reset();
        container.set_book(nullptr);

        std::fprintf(stderr, "[%d/%zu] %s | spine=%d js=%d/%d err=%d css=%d/%d font=%d/%d\n",
                     idx, books.size(), r.rel.c_str(), r.spine, r.script_ran,
                     r.script_chapters, r.script_err_chapters, r.css_hits, r.css_requests,
                     r.font_ok, r.font_urls);
        results.push_back(std::move(r));
    }

    // 机器可读行
    for (const auto& r : results) {
        rows << "BOOK | rel=" << sanitize(r.rel)
             << " | load_ok=" << (r.load_ok ? 1 : 0)
             << " | load_kind=" << r.load_kind
             << " | load_err=" << sanitize(r.load_err)
             << " | load_ms=" << r.load_ms
             << " | spine=" << r.spine
             << " | chapters=" << r.chapters_done
             << " | empty=" << r.empty_chapters
             << " | zero_h=" << r.zero_height
             << " | script_ch=" << r.script_chapters
             << " | script_ran=" << r.script_ran
             << " | script_tags=" << r.script_tags
             << " | script_dirty=" << r.script_dirty
             << " | script_err_ch=" << r.script_err_chapters
             << " | css_req=" << r.css_requests
             << " | css_hit=" << r.css_hits
             << " | font_faces=" << r.font_faces
             << " | font_urls=" << r.font_urls
             << " | font_ok=" << r.font_ok
             << " | font_fail=" << r.font_fail
             << " | layout_total_ms=" << r.layout_ms_total
             << " | layout_max_ms=" << r.layout_ms_max
             << " | js_ms=" << r.js_ms_total
             << "\n";
        for (const auto& e : r.script_errors)
            rows << "JSERR | rel=" << sanitize(r.rel) << " | " << sanitize(e) << "\n";
        for (const auto& m : r.css_miss)
            rows << "CSSMISS | rel=" << sanitize(r.rel) << " | " << sanitize(m) << "\n";
        for (const auto& f : r.font_fail_names)
            rows << "FONTFAIL | rel=" << sanitize(r.rel) << " | " << sanitize(f) << "\n";
    }
    rows.close();

    // 汇总
    int n = static_cast<int>(results.size());
    int load_fail = 0, js_books = 0, js_err_books = 0, css_miss_books = 0, font_fail_books = 0;
    int js_ch = 0, js_ran = 0, js_err_ch = 0, css_req = 0, css_hit = 0;
    int font_urls = 0, font_ok = 0, font_fail = 0, zero_h = 0;
    double layout_total = 0, js_total = 0, load_total = 0;
    for (const auto& r : results) {
        if (!r.load_ok) { ++load_fail; continue; }
        if (r.script_chapters > 0) ++js_books;
        if (r.script_err_chapters > 0) ++js_err_books;
        if (!r.css_miss.empty()) ++css_miss_books;
        if (r.font_fail > 0) ++font_fail_books;
        js_ch += r.script_chapters; js_ran += r.script_ran; js_err_ch += r.script_err_chapters;
        css_req += r.css_requests; css_hit += r.css_hits;
        font_urls += r.font_urls; font_ok += r.font_ok; font_fail += r.font_fail;
        zero_h += r.zero_height;
        layout_total += r.layout_ms_total; js_total += r.js_ms_total; load_total += r.load_ms;
    }
    std::ofstream sum(outdir / "audit_summary.txt", std::ios::binary);
    sum << "books=" << n << " load_fail=" << load_fail << "\n"
        << "script_books=" << js_books << " script_err_books=" << js_err_books << "\n"
        << "script_chapters=" << js_ch << " script_ran=" << js_ran
        << " script_err_chapters=" << js_err_ch << "\n"
        << "css_requests=" << css_req << " css_hits=" << css_hit
        << " css_miss_books=" << css_miss_books << "\n"
        << "font_urls=" << font_urls << " font_ok=" << font_ok
        << " font_fail=" << font_fail << " font_fail_books=" << font_fail_books << "\n"
        << "zero_height_chapters=" << zero_h << "\n"
        << "load_total_ms=" << load_total << " layout_total_ms=" << layout_total
        << " js_total_ms=" << js_total << "\n";
    sum.close();
    std::fprintf(stderr, "[audit] done. rows=%s\n", (outdir / "audit_rows.txt").string().c_str());
    return 0;
}