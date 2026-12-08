// ============================================================
// test_linux_book_smoke.cpp —— batch16 Linux L0 带书冒烟驱动（tests/**，源码零改动）
//
// 背景：Linux app_wx（wx_main_linux + wx_portable_host）当前无任何开书入口
// （无菜单/Ctrl+O/命令行/拖放绑定，ui_portable::open_book 导出但无人调用），
// GUI 级带书冒烟被阻塞（遗留，见 docs/reports/batch16-linux-l0-smoke.md）。
//
// 本驱动复用 build-linux 产物（libcore.a = Book 层全量 TU + app_wx 的
// render/SimpleReader 编译对象），走与 app_wx 画布完全相同的渲染链：
//   BookFactory::create → Book::load → get_string(spine) → litehtml 排版
//   → 容器 load_image/get_binary（stb/lunasvg 解码）→ SkiaRenderTarget
//   → save_png。
// PDFBook 的 pdfium 为运行期 dlopen（exe 同目录 libpdfium.so，部署形态 1），
// 驱动 exe 置于 build-linux/ 与 app_wx 同目录，命中同一搜索逻辑。
// PDF_DEBUG=1 时 PDFBook 向 stderr 打印符号解析清单。
// 用法：test_linux_book_smoke [testdata_dir] [out_dir]
// ============================================================
#include "../Render/HeadlessRenderer.h"
#include "../Render/SkiaBackend.h"
#include "../Book/BookFactory.h"
#include "../Book/Book.h"
#include "../App/AppSettings.h"

#include <stb_image.h>
#include <lunasvg.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

AppSettings g_cfg;

namespace fs = std::filesystem;

// ---------------- 驱动侧容器：镜像 ui/wx_portable_host.cpp 的 PortableContainer ----------------
// 图像三方法（load_image/get_image_size/draw_image）逐行对齐生产 GUI 代码；
// 其余 document_container 纯虚与 render/HeadlessRenderer.cpp 的 HeadlessDocContainer 一致。
class SmokeContainer final : public litehtml::document_container {
public:
    SmokeContainer(render::IMetrics* m, render::IRenderTarget* rt, int w, int h)
        : m_(m), rt_(rt), w_(w), h_(h) {}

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
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_text(hFont, text, color, pos);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return m_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override {
        return static_cast<litehtml::pixel_t>(g_cfg.font_size);
    }
    const char* get_default_font_name() const override { return g_cfg.default_font_name.c_str(); }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_list_marker(marker);
    }

    struct DecodedImg {
        int w = 0;
        int h = 0;
        std::vector<std::uint8_t> rgba;
    };

    void load_image(const char* src, const char* baseurl, bool /*redraw*/) override {
        std::fprintf(stderr, "[smoke] load_image src=\"%s\" base=\"%s\"\n", src ? src : "(null)", baseurl ? baseurl : "(null)");
        if (!src || !*src || !book_) return;
        const std::string base = (baseurl && *baseurl) ? baseurl : book_->get_current_dir();
        const std::string key = base + "|" + src;
        if ((img_cache_.find(key) != img_cache_.end())) return;

        auto bin = book_->get_binary(base, src);
        std::fprintf(stderr, "[smoke] get_binary -> %zu bytes\n", bin.size());
        if (!bin.empty() && dump_dir_) {
            // 位图原样落盘（pdfium/DjVu 解码产物证据），文件名按调用序编号
            static int seq = 0;
            const std::string p = *dump_dir_ + "/rawimg_" + std::to_string(++seq) + ".png";
            std::FILE* f = std::fopen(p.c_str(), "wb");
            if (f) { std::fwrite(bin.data(), 1, bin.size(), f); std::fclose(f);
                     std::fprintf(stderr, "[smoke] raw image dumped: %s\n", p.c_str()); }
        }
        DecodedImg img;
        if (!bin.empty()) {
            std::string low = src;
            for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (low.size() >= 4 && low.compare(low.size() - 4, 4, ".svg") == 0) {
                if (auto doc = lunasvg::Document::loadFromData(reinterpret_cast<const char*>(bin.data()), bin.size())) {
                    auto bmp = doc->renderToBitmap();
                    if (bmp.valid() && bmp.width() > 0 && bmp.height() > 0) {
                        img.w = static_cast<int>(bmp.width());
                        img.h = static_cast<int>(bmp.height());
                        const std::size_t bytes = static_cast<std::size_t>(img.w) * img.h * 4;
                        img.rgba.assign(bmp.data(), bmp.data() + bytes);
                    }
                }
            } else {
                int w = 0, h = 0, comp = 0;
                unsigned char* data = stbi_load_from_memory(bin.data(), static_cast<int>(bin.size()), &w, &h, &comp, 4);
                std::fprintf(stderr, "[smoke] stb decode w=%d h=%d comp=%d reason=\"%s\"\n",
                             w, h, comp, stbi_failure_reason() ? stbi_failure_reason() : "-");
                if (data && w > 0 && h > 0) {
                    img.w = w;
                    img.h = h;
                    img.rgba.assign(data, data + static_cast<std::size_t>(w) * h * 4);
                }
                if (data) stbi_image_free(data);
            }
        }
        img_cache_.emplace(key, std::move(img));
    }

    void get_image_size(const char* src, const char* baseurl, litehtml::size& sz) override {
        sz = { 0, 0 };
        std::fprintf(stderr, "[smoke] get_image_size src=\"%s\"\n", src ? src : "(null)");
        if (!src || !*src || !book_) return;
        const std::string base = (baseurl && *baseurl) ? baseurl : book_->get_current_dir();
        const std::string key = base + "|" + src;
        auto it = img_cache_.find(key);
        if (it == img_cache_.end()) {
            load_image(src, baseurl, false);
            it = img_cache_.find(key);
        }
        if (it != img_cache_.end()) {
            sz.width = static_cast<litehtml::pixel_t>(it->second.w);
            sz.height = static_cast<litehtml::pixel_t>(it->second.h);
        }
    }

    void draw_image(litehtml::uint_ptr, const litehtml::background_layer& layer,
                    const std::string& url, const std::string& base_url,
                          const litehtml::clipping* /*clip*/) override {
        if (url.empty() || !book_) return;
        const std::string base = !base_url.empty() ? base_url : book_->get_current_dir();
        const std::string key = base + "|" + url;
        auto it = img_cache_.find(key);
        if (it == img_cache_.end() || it->second.w <= 0 || it->second.h <= 0 || it->second.rgba.empty())
            return;
        rt_->draw_image_rgba(
            static_cast<float>(layer.border_box.x),
            static_cast<float>(layer.border_box.y),
            static_cast<float>(layer.border_box.width),
            static_cast<float>(layer.border_box.height),
            it->second.rgba.data(),
            static_cast<std::size_t>(it->second.w) * 4,
            it->second.h);
    }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color,
                          const litehtml::clipping* /*clip*/) override {
        rt_->fill_rect(static_cast<float>(layer.border_box.x),
                       static_cast<float>(layer.border_box.y),
                       static_cast<float>(layer.border_box.width),
                       static_cast<float>(layer.border_box.height), color);
    }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::linear_gradient& g,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_linear_gradient(g, layer);
    }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::radial_gradient& g,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_radial_gradient(g, layer);
    }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                             const litehtml::background_layer::conic_gradient& g,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_conic_gradient(g, layer);
    }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders& borders,
                      const litehtml::position& draw_pos, bool root,
                          const litehtml::clipping* /*clip*/) override {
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
        if (!book_ || !g_cfg.enableCSS) return;
        const std::string base = baseurl.empty() ? book_->get_current_dir() : baseurl;
        auto bin = book_->get_binary(base, url);
        if (!bin.empty()) text.assign(bin.begin(), bin.end());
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
        language = "zh";
        culture = "CN";
    }

    void set_book(std::shared_ptr<Book> b) { book_ = std::move(b); img_cache_.clear(); }
    void set_dump_dir(const std::string* p) { dump_dir_ = p; }

private:
    render::IMetrics* m_;
    render::IRenderTarget* rt_;
    std::shared_ptr<Book> book_;
    std::unordered_map<std::string, DecodedImg> img_cache_;
    const std::string* dump_dir_ = nullptr;
    int w_, h_;
};

// ---------------- 单格式冒烟 ----------------
// 返回 0=PASS 1=FAIL 2=SKIP（跳过不计失败）
static int smoke_one(const char* label, const fs::path& book_file, const fs::path& png_out,
                     int width_px, int max_height_px) {
    std::error_code ec;
    if (!fs::exists(book_file, ec)) {
        std::cout << "[SKIP] " << label << " (" << book_file.string() << " 不存在)\n";
        return 2;
    }

    // 与 ui_portable::open_book 同一入口：BookFactory::create → load（UTF-8 窄路径）
    const auto u8 = book_file.generic_u8string();
    const std::string book_u8(reinterpret_cast<const char*>(u8.data()), u8.size());
    auto b = BookFactory::create(book_u8);
    if (!b) {
        std::cout << "[FAIL] " << label << ": BookFactory::create=nullptr\n";
        return 1;
    }
    if (!b->load(book_u8)) {
        std::cout << "[FAIL] " << label << ": load err=\"" << b->get_error() << "\"\n";
        return 1;
    }

    const auto& spine = b->get_spine();
    std::cout << "[INFO] " << label << " title=\"" << b->get_title()
              << "\" author=\"" << b->get_author()
              << "\" version=\"" << b->get_version()
              << "\" spine=" << spine.size()
              << " paged=" << (b->is_paged() ? 1 : 0) << "\n";
    for (int i = 0; i < std::min<int>(3, static_cast<int>(spine.size())); ++i) {
        std::cout << "[INFO] " << label << " spine[" << i << "] href=\"" << spine[static_cast<size_t>(i)].href
                  << "\" name=\"" << b->get_chapter_name_by_id(i) << "\"\n";
    }
    if (spine.empty()) {
        std::cout << "[FAIL] " << label << ": spine 为空\n";
        return 1;
    }

    const std::string html = [&] {
        // spine[0] 可能是空白封面占位页：前 8 章取 HTML 最大者（内容章）
        const int scan = std::min<int>(8, static_cast<int>(spine.size()));
        int best = 0;
        size_t best_sz = 0;
        for (int i = 0; i < scan; ++i) {
            const size_t sz = b->get_string(spine[static_cast<size_t>(i)].href).size();
            if (sz > best_sz) { best_sz = sz; best = i; }
        }
        std::cout << "[INFO] " << label << " 选 spine[" << best << "] html_bytes=" << best_sz << "\n";
        return b->get_string(spine[static_cast<size_t>(best)].href);
    }();
    std::cout << "[INFO] " << label << " chapter0 html_bytes=" << html.size() << "\n";
    if (html.empty()) {
        std::cout << "[FAIL] " << label << ": get_string(spine[0]) 为空\n";
        return 1;
    }

    // 与 app_wx 画布同一渲染链（SkiaBackend + litehtml + 书内图像解码）
    auto metrics = render::create_skia_metrics();
    auto target = render::create_skia_target(width_px, max_height_px);
    SmokeContainer container(metrics.get(), target.get(), width_px, max_height_px);
    container.set_book(b);
    const std::string dump_dir = png_out.parent_path().string();
    container.set_dump_dir(&dump_dir);

    const std::string user_css =
        "body{font-size:" + std::to_string(g_cfg.font_size) + "px;line-height:" +
        std::to_string(g_cfg.line_height) + ";margin:16px;}";
    auto doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 },
        &container, litehtml::master_css, user_css);
    if (!doc) {
        std::cout << "[FAIL] " << label << ": litehtml document::createFromString=nullptr\n";
        return 1;
    }
    const int layout_w = std::max(200, std::min(width_px, g_cfg.document_width));
    doc->render(static_cast<litehtml::pixel_t>(layout_w));
    const int doc_h = std::clamp(
        static_cast<int>(static_cast<float>(doc->height()) + 16.0f), 1, max_height_px);

    target->begin(width_px, doc_h);
    target->clear_background({ 255, 255, 255, 255 });
    litehtml::position clip{ 0, 0, static_cast<float>(width_px), static_cast<float>(doc_h) };
    doc->draw(0, 0, 0, &clip);
    target->end();

    fs::create_directories(png_out.parent_path(), ec);
    if (!target->save_png(png_out.string())) {
        std::cout << "[FAIL] " << label << ": save_png " << png_out.string() << "\n";
        return 1;
    }
    std::cout << "[PASS] " << label << ": 渲染 " << png_out.string()
              << " (" << width_px << "x" << doc_h << ")\n";
    return 0;
}

int main(int argc, char** argv) {
    const fs::path td = argc > 1 ? fs::path(argv[1])
                                 : fs::path("data");
    const fs::path out = argc > 2 ? fs::path(argv[2])
                                  : fs::path("output/batch16");
    std::cout << "testdata: " << td.string() << "\n  outputs: " << out.string() << "\n";

    int fails = 0;
    // 1. EPUB（文本层：章节 HTML + 图像）
    fails += smoke_one("EPUB",
                       td / "PRINCIPLES OF GEOLOGY - Charles Lyell.epub",
                       out / "linux_epub_ch1.png", 900, 1600);
    // 2. PDF（pdfium dlopen + 页位图渲染；PDF_DEBUG=1 打印解析清单）
    fails += smoke_one("PDF",
                       td / "Robin Williams Design Workshop, - Robin Williams.pdf",
                       out / "linux_pdf_page1.png", 900, 1600);
    // 3. DjVu（扫描/文本层观察）
    fails += smoke_one("DJVU",
                       td / "All the Mathematics You Missed - Garrity T.A., Pedersen L. -.djvu",
                       out / "linux_djvu_page1.png", 900, 1600);

    std::cout << (fails == 0 ? "SMOKE_RESULT: ALL PASS" : "SMOKE_RESULT: FAILURES=") << fails << "\n";
    return fails == 0 ? 0 : 1;
}
