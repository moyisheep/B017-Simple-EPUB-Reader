#include "headless_renderer.h"
#include "math_layout.h"
#include "software_backend.h"
#if defined(SR_RENDER_BACKEND_SKIA)
// 注：HeadlessRenderer.cpp 与 SoftwareBackend.h 同目录，引号包含先命中 render/
// 真身而非 skia_shim 转发头，故 skia 模式下须显式包含 SkiaBackend.h
//（create_skia_target 声明所在）。
#include "skia_backend.h"
#include "skia_metrics.h"
#endif

#include <algorithm>
#include <memory>

namespace render {

namespace {

// 持具体后端类型（batch22：get_image 图片通道为后端扩展，不在 IRenderTarget 冻结
// 接口上——D2D 侧走容器自身位图缓存）。batch26：模板化以同构支持 SkiaRenderTarget
//（get_image/save_png/save_ppm 与 SoftwareRenderTarget 同签名，ImageT 形状一致）。
template <class BackendT, class ImageT>
class HeadlessDocContainerT final : public litehtml::document_container {
public:
    HeadlessDocContainerT(IMetrics* m, BackendT* rt, int w, int h)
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
                   litehtml::web_color color, const litehtml::position& pos) override {
        rt_->draw_text(hFont, text, color, pos);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return m_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override { return m_->get_default_font_size(); }
    const char* get_default_font_name() const override { return m_->get_default_font_name(); }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker) override {
        rt_->draw_list_marker(marker);
    }
    // batch22（batch7 缺口 #1）：图片三回调接线——字节由 provider 注入，解码/缓存
    // 在 SoftwareRenderTarget（get_image），绘制走 IRenderTarget::draw_image cover-fit。
    void load_image(const char* src, const char* /*baseurl*/, bool /*redraw_on_ready*/) override {
        // 预热解码缓存（离屏同步，无异步通道）；失败静默（get_image 占位防重拉）
        if (src && *src) (void)rt_->get_image(src);
    }
    void get_image_size(const char* src, const char* /*baseurl*/, litehtml::size& sz) override {
        sz = { 0, 0 };
        if (src && *src) {
            if (const ImageT* im = rt_->get_image(src))
                sz = { litehtml::pixel_t(static_cast<float>(im->width)),
                       litehtml::pixel_t(static_cast<float>(im->height)) };
        }
    }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer& layer,
                    const std::string& url, const std::string& /*base_url*/) override {
        if (url.empty()) return;
        if (const ImageT* im = rt_->get_image(url))
            rt_->draw_image(layer, url, im->rgba.data(),
                            static_cast<std::size_t>(im->width) * 4, im->width, im->height);
    }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color) override {
        // M-2：经 IRenderTarget 同名原语（软件实现仍按 border_box 矩形填充）
        rt_->draw_solid_fill(layer, color);
    }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::linear_gradient& g) override {
        rt_->draw_linear_gradient(g, layer);
    }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::radial_gradient& g) override {
        rt_->draw_radial_gradient(g, layer);
    }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                             const litehtml::background_layer::conic_gradient& g) override {
        rt_->draw_conic_gradient(g, layer);
    }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders& borders,
                      const litehtml::position& draw_pos, bool root) override {
        rt_->draw_borders(borders, draw_pos, root);
    }
    void set_caption(const char*) override {}
    void set_base_url(const char*) override {}
    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
    void on_anchor_click(const char*, const litehtml::element::ptr&) override {}
    void on_mouse_event(const litehtml::element::ptr&, litehtml::mouse_event) override {}
    void set_cursor(const char*) override {}
    void transform_text(std::string&, litehtml::text_transform) override {}
    void import_css(std::string&, const std::string&, std::string&) override {}
    void set_clip(const litehtml::position& pos, const litehtml::border_radiuses& bdr) override {
        rt_->push_clip(pos, bdr);
    }
    void del_clip() override { rt_->pop_clip(); }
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

private:
    IMetrics* m_;
    BackendT* rt_;
    int w_, h_;
};

#if defined(SR_RENDER_BACKEND_SKIA)
using HeadlessDocContainer = HeadlessDocContainerT<SkiaRenderTarget, SkiaDecodedImage>;
#else
using HeadlessDocContainer = HeadlessDocContainerT<SoftwareRenderTarget, DecodedImage>;
#endif

} // namespace

namespace {

// 排版 + 绘制 + 导出的公共路径；PPM/PNG 仅在最后一步落盘格式不同。
// batch26：backend 参数选择 Skia / Software（skia 模式下 Software 名义工厂经
// 转发头 shim 落到 SkiaBackend，两条分支同实现）。
bool render_html_impl(const std::string& html,
                      const std::string& out_path,
                      bool want_png,
                      int width_px,
                      int max_height_px,
                      const image_bytes_provider& provider,
                      HeadlessBackend backend)
{
    if (html.empty() || out_path.empty() || width_px <= 0 || max_height_px <= 0)
        return false;

    // 两个分支各自持有具体类型（set_image_provider/save_png/save_ppm 为具体类型
    // 方法，不在 IRenderTarget 接口上；skia 模式下本 TU 同目录引号包含命中的是
    // render/SoftwareBackend.h 真身而非 shim，无别名关系，不能共用声明）。
#if defined(SR_RENDER_BACKEND_SKIA)
    auto metrics = create_skia_metrics();
    auto target = create_skia_target(width_px, max_height_px);
    (void)backend;
#else
    (void)backend;   // software-only 构建忽略后端参数
    auto metrics = create_software_metrics();
    auto target = create_software_target(width_px, max_height_px);
#endif
    // 图片通道：先在包装层解析 data:<...>;base64,<payload>（数学栅格位图走内联 URI），
    // 非 data URI 再透传调用方注入的 provider（文件 / 内存表等）。
    image_bytes_provider provider_wrapped;
    if (provider) {
        provider_wrapped = [&provider](const std::string& url) -> std::vector<std::uint8_t> {
            std::vector<std::uint8_t> bytes;
            if (srmath::decode_data_uri(url, bytes)) return bytes;
            return provider(url);
        };
    } else {
        provider_wrapped = [](const std::string& url) -> std::vector<std::uint8_t> {
            std::vector<std::uint8_t> bytes;
            srmath::decode_data_uri(url, bytes);
            return bytes;
        };
    }
    target->set_image_provider(provider_wrapped);
    HeadlessDocContainer container(metrics.get(), target.get(), width_px, max_height_px);

    auto doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 }, &container, litehtml::master_css);
    if (!doc) return false;

    doc->render(static_cast<litehtml::pixel_t>(width_px));
    const int doc_h = std::clamp(
        static_cast<int>(static_cast<float>(doc->height()) + 16.0f),
        1, max_height_px);

    target->begin(width_px, doc_h);
    target->clear_background({ 255, 255, 255, 255 });
    litehtml::position clip{ 0, 0, static_cast<float>(width_px), static_cast<float>(doc_h) };
    doc->draw(0, 0, 0, &clip);
    target->end();

    return want_png ? target->save_png(out_path) : target->save_ppm(out_path);
}

} // namespace

bool render_html_to_ppm(const std::string& html,
                        const std::string& out_ppm,
                        int width_px,
                        int max_height_px,
                        const image_bytes_provider& provider,
                        HeadlessBackend backend)
{
    return render_html_impl(html, out_ppm, false, width_px, max_height_px, provider, backend);
}

bool render_html_to_png(const std::string& html,
                        const std::string& out_png,
                        int width_px,
                        int max_height_px,
                        const image_bytes_provider& provider,
                        HeadlessBackend backend)
{
    return render_html_impl(html, out_png, true, width_px, max_height_px, provider, backend);
}

} // namespace render
