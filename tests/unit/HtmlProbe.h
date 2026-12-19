// HtmlProbe.h —— CSS/HTML 特性用例共用的 litehtml 排版探针（测试专用头，不参与 app 构建）
//
// 设计约束：
//   * 只做「排版 + 几何读取」，不做绘制。视觉项交给 render::render_html_to_ppm + golden。
//   * 字体度量必须走 render::IMetrics（SkiaMetrics），否则行高/折行与真实渲染不一致。
//   * 图片用「登记尺寸」通道（add_fake_image），不落字节：替换元素几何只需 natural size。
//
// 用法：
//   render::SdlMetrics / create_sdl_metrics() 提供度量；Page::layout(html, 800) 之后
//   用 by_id()/rect() 读 litehtml 计算的 placement（float 像素），按 ±1 容差断言。
#pragma once

#include "../Render/LitehtmlContainerBase.h"
#include "../Render/RenderInterfaces.h"
#include "../Render/SdlMetrics.h"

#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace probe {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
};

inline bool near(float a, float b, float tol = 1.0f) { return std::fabs(a - b) <= tol; }

// litehtml 容器：字体/度量转发给 IMetrics，绘制全部空实现，图片按登记尺寸应答。
class Container final : public render::LitehtmlContainerBase {
public:
    explicit Container(render::IMetrics* metrics, int viewport_w = 800, int viewport_h = 600)
        : metrics_(metrics), viewport_w_(viewport_w), viewport_h_(viewport_h) {}

    void set_viewport(int w, int h) { viewport_w_ = w; viewport_h_ = h; }

    // 替换元素通道：只登记尺寸（<img src> 布局只需 natural size）。
    void add_fake_image(const std::string& url, int w, int h) { images_[url] = {w, h}; }

    // 绘制回调计数：用于断言「该画的东西确实被请求绘制」（视觉类用例的轻量证据）。
    int draw_calls = 0;

    struct Size { int w = 0, h = 0; };

    litehtml::uint_ptr create_font(const litehtml::font_description& descr, const litehtml::document*,
                                   litehtml::font_metrics* fm) override {
        return metrics_->create_font(descr, fm);
    }
    void delete_font(litehtml::uint_ptr hFont) override { metrics_->delete_font(hFont); }
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override {
        return metrics_->text_width(text, hFont);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return metrics_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override { return metrics_->get_default_font_size(); }
    const char* get_default_font_name() const override { return metrics_->get_default_font_name(); }

    void draw_text(litehtml::uint_ptr, const char*, litehtml::uint_ptr, litehtml::web_color,
                   const litehtml::position&, const litehtml::clipping*) override { ++draw_calls; }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker&,
                          const litehtml::clipping*) override { ++draw_calls; }
    void load_image(const char* src, const char*, bool) override {
        if (src) images_.emplace(src, Size{0, 0});
    }
    void get_image_size(const char* src, const char*, litehtml::size& sz) override {
        sz = {0, 0};
        if (!src) return;
        auto it = images_.find(src);
        if (it == images_.end()) return;
        sz.width = static_cast<litehtml::pixel_t>(it->second.w);
        sz.height = static_cast<litehtml::pixel_t>(it->second.h);
    }
    // litehtml 的 create_element 是纯虚：返回 nullptr 表示「用内置元素工厂」。
    // 探针只测排版几何，不需要 <math> 之类的自定义元素特化。
    litehtml::element::ptr create_element(const char*, const litehtml::string_map&,
                                          const std::shared_ptr<litehtml::document>&) override {
        return nullptr;
    }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer&, const std::string&,
                    const std::string&, const litehtml::clipping*) override { ++draw_calls; }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer&,
                         const litehtml::web_color&, const litehtml::clipping*) override { ++draw_calls; }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                              const litehtml::background_layer::linear_gradient&,
                              const litehtml::clipping*) override { ++draw_calls; }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                              const litehtml::background_layer::radial_gradient&,
                              const litehtml::clipping*) override { ++draw_calls; }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                             const litehtml::background_layer::conic_gradient&,
                             const litehtml::clipping*) override { ++draw_calls; }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders&, const litehtml::position&,
                      bool, const litehtml::clipping*) override { ++draw_calls; }
    void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position&, const litehtml::web_color&,
                              const litehtml::clipping*) override { ++draw_calls; }
    void draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position&, const litehtml::web_color&,
                              const litehtml::clipping*) override { ++draw_calls; }

    // 本 fork 的 create_element 是纯虚（MathML <math> 走专用元素）；探针不需要任何
    // 专用元素，返回 nullptr 表示「用内置元素」。
    litehtml::element::ptr create_element(const char*, const litehtml::string_map&,
                                          const std::shared_ptr<litehtml::document>&) override {
        return nullptr;
    }
    void set_caption(const char*) override {}
    void set_base_url(const char*) override {}
    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
    void on_anchor_click(const char*, const litehtml::element::ptr&) override {}
    void on_mouse_event(const litehtml::element::ptr&, litehtml::mouse_event) override {}
    void set_cursor(const char*) override {}
    void import_css(std::string&, const std::string&, std::string&) override {}
    void get_viewport(litehtml::position& client) const override {
        client = {0, 0, static_cast<litehtml::pixel_t>(viewport_w_),
                  static_cast<litehtml::pixel_t>(viewport_h_)};
    }
    void get_media_features(litehtml::media_features& mf) const override {
        mf.type = litehtml::media_type_screen;
        mf.width = static_cast<litehtml::pixel_t>(viewport_w_);
        mf.height = static_cast<litehtml::pixel_t>(viewport_h_);
    }
    void get_language(std::string& language, std::string& culture) const override {
        language = "zh";
        culture = "CN";
    }

protected:
    render::IRenderTarget* svg_target() override { return nullptr; }

private:
    render::IMetrics* metrics_;
    std::unordered_map<std::string, Size> images_;
    int viewport_w_;
    int viewport_h_;
};

// 一页排版结果：持有 document + 容器，提供 id → 几何查询。
class Page {
public:
    explicit Page(int width = 800, int height = 600) : width_(width), height_(height) {
        metrics_ = render::create_sdl_metrics();
        container_ = std::make_unique<Container>(metrics_.get(), width, height);
    }

    bool layout(const std::string& html, const std::string& css = {}) {
        container_->set_viewport(width_, height_);
        std::string doc_html = html;
        if (!css.empty()) {
            const std::string inject = "<style>" + css + "</style>";
            const size_t head = doc_html.find("</head>");
            if (head != std::string::npos) doc_html.insert(head, inject);
            else doc_html = inject + doc_html;
        }
        doc_ = litehtml::document::createFromString(doc_html.c_str(), container_.get());
        if (!doc_) return false;
        height_used_ = doc_->render(static_cast<litehtml::pixel_t>(width_));
        return true;
    }

    Container& container() { return *container_; }
    int width() const { return width_; }
    float content_height() const { return height_used_; }
    const litehtml::document::ptr& doc() const { return doc_; }

    const litehtml::element* by_id(const std::string& id) const {
        if (!doc_) return nullptr;
        return find(doc_->root(), id);
    }

    // 找不到元素时返回全零矩形（调用方自行断言存在性）。
    Rect rect(const std::string& id) const {
        const litehtml::element* el = by_id(id);
        if (!el) return {};
        const litehtml::position p = el->get_placement();
        return {p.x, p.y, p.width, p.height};
    }

private:
    static const litehtml::element* find(const litehtml::element::ptr& el, const std::string& id) {
        if (!el) return nullptr;
        const char* got = el->get_attr("id");
        if (got && id == got) return el.get();
        for (const auto& child : el->children()) {
            if (const litehtml::element* hit = find(child, id)) return hit;
        }
        return nullptr;
    }

    std::unique_ptr<render::IMetrics> metrics_;
    std::unique_ptr<Container> container_;
    litehtml::document::ptr doc_;
    int width_ = 800;
    int height_ = 600;
    float height_used_ = 0;
};

// 标准外壳：统一 body margin:0 + 明确字体，避免用例受宿主题影响。
inline std::string page(const std::string& body, const std::string& css = {}) {
    return "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
           "html,body{margin:0;padding:0;} body{font-family:sans-serif;font-size:16px;}"
           + css +
           "</style></head><body>" + body + "</body></html>";
}

} // namespace probe
