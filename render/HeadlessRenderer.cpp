#include "HeadlessRenderer.h"
#include "SoftwareBackend.h"

#include <algorithm>
#include <memory>

namespace render {

namespace {

class HeadlessDocContainer final : public litehtml::document_container {
public:
    HeadlessDocContainer(IMetrics* m, IRenderTarget* rt, int w, int h)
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
    void load_image(const char*, const char*, bool) override {}
    void get_image_size(const char*, const char*, litehtml::size& sz) override { sz = { 0, 0 }; }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer&,
                    const std::string&, const std::string&) override {}
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color) override {
        rt_->fill_rect(static_cast<float>(layer.border_box.x),
                       static_cast<float>(layer.border_box.y),
                       static_cast<float>(layer.border_box.width),
                       static_cast<float>(layer.border_box.height), color);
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
    IRenderTarget* rt_;
    int w_, h_;
};

} // namespace

namespace {

// 排版 + 绘制 + 导出的公共路径；PPM/PNG 仅在最后一步落盘格式不同。
bool render_html_impl(const std::string& html,
                      const std::string& out_path,
                      bool want_png,
                      int width_px,
                      int max_height_px)
{
    if (html.empty() || out_path.empty() || width_px <= 0 || max_height_px <= 0)
        return false;

    auto metrics = create_software_metrics();
    auto target = create_software_target(width_px, max_height_px);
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
                        int max_height_px)
{
    return render_html_impl(html, out_ppm, false, width_px, max_height_px);
}

bool render_html_to_png(const std::string& html,
                        const std::string& out_png,
                        int width_px,
                        int max_height_px)
{
    return render_html_impl(html, out_png, true, width_px, max_height_px);
}

} // namespace render
