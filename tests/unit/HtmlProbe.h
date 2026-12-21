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

#include "../Render/HeadlessRenderer.h"
#include "../Render/LitehtmlContainerBase.h"
#include "../Render/RenderInterfaces.h"
#include "../Render/SdlMetrics.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "TempDir.h"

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

    void draw_text(litehtml::uint_ptr, const char*, const litehtml::draw_text_opt&) override { ++draw_calls; }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker&,
                          const litehtml::clipping*) override { ++draw_calls; }
    // 上游 97a0c1ba 起图片走 id：探针只记 src 与尺寸，键为 "base|src"。
    litehtml::uint_ptr load_image(const std::string& src, const std::string& baseurl, bool) override {
        if (src.empty()) return 0;
        const std::string key = make_image_key(src, baseurl);
        images_.emplace(src, Size{0, 0});
        return register_image(key);
    }
    void get_image_size(litehtml::uint_ptr id, litehtml::size& sz) override {
        sz = {0, 0};
        const std::string src = key_src(image_key(id));
        if (src.empty()) return;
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
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer&, litehtml::uint_ptr,
                    const litehtml::clipping*) override { ++draw_calls; }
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
        // render() 的返回值**不是章高**——它是根盒那次 render 的回传值（实测与行高、
        // 段距都无关，恒等于一组固定数）。章高只认 document::height()。
        doc_->render(static_cast<litehtml::pixel_t>(width_));
        return true;
    }

    Container& container() { return *container_; }
    int width() const { return width_; }
    // 章高（像素）。等价比较前先证明它在本用例里会变化（见 test_html_elements 的
    // height_ruler_moves()）：取错来源时它会是个常量，让「两版一致」永远通过。
    float content_height() const {
        return doc_ ? static_cast<float>(doc_->height()) : 0.0f;
    }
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

};

// 标准外壳：统一 body margin:0 + 明确字体，避免用例受宿主题影响。
inline std::string page(const std::string& body, const std::string& css = {}) {
    return "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
           "html,body{margin:0;padding:0;} body{font-family:sans-serif;font-size:16px;}"
           + css +
           "</style></head><body>" + body + "</body></html>";
}

// ---------------------------------------------------------------------------
// 墨迹探针：把 HTML 真渲染成图，再数暗像素的行/列。
//
// 为什么需要单独一套：行内元素的 get_placement() 恒为 0（litehtml 只给块级盒写
// placement），<hr> 这类用边框绘制的元素 placement 高度也是 0。用 placement 判断
// 「有没有盒 / 在不在一行 / 有没有画线」会得出错误结论——这类断言必须看墨迹。
// ---------------------------------------------------------------------------
struct Ink {
    int width = 0;
    int height = 0;
    std::vector<int> rows;   // 每行暗像素数
    std::vector<int> cols;   // 每列暗像素数
    std::vector<unsigned char> mask;   // 1 = 暗像素（局部区域取墨迹用）

    bool dark(int x, int y) const {
        if (x < 0 || y < 0 || x >= width || y >= height) return false;
        return mask[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                    static_cast<std::size_t>(x)] != 0;
    }
    // 只看 x >= from_x 这块区域的墨迹上下界；无墨返回 {-1,-1}。
    std::pair<int, int> band_from(int from_x) const {
        int top = -1, bottom = -1;
        for (int y = 0; y < height; ++y) {
            for (int x = from_x < 0 ? 0 : from_x; x < width; ++x) {
                if (!dark(x, y)) continue;
                if (top < 0) top = y;
                bottom = y;
                break;
            }
        }
        return {top, bottom};
    }

    int ink_rows() const {
        int n = 0;
        for (int v : rows) if (v > 0) ++n;
        return n;
    }
    // 连续有墨的行合成带（gap 行以内算同一条带）。
    std::vector<std::pair<int, int>> bands(int gap = 2) const {
        std::vector<std::pair<int, int>> out;
        for (int y = 0; y < static_cast<int>(rows.size()); ++y) {
            if (rows[y] <= 0) continue;
            if (!out.empty() && y - out.back().second <= gap) out.back().second = y;
            else out.emplace_back(y, y);
        }
        return out;
    }
};

// 渲染失败返回 false（调用方必须当真断言失败处理，不要静默跳过）。
inline bool render_ink(const std::string& html, Ink& ink, int width = 800, int height = 400) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path path = sr_test::temp_root("html_probe") / "sr_probe_ink.ppm";
    if (ec) return false;
    if (!render::render_html_to_ppm(html, path.string(), width, height)) return false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string magic;
    int w = 0, h = 0, maxv = 0;
    f >> magic >> w >> h >> maxv;
    if (magic != "P6" || w <= 0 || h <= 0) return false;
    f.get();  // 头部后面那一个空白
    std::vector<unsigned char> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3);
    f.read(reinterpret_cast<char*>(px.data()), static_cast<std::streamsize>(px.size()));
    if (f.gcount() != static_cast<std::streamsize>(px.size())) return false;
    ink.width = w;
    ink.height = h;
    ink.rows.assign(static_cast<std::size_t>(h), 0);
    ink.cols.assign(static_cast<std::size_t>(w), 0);
    ink.mask.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                   static_cast<std::size_t>(x)) * 3;
            const int lum = (px[i] * 299 + px[i + 1] * 587 + px[i + 2] * 114) / 1000;
            if (lum < 128) {
                ++ink.rows[static_cast<std::size_t>(y)];
                ++ink.cols[static_cast<std::size_t>(x)];
                ink.mask[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                         static_cast<std::size_t>(x)] = 1;
            }
        }
    }
    fs::remove(path, ec);
    return true;
}

} // namespace probe
