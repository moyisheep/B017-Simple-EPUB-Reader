#include "HeadlessRenderer.h"
#include "LitehtmlClip.h"
#include "LitehtmlContainerBase.h"
#include "../Engine/DataUri.h"
#include "SdlBackend.h"
#include "SdlMetrics.h"

#include "../Platform/Platform.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace render {

namespace {

// 持具体后端类型（get_image 图片通道为后端扩展，不在 IRenderTarget 冻结接口上）。
// 模板化以同构支持 SkiaRenderTarget（get_image/save_png/save_ppm 具体类型面，
// ImageT 形状一致）。
template <class BackendT, class ImageT>
class HeadlessDocContainerT final : public render::LitehtmlContainerBase {
public:
    HeadlessDocContainerT(IMetrics* m, BackendT* rt, int w, int h,
                          std::string language, std::string culture)
        : m_(m), rt_(rt), w_(w), h_(h),
          language_(std::move(language)), culture_(std::move(culture)) {}

    litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                   const litehtml::document*,
                                   litehtml::font_metrics* fm) override {
        return m_->create_font(descr, fm);
    }
    void delete_font(litehtml::uint_ptr hFont) override { m_->delete_font(hFont); }
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override {
        return m_->text_width(text, hFont);
    }
    void draw_text(litehtml::uint_ptr, const char* text, const litehtml::draw_text_opt& opt) override {
        render::ScopedClip clip_scope(rt_, opt.clip);
        rt_->draw_text(opt.font, text, opt.color, opt.pos);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return m_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override { return m_->get_default_font_size(); }
    const char* get_default_font_name() const override { return m_->get_default_font_name(); }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker,
                          const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        rt_->draw_list_marker(marker);
    }
    // 图片三回调接线：字节由 provider 注入，解码/缓存在 SkiaRenderTarget（get_image），
    // 绘制走 IRenderTarget::draw_image cover-fit。
    // 上游 97a0c1ba 起图片走 id（load_image 返回 id，尺寸/绘制收 id）；键仍是 "base|src"，
    // 解码缓存照旧在 rt_->get_image(key)。id 表在 LitehtmlContainerBase（锁内取值）。
    litehtml::uint_ptr load_image(const std::string& src, const std::string& baseurl,
                                  bool /*redraw_on_ready*/) override {
        if (src.empty()) return 0;
        const std::string key = make_image_key(src, baseurl);
        // 预热解码缓存（离屏同步，无异步通道）；失败静默（get_image 占位防重拉）。
        // 离屏图片提供者按「解析后的 URL」索引（测试与产线同口径），复合键只用于 id 映射。
        (void)rt_->get_image(src);
        return register_image(key);
    }

    void get_image_size(litehtml::uint_ptr id, litehtml::size& sz) override {
        sz = { 0, 0 };
        const std::string key = image_key(id);
        if (key.empty()) return;
        if (const ImageT* im = rt_->get_image(key_src(key)))
            sz = { litehtml::pixel_t(static_cast<float>(im->width)),
                   litehtml::pixel_t(static_cast<float>(im->height)) };
    }

    void draw_image(litehtml::uint_ptr, const litehtml::background_layer& layer, litehtml::uint_ptr id,
                    const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        const std::string key = image_key(id);
        if (key.empty()) return;
        const std::string src = key_src(key);
        if (const ImageT* im = rt_->get_image(src))
            rt_->draw_image(layer, src, im->rgba.data(),
                            static_cast<std::size_t>(im->width) * 4, im->width, im->height);
    }
    // 原生内联 SVG：离屏快照/测试同口径走 LitehtmlContainerBase。
    render::IRenderTarget* svg_target() override { return rt_; }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color,
                         const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        // M-2：经 IRenderTarget 同名原语（软件实现仍按 border_box 矩形填充）
        rt_->draw_solid_fill(layer, color);
    }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::linear_gradient& g,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        rt_->draw_linear_gradient(g, layer);
    }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::radial_gradient& g,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        rt_->draw_radial_gradient(g, layer);
    }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                             const litehtml::background_layer::conic_gradient& g,
                             const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        rt_->draw_conic_gradient(g, layer);
    }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders& borders,
                      const litehtml::position& draw_pos, bool root,
                      const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        rt_->draw_borders(borders, draw_pos, root);
    }
    // CSS box-shadow：基类默认实现是空函数，不接线就等于「解析了但从不绘制」——离屏渲染
    // （对照图、golden）会系统性地看不到阴影，判读时极易误判成「引擎不支持 box-shadow」。
    void draw_box_shadow(litehtml::uint_ptr, const litehtml::position& box,
                         const litehtml::border_radiuses& radius,
                         const litehtml::shadow_paint& shadow,
                         const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        rt_->draw_box_shadow(box, radius, shadow);
    }
    void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position& pos,
                              const litehtml::web_color& color,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        const float s = std::max(2.0f, std::min(static_cast<float>(pos.width), static_cast<float>(pos.height)) * 0.22f);
        rt_->fill_rect(static_cast<float>(pos.x) + (static_cast<float>(pos.width) - s * 2.0f) * 0.5f,
                       static_cast<float>(pos.y) + (static_cast<float>(pos.height) - s) * 0.5f,
                       s * 2.0f, s, color);
    }
    void draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position& pos,
                              const litehtml::web_color& color,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        const float inset = std::max(2.0f, static_cast<float>(pos.width) * 0.22f);
        rt_->fill_rect(static_cast<float>(pos.x) + inset,
                       static_cast<float>(pos.y) + inset,
                       static_cast<float>(pos.width) - inset * 2.0f,
                       static_cast<float>(pos.height) - inset * 2.0f, color);
    }
    void set_caption(const char*) override {}
    void set_base_url(const char*) override {}
    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
    void on_anchor_click(const char*, const litehtml::element::ptr&) override {}
    void on_mouse_event(const litehtml::element::ptr&, litehtml::mouse_event) override {}
    void set_cursor(const char*) override {}
    void import_css(std::string&, const std::string&, std::string&) override {}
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
        // P2-14：语言/地区由调用方参数化注入（默认 zh/CN 兼容历史行为），
        // 不再在容器内硬编码。
        language = language_;
        culture = culture_;
    }

private:
    IMetrics* m_;
    BackendT* rt_;
    int w_, h_;
    std::string language_;
    std::string culture_;
};

// 后端无关：get_image/save_png 已提升进 IRenderTarget，模板用抽象面 + DecodedImage。
using HeadlessDocContainer = HeadlessDocContainerT<IRenderTarget, DecodedImage>;

} // namespace

namespace {

// 排版 + 绘制 + 导出的公共路径；PPM/PNG 仅在最后一步落盘格式不同。
// SoftwareBackend 退役后固定 Skia；backend 形参保留兼容但忽略。
bool render_html_impl(const std::string& html,
                      const std::string& out_path,
                      bool want_png,
                      int width_px,
                      int max_height_px,
                      const image_bytes_provider& provider,
                      HeadlessBackend backend,
                      const std::string& language,
                      const std::string& culture)
{
    if (html.empty() || out_path.empty() || width_px <= 0 || max_height_px <= 0)
        return false;

    // P2-14：解析语言/地区（空 language 跟随系统；默认 zh/CN 兼容）。
    const auto [lang, cult] = resolve_headless_language(language, culture);

    // 后端中性工厂（Skia/SDL 经 SR_BACKEND/编译宏选择）；backend 形参保留兼容但忽略。
    auto metrics = create_metrics();
    auto target = create_target(width_px, max_height_px);
    (void)backend;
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
    HeadlessDocContainer container(metrics.get(), target.get(), width_px, max_height_px,
                                   lang, cult);

    auto doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 }, &container, litehtml::master_css);
    if (!doc) return false;

    doc->render(static_cast<litehtml::pixel_t>(width_px));
    const int doc_h = std::clamp(
        static_cast<int>(static_cast<float>(doc->height()) + 16.0f),
        1, max_height_px);

    target->begin(width_px, doc_h, false);
    target->clear_background({ 255, 255, 255, 255 });
    litehtml::position clip{ 0, 0, static_cast<float>(width_px), static_cast<float>(doc_h) };
    doc->draw(0, 0, 0, &clip);
    target->end();

    return want_png ? target->save_png(out_path) : target->save_ppm(out_path);
}

} // namespace

double measure_html_height(const std::string& html,
                           int width_px,
                           const image_bytes_provider& provider,
                           const std::string& language,
                           const std::string& culture)
{
    if (html.empty() || width_px <= 0) return 0.0;

    const auto [lang, cult] = resolve_headless_language(language, culture);
    auto metrics = create_metrics();
    // 高度未知前先给一个足够大的上限；这里只看排版结果，不落盘。
    auto target = create_target(width_px, 1);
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
    HeadlessDocContainer container(metrics.get(), target.get(), width_px, 1, lang, cult);

    auto doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 }, &container, litehtml::master_css);
    if (!doc) return 0.0;

    doc->render(static_cast<litehtml::pixel_t>(width_px));
    // 与 render_html_impl 同口径补 16px 余量，保证两条路算出来的"章高"可比。
    return static_cast<double>(doc->height()) + 16.0;
}

std::pair<std::string, std::string> resolve_headless_language(const std::string& language,
                                                               const std::string& culture)
{
    // P2-14：显式 language 优先（culture 缺省补 CN）；空 language 跟随系统 UI 语言。
    if (!language.empty()) {
        return { language, culture.empty() ? std::string("CN") : culture };
    }
    if (plat::system_lang_is_zh()) {
        return { "zh", culture.empty() ? std::string("CN") : culture };
    }
    return { "en", culture.empty() ? std::string("US") : culture };
}

bool render_html_to_ppm(const std::string& html,
                        const std::string& out_ppm,
                        int width_px,
                        int max_height_px,
                        const image_bytes_provider& provider,
                        HeadlessBackend backend,
                        const std::string& language,
                        const std::string& culture)
{
    return render_html_impl(html, out_ppm, false, width_px, max_height_px, provider,
                            backend, language, culture);
}

bool render_html_to_png(const std::string& html,
                        const std::string& out_png,
                        int width_px,
                        int max_height_px,
                        const image_bytes_provider& provider,
                        HeadlessBackend backend,
                        const std::string& language,
                        const std::string& culture)
{
    return render_html_impl(html, out_png, true, width_px, max_height_px, provider,
                            backend, language, culture);
}

} // namespace render
