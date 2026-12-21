// ============================================================
// HtmlPanel.cpp —— 无头核心实现（纯 C++，零 wx 依赖）
// 渲染链：litehtml::document → render::IRenderTarget(SkiaRenderTarget) → RGBA/PNG
// 容器适配只持有 IMetrics*/IRenderTarget* 抽象指针，不模板化到具体后端
// （HeadlessRenderer.cpp:20 HeadlessDocContainerT 的教训）。
// ============================================================
#include "HtmlPanel.h"
#include "UiCss.h"
#include "../Render/LitehtmlClip.h"
#include "../Render/LitehtmlContainerBase.h"

#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Platform/BoundedLruCache.h"
#include "../Platform/CachePolicy.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>
#include <unordered_map>
#include <utility>

namespace htmlpanel {
namespace {

const char* kVarBg     = "--sr-bg";
const char* kVarText   = "--sr-text";
const char* kVarText2  = "--sr-text2";
const char* kVarAccent = "--sr-accent";
const char* kVarBorder = "--sr-border";
const char* kVarCard   = "--sr-card";
const char* kVarInset  = "--sr-inset";
const char* kVarAccentSoft = "--sr-accent-soft";   // 选中淡底
const char* kVarTrack      = "--sr-track";         // 进度轨/未选中指示
const char* kVarHover      = "--sr-hover";         // 悬停行底色

std::string or_default(const std::string& v, const char* fallback)
{
    return v.empty() ? std::string(fallback) : v;
}

// 解析 #RRGGBB / #RRGGBBAA → web_color；失败返回白色不透明。
litehtml::web_color parse_color(const std::string& hex)
{
    if (hex.size() < 7 || hex[0] != '#') return { 255, 255, 255, 255 };
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    auto byte_at = [&](std::size_t i) -> int {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        return (hi < 0 || lo < 0) ? -1 : (hi * 16 + lo);
    };
    const int r = byte_at(1);
    const int g = byte_at(3);
    const int b = byte_at(5);
    if (r < 0 || g < 0 || b < 0) return { 255, 255, 255, 255 };
    const int a = (hex.size() >= 9) ? byte_at(7) : 255;
    return { static_cast<litehtml::byte>(r), static_cast<litehtml::byte>(g),
             static_cast<litehtml::byte>(b),
             static_cast<litehtml::byte>(a < 0 ? 255 : a) };
}

std::string make_hex(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a)
{
    char buf[10];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", r, g, b, a);
    return std::string(buf);
}

// 文本选择用的「绘制串」记录：一次 draw_text 一条，坐标为文档坐标。
// 选择几何按字形 advance 精确换算（IMetrics::text_advance_prefix），与绘制同口径。
struct TextRun {
    std::string          text;
    float                x = 0, y = 0, w = 0, h = 0;
    litehtml::uint_ptr   font = 0;
};

// ------------------------------------------------------------
// HtmlPanelContainer —— 第 5 处 litehtml::document_container 适配。
// 设计纪律：只依赖 render::IMetrics / render::IRenderTarget 抽象；图片字节由
// 外部 ImageProvider 注入（返回自定义 DecodedImage），不触碰具体后端类型面。
// ------------------------------------------------------------
class HtmlPanelContainer final : public render::LitehtmlContainerBase {
public:
    HtmlPanelContainer(render::IMetrics* metrics, render::IRenderTarget* target,
                       int w, int h,
                       const ImageProvider* provider,
                       const HtmlDocumentView::LinkClickHandler* link,
                       const HtmlDocumentView::FormChangeHandler* form,
                       const HtmlDocumentView::TextInputHandler* text,
                       std::string* last_href,
                       std::string language, std::string culture)
        : metrics_(metrics), target_(target), w_(w), h_(h),
          provider_(provider), link_(link), form_(form), text_(text), last_href_(last_href),
          language_(std::move(language)), culture_(std::move(culture)) {}

    void set_viewport(int w, int h) { w_ = w; h_ = h; }
    void clear_image_cache() { image_cache_.clear(); }
    // 文本选择记录出口（仅浮层等需要选中的面板开启；为空表示不记录）。
    void set_text_runs(std::vector<TextRun>* runs) { runs_ = runs; }

    // ---- 字体 / 文本：转发 IMetrics ----
    litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                   const litehtml::document*,
                                   litehtml::font_metrics* fm) override {
        return metrics_->create_font(descr, fm);
    }
    void delete_font(litehtml::uint_ptr hFont) override { metrics_->delete_font(hFont); }
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override {
        return metrics_->text_width(text, hFont);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return metrics_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override {
        return metrics_->get_default_font_size();
    }
    const char* get_default_font_name() const override {
        return metrics_->get_default_font_name();
    }
    void draw_text(litehtml::uint_ptr, const char* text, const litehtml::draw_text_opt& opt) override {
        if (runs_ && text && *text) {
            TextRun run;
            run.text = text;
            run.x = static_cast<float>(opt.pos.x);
            run.y = static_cast<float>(opt.pos.y);
            run.w = static_cast<float>(opt.pos.width);
            run.h = static_cast<float>(opt.pos.height);
            run.font = opt.font;
            runs_->push_back(std::move(run));
        }
        render::ScopedClip clip_scope(target_, opt.clip);
        target_->draw_text(opt.font, text, opt.color, opt.pos);
    }

    // ---- 图片：外部 provider 解码 → IRenderTarget::draw_image（无具体类型耦合）----
    // 解码图按**字节**计预算（一张 2000×3000 页 = 24MB RGBA，按条目数计会让
    // 一张 4K 图顶掉几十张小图）。image_pin_ 让返回的地址在下一张图取来之前
    // 始终有效：即便本条刚被跨缓存预算淘汰，litehtml 也不会拿到悬垂指针。
    const DecodedImage* get_image(const std::string& url) {
        std::shared_ptr<CacheEntry> entry;
        if (!image_cache_.get(url, entry) || !entry) {
            entry = std::make_shared<CacheEntry>();
            entry->tried = true;
            if (provider_ && *provider_ && !url.empty()) entry->image = (*provider_)(url);
            const std::size_t bytes = entry->image.rgba.size() + sizeof(CacheEntry);
            image_cache_.put(url, entry, bytes);
        }
        image_pin_ = entry;
        if (entry->image.width <= 0 || entry->image.height <= 0 ||
            entry->image.rgba.empty()) return nullptr;
        return &entry->image;
    }
    // 上游 97a0c1ba 起图片走 id：键为 "base|src"，id 表在 LitehtmlContainerBase。
    litehtml::uint_ptr load_image(const std::string& src, const std::string& baseurl,
                                  bool /*redraw*/) override {
        if (src.empty()) return 0;
        const std::string key = make_image_key(src, baseurl);
        (void)get_image(src);   // provider 按解析后的 URL 索引；复合键只用于 id 映射
        return register_image(key);
    }
    void get_image_size(litehtml::uint_ptr id, litehtml::size& sz) override {
        sz = { 0, 0 };
        const std::string key = image_key(id);
        if (key.empty()) return;
        if (const DecodedImage* im = get_image(key_src(key)))
            sz = { litehtml::pixel_t(static_cast<float>(im->width)),
                   litehtml::pixel_t(static_cast<float>(im->height)) };
    }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer& layer, litehtml::uint_ptr id,
                    const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        const std::string key = image_key(id);
        if (key.empty()) return;
        const std::string src = key_src(key);
        if (const DecodedImage* im = get_image(src))
            target_->draw_image(layer, src, im->rgba.data(),
                                static_cast<std::size_t>(im->width) * 4,
                                im->width, im->height);
    }

    // 原生内联 SVG：解析/尺寸/绘制统一走 LitehtmlContainerBase（含位图 LRU）。
    render::IRenderTarget* svg_target() override { return target_; }

    // ---- 矢量 / 裁剪：转发 IRenderTarget ----
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker,
                          const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        target_->draw_list_marker(marker);
    }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color,
                         const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        target_->draw_solid_fill(layer, color);
    }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::linear_gradient& g,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        target_->draw_linear_gradient(g, layer);
    }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::radial_gradient& g,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        target_->draw_radial_gradient(g, layer);
    }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                             const litehtml::background_layer::conic_gradient& g,
                             const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        target_->draw_conic_gradient(g, layer);
    }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders& bdrs,
                      const litehtml::position& draw_pos, bool root,
                      const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        target_->draw_borders(bdrs, draw_pos, root);
    }
    // CSS box-shadow：基类默认实现是空函数，不接线等于「解析了但从不绘制」。
    void draw_box_shadow(litehtml::uint_ptr, const litehtml::position& box,
                         const litehtml::border_radiuses& radius,
                         const litehtml::shadow_paint& shadow,
                         const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        target_->draw_box_shadow(box, radius, shadow);
    }
    void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position& pos,
                              const litehtml::web_color& color,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        const float s = std::max(2.0f, std::min(static_cast<float>(pos.width), static_cast<float>(pos.height)) * 0.22f);
        target_->fill_rect(static_cast<float>(pos.x) + (static_cast<float>(pos.width) - s * 2.0f) * 0.5f,
                           static_cast<float>(pos.y) + (static_cast<float>(pos.height) - s) * 0.5f,
                           s * 2.0f, s, color);
    }
    void draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position& pos,
                              const litehtml::web_color& color,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(target_, clip);
        const float inset = std::max(2.0f, static_cast<float>(pos.width) * 0.22f);
        target_->fill_rect(static_cast<float>(pos.x) + inset,
                           static_cast<float>(pos.y) + inset,
                           static_cast<float>(pos.width) - inset * 2.0f,
                           static_cast<float>(pos.height) - inset * 2.0f, color);
    }

    // ---- 链接命中：记录 href 并回调宿主（无头断言可读 last_href）----
    void on_anchor_click(const char* url, const litehtml::element::ptr&) override {
        if (!url) return;
        if (last_href_) *last_href_ = url;
        if (link_ && *link_) (*link_)(url);
    }
    // 表单控件值变化 → 宿主回调：checkbox/radio 走 bool，文本控件走字符串。
    // 文本回调只在值真正变化时触发（光标移动不触发，见 el_input::update_focused）。
    void on_change(const litehtml::element::ptr&, const char* element_id,
                   const litehtml::control_data& data) override {
        if (!element_id || !*element_id) return;
        if (const bool* b = std::get_if<bool>(&data)) {
            if (form_ && *form_) (*form_)(std::string(element_id), *b);
        } else if (const auto* t = std::get_if<litehtml::text_control_data>(&data)) {
            if (text_ && *text_) (*text_)(std::string(element_id), t->text);
        }
    }
    void set_cursor(const char*) override {}
    void on_mouse_event(const litehtml::element::ptr&, litehtml::mouse_event) override {}

    // ---- 元信息：展示页无分页/复杂字体，精简实现 ----
    void set_caption(const char*) override {}
    void set_base_url(const char*) override {}
    void link(const std::shared_ptr<litehtml::document>&,
              const litehtml::element::ptr&) override {}
    bool on_element_click(const litehtml::element::ptr&) override { return false; }
    void import_css(std::string&, const std::string&, std::string&) override {}
    litehtml::element::ptr create_element(const char*, const litehtml::string_map&,
                                          const std::shared_ptr<litehtml::document>&) override {
        return nullptr;
    }
    void get_viewport(litehtml::position& client) const override {
        client = { 0, 0, static_cast<float>(w_), static_cast<float>(h_) };
    }
    void get_media_features(litehtml::media_features& mf) const override {
        mf.type = litehtml::media_type_screen;
        mf.width = static_cast<float>(w_);
        mf.height = static_cast<float>(h_);
    }
    void get_language(std::string& language, std::string& culture) const override {
        language = language_;
        culture = culture_;
    }

private:
    struct CacheEntry {
        bool tried = false;
        DecodedImage image;
    };

    render::IMetrics* metrics_;
    render::IRenderTarget* target_;
    int w_, h_;
    const ImageProvider* provider_;
    const HtmlDocumentView::LinkClickHandler* link_;
    const HtmlDocumentView::FormChangeHandler* form_;
    const HtmlDocumentView::TextInputHandler* text_;
    std::string* last_href_;
    std::string language_, culture_;
    mem::BoundedLruCache<std::string, std::shared_ptr<CacheEntry>> image_cache_{
        "html-image", mem::policy::kHtmlImage, 256};
    std::shared_ptr<CacheEntry> image_pin_;
    std::vector<TextRun>* runs_ = nullptr;   // 非空时记录本帧绘制串（文本选择用）
};

} // namespace

// ------------------------------------------------------------
// HtmlDocumentView::Impl
// ------------------------------------------------------------
struct HtmlDocumentView::Impl {
    std::unique_ptr<render::IMetrics> metrics;
    std::unique_ptr<render::IRenderTarget> target;
    std::unique_ptr<HtmlPanelContainer> container;
    litehtml::document::ptr doc;
    int w = 0, h = 0;
    int content_h = 0;
    int scroll_y = 0;
    ImageProvider image_provider;
    LinkClickHandler link_handler;
    FormChangeHandler form_handler;
    TextInputHandler text_handler;

    // ---- 文本选择（只读页：浮层内可选中、可复制）----
    bool                   selectable = false;
    std::vector<TextRun>   runs;             // 本帧绘制串（文档坐标）
    bool                   sel_on = false;
    struct SelEnd { int run = -1; std::size_t byte = 0; } sel_a, sel_b;

    // 读取当前焦点文本控件状态（非文本焦点返回 false）。
    bool focused_text(litehtml::text_control_data& out) const
    {
        if (!doc) return false;
        auto el = doc->get_focused_element();
        if (!el || !el->accepts_keyboard_input()) return false;
        const auto data = el->get_control_data();
        const auto* t = std::get_if<litehtml::text_control_data>(&data);
        if (!t) return false;
        out = *t;
        const std::size_t n = out.text.size();
        if (out.caret > n)           out.caret = n;
        if (out.selection_start > n) out.selection_start = n;
        if (out.selection_end > n)   out.selection_end = n;
        if (out.selection_start > out.selection_end)
            std::swap(out.selection_start, out.selection_end);
        return true;
    }

    // 应用控件状态变更（不触发重排回调；调用方随后重绘一帧）。
    bool apply_focused_text(const litehtml::text_control_data& t)
    {
        if (!doc) return false;
        const auto no_redraw = [](const litehtml::position&) {};
        return doc->update_focused(litehtml::control_data(t), no_redraw);
    }
};

std::string hex8_rgba(std::uint8_t a, std::uint8_t r, std::uint8_t g, std::uint8_t b)
{
    return make_hex(r, g, b, a);
}

std::string hex4f(float r, float g, float b, float a)
{
    auto to_byte = [](float v) -> std::uint8_t {
        return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return make_hex(to_byte(r), to_byte(g), to_byte(b), to_byte(a));
}

std::string theme_css(const ThemeVars& v)
{
    std::string css = ":root{";
    css += std::string(kVarBg) + ":" + or_default(v.bg, "#FFFFFFFF") + ";";
    css += std::string(kVarText) + ":" + or_default(v.text, "#000000FF") + ";";
    css += std::string(kVarText2) + ":" + or_default(v.text2, "#666666FF") + ";";
    css += std::string(kVarAccent) + ":" + or_default(v.accent, "#6B5B3EFF") + ";";
    css += std::string(kVarBorder) + ":" + or_default(v.border, "#E2E2E6FF") + ";";
    css += std::string(kVarCard) + ":" + or_default(v.card, "#FFFFFFFF") + ";";
    css += std::string(kVarInset) + ":" + or_default(v.inset, "#F2F2F5FF") + ";";
    css += std::string(kVarAccentSoft) + ":" + or_default(v.accent_soft, "#F7E9DCFF") + ";";
    css += std::string(kVarTrack) + ":" + or_default(v.track_bg, "#E4E4E4FF") + ";";
    css += std::string(kVarHover) + ":" + or_default(v.hover, "#00000014") + ";";
    css += "}";
    // 共享 UI 样式片段（批 2）：所有 HtmlPanel 页面自动获得统一基础排版与
    // .sr-* 通用类，页面模板只需写结构，不必各自重复 CSS。
    css += ui_css::base();
    return css;
}

std::string escape_html(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&#39;";  break;
            default:   out += c;        break;
        }
    }
    return out;
}

HtmlDocumentView::HtmlDocumentView(int width_px, int height_px)
    : impl_(std::make_unique<Impl>())
{
    impl_->w = std::max(1, width_px);
    impl_->h = std::max(1, height_px);
    impl_->metrics = render::create_metrics();
    impl_->target = render::create_target(impl_->w, impl_->h);
    impl_->container = std::make_unique<HtmlPanelContainer>(
        impl_->metrics.get(), impl_->target.get(), impl_->w, impl_->h,
        &impl_->image_provider, &impl_->link_handler, &impl_->form_handler,
        &impl_->text_handler, &last_href_,
        std::string("zh"), std::string("CN"));
    impl_->container->set_text_runs(&impl_->runs);
}

HtmlDocumentView::~HtmlDocumentView() = default;

bool HtmlDocumentView::set_html(const std::string& html_utf8, const std::string& base_css)
{
    if (html_utf8.empty()) return false;
    html_ = html_utf8;
    base_css_ = base_css;
    return set_theme_variables(vars_);
}

void HtmlDocumentView::set_theme_vars(const ThemeVars& v)
{
    vars_ = v;
}

bool HtmlDocumentView::set_theme_variables(const ThemeVars& v)
{
    vars_ = v;
    if (html_.empty()) return false;
    impl_->sel_on = false;
    impl_->sel_a = {};
    impl_->sel_b = {};
    impl_->container->clear_image_cache();

    const std::string css = theme_css(vars_) + "\n" + base_css_;
    impl_->doc = litehtml::document::createFromString(
        { html_.c_str(), litehtml::encoding::utf_8 },
        impl_->container.get(), litehtml::master_css, css);
    if (!impl_->doc) return false;

    impl_->doc->render(static_cast<litehtml::pixel_t>(impl_->w));
    impl_->content_h = static_cast<int>(impl_->doc->height()) + 8;
    impl_->scroll_y = std::clamp(impl_->scroll_y, 0, max_scroll_y());

    return render_frame();
}

bool HtmlDocumentView::set_viewport(int width_px, int height_px)
{
    if (width_px <= 0 || height_px <= 0) return false;
    if (width_px == impl_->w && height_px == impl_->h) return true;
    impl_->w = width_px;
    impl_->h = height_px;
    impl_->container->set_viewport(impl_->w, impl_->h);
    if (!impl_->doc) return true;
    // 重建文档并重排：视口尺寸参与 media_features/viewport，必须重新 render。
    return set_theme_variables(vars_);
}

int HtmlDocumentView::viewport_width() const  { return impl_->w; }
int HtmlDocumentView::viewport_height() const { return impl_->h; }
int HtmlDocumentView::content_height() const  { return impl_->content_h; }
bool HtmlDocumentView::has_document() const   { return impl_->doc != nullptr; }

const std::string& HtmlDocumentView::html() const      { return html_; }
const std::string& HtmlDocumentView::base_css() const  { return base_css_; }
const std::string& HtmlDocumentView::last_hit_href() const { return last_href_; }

const std::vector<std::uint8_t>& HtmlDocumentView::rgba() const
{
    return impl_->target->rgba();
}

bool HtmlDocumentView::save_png(const std::string& utf8_path) const
{
    return impl_->target->save_png(utf8_path);
}

bool HtmlDocumentView::hit_test(int x, int y)
{
    last_href_.clear();
    if (!impl_->doc) return false;
    const float doc_x = static_cast<float>(x);
    const float doc_y = static_cast<float>(y + impl_->scroll_y);
    const auto no_redraw = [](const litehtml::position&) {};

    impl_->doc->on_lbutton_down(doc_x, doc_y, static_cast<float>(x), static_cast<float>(y), no_redraw);
    impl_->doc->on_lbutton_up(doc_x, doc_y, static_cast<float>(x), static_cast<float>(y), no_redraw);
    // 点击可能改变焦点/caret/勾选态：必须重绘一帧到离屏目标，否则 wx 外壳
    // 重建的仍是旧帧（表现为“点击后要滚动一下才更新”）。
    render_frame();
    return !last_href_.empty();
}

bool HtmlDocumentView::click_href(const std::string& href)
{
    if (!impl_->doc || href.empty()) return false;
    litehtml::element::ptr hit;
    std::function<void(const litehtml::element::ptr&)> find =
        [&](const litehtml::element::ptr& el) {
            if (!el || hit) return;
            const char* h = el->get_attr("href");
            if (h && href == h) { hit = el; return; }
            for (const auto& child : el->children()) find(child);
        };
    find(impl_->doc->root());
    if (!hit) return false;
    litehtml::element::ptr clickable = hit;
    if (clickable->get_placement().width.value() <= 0 ||
        clickable->get_placement().height.value() <= 0) {
        for (const auto& child : clickable->children()) {
            if (child->get_placement().width.value() > 0) { clickable = child; break; }
        }
    }
    const litehtml::position pos = clickable->get_placement();
    return hit_test(static_cast<int>(pos.x + pos.width / 2),
                    static_cast<int>(pos.y + pos.height / 2) - impl_->scroll_y);
}

// :hover 派发：litehtml 在 on_mouse_over 内切换伪类并重算样式，但样式变化本身
// 不会回吐重绘区（纯背景色变化不改布局/渲染树），故由本类重绘一帧后返回 true，
// 让调用方（wx 外壳）重建位图。
bool HtmlDocumentView::mouse_over(int x, int y)
{
    if (!impl_->doc) return false;
    const float doc_x = static_cast<float>(x);
    const float doc_y = static_cast<float>(y + impl_->scroll_y);
    const auto no_redraw = [](const litehtml::position&) {};

    if (!impl_->doc->on_mouse_over(doc_x, doc_y, static_cast<float>(x), static_cast<float>(y), no_redraw))
        return false;
    render_frame();
    return true;
}

// 鼠标移出：清除 :hover 伪类并重绘（否则悬停态残留）。
bool HtmlDocumentView::mouse_leave()
{
    if (!impl_->doc) return false;
    const auto no_redraw = [](const litehtml::position&) {};

    if (!impl_->doc->on_mouse_leave(no_redraw)) return false;
    render_frame();
    return true;
}

// 按当前 HTML/主题/滚动位置重绘一帧到离屏目标。
bool HtmlDocumentView::render_frame()
{
    if (!impl_->doc) return false;
    if (!impl_->target->begin(impl_->w, impl_->h, false)) return false;
    impl_->target->clear_background(parse_color(or_default(vars_.bg, "#FFFFFFFF")));
    litehtml::position clip{ 0, 0, static_cast<float>(impl_->w), static_cast<float>(impl_->h) };
    impl_->runs.clear();
    impl_->doc->draw(0, 0, -static_cast<float>(impl_->scroll_y), &clip);
    draw_selection_highlight();
    impl_->target->end();
    return true;
}

void HtmlDocumentView::set_link_click_handler(LinkClickHandler handler)
{
    impl_->link_handler = std::move(handler);
}

void HtmlDocumentView::set_form_change_handler(FormChangeHandler handler)
{
    impl_->form_handler = std::move(handler);
}

void HtmlDocumentView::set_text_change_handler(TextInputHandler handler)
{
    impl_->text_handler = std::move(handler);
}

// ---- 焦点与键盘编辑 ----
namespace {

// UTF-8 字节偏移的相邻码点边界（caret/选区偏移由 litehtml 定义为字节偏移，
// 且始终落在码点边界上；这里只做同口径推进，不依赖 litehtml 内部工具）。
std::size_t utf8_prev(const std::string& s, std::size_t i)
{
    if (i == 0 || i > s.size()) return 0;
    --i;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
    return i;
}

std::size_t utf8_next(const std::string& s, std::size_t i)
{
    if (i >= s.size()) return s.size();
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) ++i;
    return i;
}

const std::function<void(const litehtml::position&)>& no_redraw_fn()
{
    static const std::function<void(const litehtml::position&)> f =
        [](const litehtml::position&) {};
    return f;
}

} // namespace

bool HtmlDocumentView::focus_next()
{
    if (!impl_->doc) return false;
    const auto pos = impl_->doc->focus_next(no_redraw_fn());
    if (!pos) return false;
    // 焦点元素滚出视口时带入视野（文档坐标 → 视口滚动）。
    const int top = static_cast<int>(pos->y);
    const int bottom = top + static_cast<int>(pos->height);
    if (top < impl_->scroll_y)
        impl_->scroll_y = std::max(0, top - 8);
    else if (bottom > impl_->scroll_y + impl_->h)
        impl_->scroll_y = std::max(0, bottom - impl_->h + 8);
    impl_->scroll_y = std::clamp(impl_->scroll_y, 0, std::max(0, impl_->content_h - impl_->h));
    render_frame();
    return true;
}

bool HtmlDocumentView::focus_prev()
{
    if (!impl_->doc) return false;
    const auto pos = impl_->doc->focus_prev(no_redraw_fn());
    if (!pos) return false;
    const int top = static_cast<int>(pos->y);
    const int bottom = top + static_cast<int>(pos->height);
    if (top < impl_->scroll_y)
        impl_->scroll_y = std::max(0, top - 8);
    else if (bottom > impl_->scroll_y + impl_->h)
        impl_->scroll_y = std::max(0, bottom - impl_->h + 8);
    impl_->scroll_y = std::clamp(impl_->scroll_y, 0, std::max(0, impl_->content_h - impl_->h));
    render_frame();
    return true;
}

bool HtmlDocumentView::has_text_focus() const
{
    litehtml::text_control_data t;
    return impl_->focused_text(t);
}

bool HtmlDocumentView::insert_text(const std::string& utf8)
{
    if (utf8.empty()) return false;
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;

    const std::size_t a = t.selection_start;
    const std::size_t b = t.selection_end;
    const std::size_t pos = (a != b) ? a : t.caret;
    if (a != b) t.text.erase(a, b - a);
    t.text.insert(pos, utf8);
    t.caret = pos + utf8.size();
    t.selection_start = t.selection_end = t.caret;
    if (!impl_->apply_focused_text(t)) return false;
    render_frame();
    return true;
}

bool HtmlDocumentView::backspace()
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;

    const std::size_t a = t.selection_start;
    const std::size_t b = t.selection_end;
    if (a != b) {
        t.text.erase(a, b - a);
        t.caret = a;
    } else {
        if (t.caret == 0) return false;
        const std::size_t prev = utf8_prev(t.text, t.caret);
        t.text.erase(prev, t.caret - prev);
        t.caret = prev;
    }
    t.selection_start = t.selection_end = t.caret;
    if (!impl_->apply_focused_text(t)) return false;
    render_frame();
    return true;
}

bool HtmlDocumentView::delete_forward()
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;

    const std::size_t a = t.selection_start;
    const std::size_t b = t.selection_end;
    if (a != b) {
        t.text.erase(a, b - a);
        t.caret = a;
    } else {
        if (t.caret >= t.text.size()) return false;
        const std::size_t next = utf8_next(t.text, t.caret);
        t.text.erase(t.caret, next - t.caret);
    }
    t.selection_start = t.selection_end = t.caret;
    if (!impl_->apply_focused_text(t)) return false;
    render_frame();
    return true;
}

bool HtmlDocumentView::move_caret(int direction, bool extend_selection)
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;
    if (direction == 0) return false;

    const std::size_t a = t.selection_start;
    const std::size_t b = t.selection_end;
    std::size_t anchor = t.caret;
    std::size_t caret = t.caret;

    if (a != b) {
        // 有选区：起点/终点取活动端（caret 通常落在其中一端）。
        if (t.caret == a) { anchor = b; caret = a; }
        else              { anchor = a; caret = b; }
    }

    const std::size_t moved = (direction < 0) ? utf8_prev(t.text, caret)
                                              : utf8_next(t.text, caret);
    if (moved == caret) return false;   // 已到边界

    if (!extend_selection) {
        t.caret = moved;
        t.selection_start = t.selection_end = moved;
    } else {
        t.caret = moved;
        t.selection_start = std::min(anchor, moved);
        t.selection_end = std::max(anchor, moved);
    }
    if (!impl_->apply_focused_text(t)) return false;
    render_frame();
    return true;
}

bool HtmlDocumentView::move_caret_edge(bool to_end, bool extend_selection)
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;

    const std::size_t a = t.selection_start;
    const std::size_t b = t.selection_end;
    std::size_t anchor = t.caret;
    std::size_t caret = t.caret;
    if (a != b) {
        if (t.caret == a) { anchor = b; caret = a; }
        else              { anchor = a; caret = b; }
    }

    const std::size_t target = to_end ? t.text.size() : 0;
    if (target == caret && a == b) return false;

    if (!extend_selection) {
        t.caret = target;
        t.selection_start = t.selection_end = target;
    } else {
        t.caret = target;
        t.selection_start = std::min(anchor, target);
        t.selection_end = std::max(anchor, target);
    }
    if (!impl_->apply_focused_text(t)) return false;
    render_frame();
    return true;
}

bool HtmlDocumentView::select_all()
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;
    if (t.text.empty()) return false;
    t.selection_start = 0;
    t.selection_end = t.text.size();
    t.caret = t.text.size();
    if (!impl_->apply_focused_text(t)) return false;
    render_frame();
    return true;
}

bool HtmlDocumentView::delete_selection()
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;
    if (t.selection_start == t.selection_end) return false;
    const std::size_t a = t.selection_start;
    t.text.erase(a, t.selection_end - a);
    t.caret = a;
    t.selection_start = t.selection_end = a;
    if (!impl_->apply_focused_text(t)) return false;
    render_frame();
    return true;
}

bool HtmlDocumentView::selected_text(std::string& out) const
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;
    if (t.selection_start == t.selection_end) return false;
    out = t.text.substr(t.selection_start, t.selection_end - t.selection_start);
    return true;
}

bool HtmlDocumentView::focused_text_state(std::string& text, int& caret,
                                          int& sel_start, int& sel_end) const
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;
    text = t.text;
    caret = static_cast<int>(t.caret);
    sel_start = static_cast<int>(t.selection_start);
    sel_end = static_cast<int>(t.selection_end);
    return true;
}

bool HtmlDocumentView::set_focused_text_state(const std::string& text, int caret,
                                              int sel_start, int sel_end)
{
    litehtml::text_control_data t;
    if (!impl_->focused_text(t)) return false;
    const int n = static_cast<int>(text.size());
    auto clamp_off = [n](int v) { return v < 0 ? 0 : (v > n ? n : v); };
    int a = clamp_off(sel_start);
    int b = clamp_off(sel_end);
    if (a > b) std::swap(a, b);
    t.text = text;
    t.caret = static_cast<std::size_t>(clamp_off(caret));
    t.selection_start = static_cast<std::size_t>(a);
    t.selection_end = static_cast<std::size_t>(b);
    impl_->apply_focused_text(t);   // 值变化时内部会通知 text_change 回调
    return true;
}

bool HtmlDocumentView::focused_text_rect(int& x, int& y, int& w, int& h) const
{
    if (!impl_->doc) return false;
    auto el = impl_->doc->get_focused_element();
    if (!el || !el->accepts_keyboard_input()) return false;
    const auto data = el->get_control_data();
    if (!std::get_if<litehtml::text_control_data>(&data)) return false;
    const litehtml::position p = el->get_placement();
    x = static_cast<int>(p.x);
    y = static_cast<int>(p.y - impl_->scroll_y);
    w = static_cast<int>(p.width);
    h = static_cast<int>(p.height);
    return w > 0 && h > 0;
}

void HtmlDocumentView::set_image_provider(ImageProvider provider)
{
    impl_->image_provider = std::move(provider);
    impl_->container->clear_image_cache();
}

void HtmlDocumentView::set_scroll_y(int y)
{
    const int next = std::clamp(y, 0, max_scroll_y());
    if (next == impl_->scroll_y) return;
    impl_->scroll_y = next;
    if (!impl_->doc) return;
    render_frame();
}

void HtmlDocumentView::reset_scroll()
{
    impl_->scroll_y = 0;
}

int HtmlDocumentView::scroll_y() const   { return impl_->scroll_y; }
int HtmlDocumentView::max_scroll_y() const
{
    return std::max(0, impl_->content_h - impl_->h);
}

namespace {
// 探测跨度：远超任何页面内容的位移，一次 on_scroll 即可顶到边界。
constexpr int kScrollProbeSpan = 1 << 20;
}

int HtmlDocumentView::scroll_content(int x, int y, int dy)
{
    if (!impl_->doc || dy == 0) return 0;
    const litehtml::pixel_t cx = static_cast<litehtml::pixel_t>(x);
    const litehtml::pixel_t cy = static_cast<litehtml::pixel_t>(y);
    const litehtml::pixel_t docy = static_cast<litehtml::pixel_t>(y + impl_->scroll_y);

    const auto res = impl_->doc->on_scroll(0, static_cast<litehtml::pixel_t>(dy),
                                           cx, docy, cx, cy);
    int consumed = 0;
    for (const auto& sv : res) consumed += static_cast<int>(sv.dy);
    if (consumed == 0) return 0;
    render_frame();
    return consumed;
}

bool HtmlDocumentView::content_scroll_state(int x, int y, int& pos, int& max,
                                            int& box_y, int& box_h) const
{
    if (!impl_->doc) return false;
    const litehtml::pixel_t cx = static_cast<litehtml::pixel_t>(x);
    const litehtml::pixel_t cy = static_cast<litehtml::pixel_t>(y);
    const litehtml::pixel_t docy = static_cast<litehtml::pixel_t>(y + impl_->scroll_y);
    auto& doc = impl_->doc;
    const auto span = static_cast<litehtml::pixel_t>(kScrollProbeSpan);

    const auto up = doc->on_scroll(0, -span, cx, docy, cx, cy);
    if (!up.empty()) {
        int p = 0;
        for (const auto& sv : up) p -= static_cast<int>(sv.dy);   // 顶部位置=原位置
        const auto down = doc->on_scroll(0, span, cx, docy, cx, cy);
        int m = 0;
        for (const auto& sv : down) m += static_cast<int>(sv.dy);
        // 此刻停在底部：位移 (p-m) 才是「回到原位置」，不能再加 p。
        if (p > 0 && m > 0) doc->on_scroll(0, static_cast<litehtml::pixel_t>(p - m),
                                          cx, docy, cx, cy);
        pos = p;
        max = m;
        box_y = static_cast<int>(up.front().scroll_box.y);
        box_h = static_cast<int>(up.front().scroll_box.height);
        return true;
    }

    // 已在顶部：向下探出可滚范围后还原到顶部。
    const auto down = doc->on_scroll(0, span, cx, docy, cx, cy);
    if (down.empty()) return false;
    int m = 0;
    for (const auto& sv : down) m += static_cast<int>(sv.dy);
    doc->on_scroll(0, -span, cx, docy, cx, cy);
    pos = 0;
    max = m;
    box_y = static_cast<int>(down.front().scroll_box.y);
    box_h = static_cast<int>(down.front().scroll_box.height);
    return true;
}

bool HtmlDocumentView::set_content_scroll(int x, int y, int target)
{
    int pos = 0, max = 0, box_y = 0, box_h = 0;
    if (!content_scroll_state(x, y, pos, max, box_y, box_h) || max <= 0) return false;
    const int next = std::clamp(target, 0, max);
    if (next == pos) return false;
    const litehtml::pixel_t cx = static_cast<litehtml::pixel_t>(x);
    const litehtml::pixel_t cy = static_cast<litehtml::pixel_t>(y);
    const litehtml::pixel_t docy = static_cast<litehtml::pixel_t>(y + impl_->scroll_y);
    impl_->doc->on_scroll(0, static_cast<litehtml::pixel_t>(next - pos), cx, docy, cx, cy);
    render_frame();
    return true;
}


// ---- 只读页鼠标选区（浮层等「选中即可复制」的面板）----
//
// 几何口径：runs 由容器 draw_text 逐串记录（文档坐标），选择点按字形 advance
// 精确映射到字节偏移（IMetrics::text_advance_prefix，与绘制同一份度量）。
// 选区高亮在文档绘制之后画进离屏目标，PNG 取证与屏幕表现同一帧。

void HtmlDocumentView::set_text_selectable(bool on)
{
    impl_->selectable = on;
    if (!on) {
        impl_->sel_on = false;
        impl_->sel_a = {};
        impl_->sel_b = {};
        render_frame();
    }
}

bool HtmlDocumentView::text_selectable() const { return impl_->selectable; }

int HtmlDocumentView::run_at(int x, int y) const
{
    const float dx = static_cast<float>(x);
    const float dy = static_cast<float>(y + impl_->scroll_y);
    int best = -1;
    float best_score = 1e30f;
    for (int i = 0; i < static_cast<int>(impl_->runs.size()); ++i) {
        const TextRun& r = impl_->runs[static_cast<std::size_t>(i)];
        const float vy = (dy < r.y) ? (r.y - dy) : (dy > r.y + r.h ? dy - (r.y + r.h) : 0.0f);
        const float vx = (dx < r.x) ? (r.x - dx) : (dx > r.x + r.w ? dx - (r.x + r.w) : 0.0f);
        // 垂直距离权重更高：同一行优先，跨行取最近的上下行。
        const float score = vy * 8.0f + vx;
        if (score < best_score) { best_score = score; best = i; }
    }
    return best;
}

std::size_t HtmlDocumentView::byte_at(int run_index, int x) const
{
    if (run_index < 0 || run_index >= static_cast<int>(impl_->runs.size())) return 0;
    const TextRun& r = impl_->runs[static_cast<std::size_t>(run_index)];
    const float local = std::clamp(static_cast<float>(x) - r.x, 0.0f, std::max(0.0f, r.w));
    std::size_t byte = 0;
    while (byte < r.text.size()) {
        std::size_t next = byte + 1;
        const unsigned char c = static_cast<unsigned char>(r.text[byte]);
        if (c >= 0xF0) next = byte + 4;
        else if (c >= 0xE0) next = byte + 3;
        else if (c >= 0xC0) next = byte + 2;
        if (next > r.text.size()) next = r.text.size();
        const float w = static_cast<float>(
            impl_->metrics->text_advance_prefix(r.text.c_str(), r.font, next));
        if (w >= local) return next;
        byte = next;
    }
    return r.text.size();
}

void HtmlDocumentView::selection_span(int& first_run, std::size_t& first_byte,
                                      int& last_run, std::size_t& last_byte) const
{
    first_run = -1;
    last_run = -1;
    first_byte = 0;
    last_byte = 0;
    if (!impl_->sel_on) return;
    if (impl_->sel_a.run < 0 || impl_->sel_b.run < 0) return;
    const bool anchor_first = (impl_->sel_a.run != impl_->sel_b.run)
                                  ? (impl_->sel_a.run < impl_->sel_b.run)
                                  : (impl_->sel_a.byte <= impl_->sel_b.byte);
    first_run = anchor_first ? impl_->sel_a.run : impl_->sel_b.run;
    first_byte = anchor_first ? impl_->sel_a.byte : impl_->sel_b.byte;
    last_run = anchor_first ? impl_->sel_b.run : impl_->sel_a.run;
    last_byte = anchor_first ? impl_->sel_b.byte : impl_->sel_a.byte;
}

bool HtmlDocumentView::selection_begin(int x, int y)
{
    if (!impl_->selectable || impl_->runs.empty()) return false;
    const int run = run_at(x, y);
    if (run < 0) return false;
    impl_->sel_a.run = run;
    impl_->sel_a.byte = byte_at(run, x);
    impl_->sel_b = impl_->sel_a;
    impl_->sel_on = true;
    return render_frame();
}

bool HtmlDocumentView::selection_extend(int x, int y)
{
    if (!impl_->selectable || impl_->runs.empty() || !impl_->sel_on) return false;
    const int run = run_at(x, y);
    if (run < 0) return false;
    impl_->sel_b.run = run;
    impl_->sel_b.byte = byte_at(run, x);
    return render_frame();
}

void HtmlDocumentView::selection_clear()
{
    if (!impl_->sel_on) return;
    impl_->sel_on = false;
    impl_->sel_a = {};
    impl_->sel_b = {};
    render_frame();
}

bool HtmlDocumentView::select_all_text()
{
    if (!impl_->selectable || impl_->runs.empty()) return false;
    impl_->sel_a.run = 0;
    impl_->sel_a.byte = 0;
    impl_->sel_b.run = static_cast<int>(impl_->runs.size()) - 1;
    impl_->sel_b.byte = impl_->runs.back().text.size();
    impl_->sel_on = true;
    return render_frame();
}

bool HtmlDocumentView::has_selection() const
{
    if (!impl_->sel_on) return false;
    int first_run = -1, last_run = -1;
    std::size_t first_byte = 0, last_byte = 0;
    selection_span(first_run, first_byte, last_run, last_byte);
    return first_run >= 0 && (first_run != last_run || first_byte != last_byte);
}

bool HtmlDocumentView::selection_text(std::string& out) const
{
    out.clear();
    if (!has_selection()) return false;
    int first_run = -1, last_run = -1;
    std::size_t first_byte = 0, last_byte = 0;
    selection_span(first_run, first_byte, last_run, last_byte);
    if (first_run < 0) return false;
    float prev_y = impl_->runs[static_cast<std::size_t>(first_run)].y;
    for (int i = first_run; i <= last_run; ++i) {
        const TextRun& r = impl_->runs[static_cast<std::size_t>(i)];
        const std::size_t start = (i == first_run) ? std::min(first_byte, r.text.size()) : 0;
        const std::size_t end = (i == last_run) ? std::min(last_byte, r.text.size()) : r.text.size();
        if (i != first_run && std::fabs(r.y - prev_y) > 2.0f) out.push_back('\n');
        if (end > start) out += r.text.substr(start, end - start);
        prev_y = r.y;
    }
    return !out.empty();
}

void HtmlDocumentView::draw_selection_highlight()
{
    if (!impl_->selectable || !impl_->sel_on || impl_->runs.empty()) return;
    int first_run = -1, last_run = -1;
    std::size_t first_byte = 0, last_byte = 0;
    selection_span(first_run, first_byte, last_run, last_byte);
    if (first_run < 0) return;
    litehtml::web_color color = parse_color(or_default(vars_.accent_soft, "#F7E9DCFF"));
    color.alpha = 0x66;   // 半透明：压住正文仍可读
    auto prefix = [this](int index, std::size_t byte) -> float {
        const TextRun& r = impl_->runs[static_cast<std::size_t>(index)];
        return static_cast<float>(impl_->metrics->text_advance_prefix(
            r.text.c_str(), r.font, std::min(byte, r.text.size())));
    };
    const float scroll = static_cast<float>(impl_->scroll_y);
    for (int i = first_run; i <= last_run; ++i) {
        const TextRun& r = impl_->runs[static_cast<std::size_t>(i)];
        const std::size_t start = (i == first_run) ? std::min(first_byte, r.text.size()) : 0;
        const std::size_t end = (i == last_run) ? std::min(last_byte, r.text.size()) : r.text.size();
        if (end < start) continue;
        const float x0 = r.x + ((i == first_run) ? prefix(i, start) : 0.0f);
        const float x1 = r.x + ((i == last_run) ? prefix(i, end) : r.w);
        litehtml::background_layer layer;
        layer.border_box.x = litehtml::pixel_t(x0);
        layer.border_box.y = litehtml::pixel_t(r.y - scroll);
        layer.border_box.width = litehtml::pixel_t(std::max(1.0f, x1 - x0));
        layer.border_box.height = litehtml::pixel_t(r.h);
        impl_->target->draw_solid_fill(layer, color);
    }
}
} // namespace htmlpanel
