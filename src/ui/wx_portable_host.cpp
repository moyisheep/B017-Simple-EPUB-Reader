#if !defined(__WXMSW__)

#include "wx_portable_host.h"

#include "HostContract.h"   // B2：Linux 适配器——中性宿主契约命令面注册
#include "BookFactory.h"
#include "Book.h"
#include "AppSettings.h"
#include "Theme.h"
#include "Lang.h"
#include "SoftwareBackend.h"
#include <stb_image.h>
#include <lunasvg.h>
#include <unordered_map>

#include <wx/splitter.h>
#include <wx/treectrl.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/bitmap.h>
#include <wx/dnd.h>       // batch17：wxFileDropTarget（拖放打开）
#include <wx/frame.h>     // batch17：open_book 成功后沿父链更新窗口标题
#include <wx/notebook.h>  // batch25：Linux 标签栏接线（wxNotebook 页签）
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/filename.h>
// B5：Linux 宿主主体交互 UI 件
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/clipbrd.h>
#include <wx/dialog.h>
#include <wx/filedlg.h>
#include <wx/listbox.h>
#include <wx/msgdlg.h>
#include <wx/popupwin.h>
#include <wx/settings.h>
#include <wx/spinctrl.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/menu.h>
#include <wx/statusbr.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <fstream>
#include <sstream>

#include "ReadingRecorder.h"
#include "Platform.h"
#include "Tools.h"          // seconds2string / to_lower（纯算法，Linux 可编）
#include <filesystem>

extern AppSettings g_cfg;
extern std::unique_ptr<ReadingRecorder> g_recorder;

namespace ui_portable {

namespace {

class PortableContainer final : public litehtml::document_container {
public:
    PortableContainer(render::IMetrics* m, render::IRenderTarget* rt, int w, int h)
        : m_(m), rt_(rt), w_(w), h_(h) {}

    void set_viewport(int w, int h) { w_ = w; h_ = h; }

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
    litehtml::pixel_t get_default_font_size() const override {
        return static_cast<litehtml::pixel_t>(g_cfg.font_size);
    }
    const char* get_default_font_name() const override { return g_cfg.default_font_name.c_str(); }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker) override {
        rt_->draw_list_marker(marker);
    }
    struct DecodedImg {
        int w = 0;
        int h = 0;
        std::vector<std::uint8_t> rgba;
    };

    void load_image(const char* src, const char* baseurl, bool /*redraw*/) override {
        if (!src || !*src || !book_) return;
        const std::string base = (baseurl && *baseurl) ? baseurl : book_->get_current_dir();
        const std::string key = base + "|" + src;
        if (img_cache_.contains(key)) return;

        auto bin = book_->get_binary(base, src);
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
                    const std::string& url, const std::string& base_url) override {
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
            static_cast<std::size_t>(it->second.w) * 4);
    }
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
    void import_css(std::string& text, const std::string& url, std::string& baseurl) override {
        if (!book_ || !g_cfg.enableCSS) return;
        const std::string base = baseurl.empty() ? book_->get_current_dir() : baseurl;
        auto bin = book_->get_binary(base, url);
        if (!bin.empty()) text.assign(bin.begin(), bin.end());
    }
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

    void set_book(std::shared_ptr<Book> b) { book_ = std::move(b); img_cache_.clear(); }

    // B5：图片窗枚举章节已解码图片（只读视图；key = base|src）。
    const std::unordered_map<std::string, DecodedImg>& images() const { return img_cache_; }

private:
    render::IMetrics* m_;
    render::IRenderTarget* rt_;
    std::shared_ptr<Book> book_;
    std::unordered_map<std::string, DecodedImg> img_cache_;
    int w_, h_;
};

class TocItemData : public wxTreeItemData {
public:
    explicit TocItemData(int idx) : spine_idx(idx) {}
    int spine_idx = 0;
};

// batch17（batch16 遗留-1）：拖放打开——GTK Xdnd 投递 → wxFileDropTarget
// → open_book，取第一个文件（多文件拖入仅打开首个）。
class BookDropTarget final : public wxFileDropTarget {
public:
    bool OnDropFiles(wxCoord, wxCoord, const wxArrayString& files) override {
        if (files.empty()) return false;
        open_book(files[0].ToStdWstring());
        return true;
    }
};

// ---- B5：中性助手 ----

// ColorRGBA8(A,R,G,B) → wxColor；#23/#24 Linux 侧使用处转换收口。
static wxColor rgba8(const ColorRGBA8& c)
{
    return wxColor(c.r, c.g, c.b);
}

static std::string settings_dir()
{
    if (const char* dir = std::getenv("SR_SETTINGS_DIR")) {
        std::string s = dir;
        if (!s.empty() && s.back() != '/') s += '/';
        return s;
    }
    const std::string docs = plat::documents_dir();
    if (docs.empty()) return std::string();
    std::string s = docs + g_cfg.appName;
    if (!s.empty() && s.back() != '/') s += '/';
    return s;
}

static std::wstring u8_to_w(const std::string& s)
{
    const std::u16string u16 = plat::utf8_to_utf16(s);
    std::wstring w;
    w.reserve(u16.size());
    for (char16_t c : u16) w.push_back(static_cast<wchar_t>(c));
    return w;
}

static std::string w_to_u8(const std::wstring& w)
{
    std::u16string u16;
    u16.reserve(w.size());
    for (wchar_t c : w) u16.push_back(static_cast<char16_t>(c));
    return plat::utf16_to_utf8(u16);
}

// 粗粒度 HTML → 纯文本（查找条章节内搜索用；实体仅解常见五项）。
static std::string html_to_plain(const std::string& html)
{
    std::string out;
    out.reserve(html.size());
    bool in_tag = false;
    for (size_t i = 0; i < html.size(); ++i) {
        const char ch = html[i];
        if (ch == '<') { in_tag = true; continue; }
        if (ch == '>') { in_tag = false; continue; }
        if (in_tag) continue;
        if (ch == '&') {
            if (html.compare(i, 5, "&amp;") == 0) { out += '&'; i += 4; continue; }
            if (html.compare(i, 4, "&lt;") == 0)  { out += '<'; i += 3; continue; }
            if (html.compare(i, 4, "&gt;") == 0) { out += '>'; i += 3; continue; }
            if (html.compare(i, 6, "&nbsp;") == 0) { out += ' '; i += 5; continue; }
            if (html.compare(i, 6, "&quot;") == 0) { out += '"'; i += 5; continue; }
        }
        out += ch;
    }
    // 折叠空白
    std::string plain;
    bool last_space = true;
    for (char c : out) {
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!last_space) { plain += ' '; last_space = true; }
        } else {
            plain += c;
            last_space = false;
        }
    }
    return plain;
}

static std::string hex8(const ColorRGBA8& c)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", c.r, c.g, c.b);
    return buf;
}

static std::string hex4f(const Color4F& c)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X",
        static_cast<int>(c.r * 255.0f + 0.5f),
        static_cast<int>(c.g * 255.0f + 0.5f),
        static_cast<int>(c.b * 255.0f + 0.5f));
    return buf;
}

static std::string escape_html(const std::string& s)
{
    std::string o;
    for (char c : s) {
        if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '&') o += "&amp;";
        else o += c;
    }
    return o;
}

// B5：主页 HTML 合成（对齐 AppBootstrap::compose_homepage_html 的纯字符串路径；
// Linux 便携宿主无 g_cHome 容器，直接进主阅读文档管线）。
static std::string compose_homepage_html()
{
    const theme::ThemeTokens& tok = theme::current();
    const std::string bg     = hex8(tok.window_bg);
    const std::string fg     = hex8(tok.text_primary);
    const std::string fg2    = hex8(tok.text_secondary);
    const std::string accent = hex8(tok.accent);
    const std::string border = hex8(tok.border);
    const std::string cardBg = hex4f(tok.content_bg);

    const int64_t seconds = g_recorder ? g_recorder->getTotalTime() : 0;
    const std::string time_txt = w_to_u8(seconds2string(seconds));

    std::string html;
    html += "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\"><style>";
    html += "*{margin:0;padding:0;box-sizing:border-box;}";
    html += "body{background:" + bg + ";color:" + fg + ";line-height:1.6;padding:20px;}";
    html += ".container{width:100%;max-width:760px;background:" + cardBg + ";border:1px solid " + border +
            ";border-radius:12px;padding:28px;margin-top:24px;}";
    html += ".logo{font-size:34px;font-weight:700;text-align:center;color:" + accent + ";}";
    html += ".subtitle{text-align:center;font-size:13px;color:" + fg2 + ";margin:4px 0 24px;}";
    html += ".section{margin-bottom:28px;}";
    html += ".section-title{font-size:20px;color:" + fg + ";margin-bottom:12px;font-weight:600;"
            "border-bottom:2px solid " + accent + ";padding-bottom:8px;}";
    html += "ul{padding-left:18px;}li{margin:6px 0;line-height:1.7;font-size:15px;}";
    html += "</style></head><body><div class=\"container\">";
    html += "<div class=\"logo\">" + w_to_u8(lang::tr_or("home.title", L"Simple Reader")) + "</div>";
    html += "<div class=\"subtitle\">" + w_to_u8(lang::tr_or("home.subtitle", L"轻量本地图书阅读器")) + "</div>";
    html += "<div class=\"section\"><h2 class=\"section-title\">" +
        w_to_u8(lang::tr_or("home.section.time", L"总阅读时长")) + "</h2><ul><li>" + escape_html(time_txt) +
        "</li></ul></div>";
    html += "<div class=\"section\"><h2 class=\"section-title\">" +
        w_to_u8(lang::tr_or("home.section.guide", L"如何开始阅读")) + "</h2><ul>";
    html += "<li>" + w_to_u8(lang::tr_or("home.guide.menu",
        L"菜单栏打开 - 使用顶部菜单栏：文件 → 打开，选择 EPUB 文件")) + "</li>";
    html += "<li>" + w_to_u8(lang::tr_or("home.guide.drag",
        L"拖放打开 - 将 EPUB 文件直接拖放到此窗口即可打开")) + "</li>";
    html += "<li>" + w_to_u8(lang::tr_or("home.guide.dblclick",
        L"双击打开 - 在主页双击即可弹出文件选择")) + "</li>";
    html += "</ul></div></div></body></html>";
    return html;
}

// B5：加载失败错误页（契约 on_book_load_error 通道文案落画布）。
static std::string compose_error_html(const std::string& msg)
{
    std::string html;
    html += "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>";
    html += "body{font-family:sans-serif;background:#f7f7f9;margin:0;}";
    html += ".card{max-width:640px;margin:8vh auto;background:#fff;border:1px solid #e2e2e6;"
            "border-radius:10px;padding:32px 40px;}";
    html += "h1{font-size:22px;color:#d94f3d;margin:0 0 12px;}p{color:#444;line-height:1.7;}";
    html += "</style></head><body><div class=\"card\">";
    html += "<h1>&#9888; " + w_to_u8(lang::tr_or("msg.load_failed_title", L"文件加载失败")) + "</h1>";
    html += "<p>" + w_to_u8(lang::tr_or("msg.load_failed_body",
        L"无法打开该文件：可能是不支持的格式、文件损坏或解包器遇到错误。")) + "</p>";
    html += "<p>" + w_to_u8(lang::tr_or("msg.load_failed_detail", L"详细信息：")) + "<b>" +
        escape_html(msg) + "</b></p>";
    html += "<p>EPUB / MOBI / AZW3 / PDF / DJVU / CHM / CBZ / CBR / TXT / HTML / MD</p>";
    html += "</div></body></html>";
    return html;
}

struct HostState {
    wxSplitterWindow* splitter = nullptr;
    wxTreeCtrl* toc = nullptr;
    wxWindow* canvas = nullptr;
    wxStatusBar* status = nullptr;
    wxMenuBar* menubar = nullptr;

    // batch25：Linux 标签栏接线——快照式标签（路径 + 位置），单渲染宿主复用。
    wxNotebook* tabs = nullptr;
    bool suppressTabEvent = false;
    std::vector<std::wstring> tabPaths;
    std::vector<float> tabScroll;
    std::vector<int> tabSpine;
    std::vector<bool> tabLoaded;
    int activeTab = -1;

    std::unique_ptr<render::IMetrics> metrics;
    std::unique_ptr<render::SoftwareRenderTarget> target;
    std::unique_ptr<PortableContainer> container;
    std::shared_ptr<Book> book;
    litehtml::document::ptr doc;

    int cur_spine = 0;
    float scroll_y = 0.0f;
    float doc_h = 0.0f;
    float zoom = 1.0f;

    // ---- B5：查找条（#2） ----
    wxPanel*    findBar = nullptr;
    wxTextCtrl* findText = nullptr;
    wxListBox*  findHits = nullptr;
    std::vector<size_t> hitOffsets;
    std::string chapterPlain;
    int findSel = -1;

    // ---- B5：tooltip 弹层（#11） ----
    wxPopupTransientWindow* tooltip = nullptr;
    wxStaticText* tooltipLabel = nullptr;
    wxTimer* tooltipTimer = nullptr;
    std::string tooltipPending;
    wxPoint tooltipPos;

    // ---- B5：图片窗（#10） ----
    wxDialog*      imageDlg = nullptr;
    wxStaticBitmap* imageBmp = nullptr;
    wxImage        image;
    double         imageZoom = 1.0;
    wxPoint        imageDrag;
    bool           imageDragging = false;

    // ---- B5：定时器（重排防抖 / 记录 tick / 测试钩子轮询） ----
    wxTimer* relayoutTimer = nullptr;
    wxTimer* recordTimer = nullptr;
    wxTimer* hookTimer = nullptr;

    // ---- B5：状态位 ----
    bool homeActive = false;
    std::string lastError;
    std::function<void()> bookmarksChanged;
} g_host;

static void set_status_text(const std::string& utf8)
{
    if (g_host.status) g_host.status->SetStatusText(wxString::FromUTF8(utf8.c_str()));
}

// 快照离场标签的位置 + 阅读记录（Linux 快照存储；对齐 notebook 切换既有行为）。
static void snapshot_save_active()
{
    if (g_host.activeTab >= 0 && g_host.activeTab < static_cast<int>(g_host.tabPaths.size())) {
        g_host.tabScroll[g_host.activeTab] = g_host.scroll_y;
        g_host.tabSpine[g_host.activeTab] = g_host.cur_spine;
    }
    if (g_recorder && g_recorder->m_book_record.id >= 0) {
        g_recorder->m_book_record.lastSpineId = g_host.cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.scroll_y);
        g_recorder->flushAsync();
    }
}

// ---- B5 交互助手前向声明（定义见匿名命名空间尾部） ----
static void hide_tooltip();
static void show_tooltip_now();
static void schedule_tooltip(const std::string& text, const wxPoint& pos);
static void run_find_impl();
static void jump_to_hit_impl();
static void find_next_impl(bool forward);
static void close_find_bar_impl();

void render_current_chapter() {
    if (!g_host.canvas) return;
    const wxSize sz = g_host.canvas->GetClientSize();
    const int w = std::max(1, sz.GetWidth());
    const int h = std::max(1, sz.GetHeight());

    if (!g_host.metrics) g_host.metrics = render::create_software_metrics();
    if (!g_host.target)  g_host.target = render::create_software_target(w, h);
    if (!g_host.container)
        g_host.container = std::make_unique<PortableContainer>(g_host.metrics.get(), g_host.target.get(), w, h);

    g_host.container->set_viewport(w, h);

    std::string html;
    if (g_host.book) {
        const auto& spine = g_host.book->get_spine();
        if (!spine.empty()) {
            const int idx = std::clamp(g_host.cur_spine, 0, static_cast<int>(spine.size()) - 1);
            html = g_host.book->get_string(spine[idx].href);
        }
        g_host.homeActive = false;
    }
    if (html.empty()) {
        // B5：无书兜底 = 主页（或错误页）；纯字符串合成，不碰容器/窗口通道。
        html = g_host.lastError.empty() ? compose_homepage_html() : compose_error_html(g_host.lastError);
        g_host.homeActive = g_host.lastError.empty();
    }
    g_host.chapterPlain = html_to_plain(html);

    const std::string user_css =
        "body{font-size:" + std::to_string(g_cfg.font_size) + "px;line-height:" +
        std::to_string(g_cfg.line_height) + ";margin:16px;}";
    g_host.doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 },
        g_host.container.get(), litehtml::master_css, user_css);

    if (g_host.doc) {
        const int layout_w = std::max(200, std::min(w, g_cfg.document_width));
        g_host.doc->render(static_cast<litehtml::pixel_t>(layout_w));
        g_host.doc_h = static_cast<float>(g_host.doc->height());
    } else {
        g_host.doc_h = 0.0f;
    }
    g_host.scroll_y = std::clamp(g_host.scroll_y, 0.0f, std::max(0.0f, g_host.doc_h - h));
    g_host.canvas->Refresh(false);
}

void on_paint(wxPaintEvent&) {
    if (!g_host.canvas) return;
    wxPaintDC dc(g_host.canvas);
    const wxSize sz = g_host.canvas->GetClientSize();
    const int w = std::max(1, sz.GetWidth());
    const int h = std::max(1, sz.GetHeight());

    if (!g_host.target || !g_host.doc) return;
    g_host.target->begin(w, h);
    const auto& tok = theme::current();
    g_host.target->clear_background({
        static_cast<std::uint8_t>(tok.content_bg.r * 255.0f),
        static_cast<std::uint8_t>(tok.content_bg.g * 255.0f),
        static_cast<std::uint8_t>(tok.content_bg.b * 255.0f),
        255
    });
    g_host.target->set_transform_scale(g_host.zoom, g_host.zoom, 0.0f, 0.0f);
    litehtml::position clip{ 0, 0, static_cast<float>(w) / g_host.zoom, static_cast<float>(h) / g_host.zoom };
    g_host.doc->draw(0, 0, -g_host.scroll_y, &clip);
    g_host.target->end();

    const auto& rgba = g_host.target->rgba();
    if (rgba.size() < static_cast<std::size_t>(w) * h * 4) return;
    wxImage img(w, h);
    unsigned char* dst = img.GetData();
    for (int i = 0; i < w * h; ++i) {
        dst[i * 3 + 0] = rgba[i * 4 + 0];
        dst[i * 3 + 1] = rgba[i * 4 + 1];
        dst[i * 3 + 2] = rgba[i * 4 + 2];
    }
    dc.DrawBitmap(wxBitmap(img), 0, 0, false);
}

// B2 Linux 适配器：把中性宿主契约命令面接到 g_host 状态。钳制口径对齐
// Windows RenderHost.cpp 命令面（字号 8..72 / 行距 1.0..3.0 / 宽度 300..2000 /
// 缩放 0.25..5.0）；异步回调槽位留空桩，worker 链路随 B4 接线。
void register_portable_contract()
{
    host::Contract c;
    c.reload = [] { render_current_chapter(); };
    c.font_size_step = [](float delta) {
        g_cfg.font_size = std::clamp(g_cfg.font_size + static_cast<int>(delta), 8, 72);
        render_current_chapter();
    };
    c.font_size_reset = [] {
        g_cfg.font_size = g_cfg.default_font_size;
        render_current_chapter();
    };
    c.line_height_step = [](float delta) {
        g_cfg.line_height = std::clamp(g_cfg.line_height + delta, 1.0f, 3.0f);
        render_current_chapter();
    };
    c.line_height_reset = [] {
        g_cfg.line_height = g_cfg.default_line_height;
        render_current_chapter();
    };
    c.doc_width_step = [](float delta) {
        g_cfg.document_width = std::clamp(g_cfg.document_width + static_cast<int>(delta), 300, 2000);
        render_current_chapter();
    };
    c.doc_width_reset = [] {
        g_cfg.document_width = g_cfg.default_document_width;
        render_current_chapter();
    };
    c.zoom_step = [](float delta) {
        g_host.zoom = std::clamp(g_host.zoom + delta, 0.25f, 5.0f);
        if (g_host.canvas) g_host.canvas->Refresh(false);
    };
    c.zoom_reset = [] {
        g_host.zoom = 1.0f;
        if (g_host.canvas) g_host.canvas->Refresh(false);
    };
    c.goto_spine = [](int spine_id) {
        if (!g_host.book) return;
        const auto& spine = g_host.book->get_spine();
        if (spine.empty()) return;
        g_host.cur_spine = std::clamp(spine_id, 0, static_cast<int>(spine.size()) - 1);
        g_host.scroll_y = 0.0f;
        render_current_chapter();
    };
    c.is_book_loaded = [] { return static_cast<bool>(g_host.book); };

    // B5：加载失败契约槽位——中性 Payload.message(UTF-8) 接错误页 + 状态栏文案。
    c.on_book_load_error = [](const notify::Payload& p) {
        g_host.lastError = p.message.empty() ? std::string("load failed") : p.message;
        g_host.book.reset();
        g_host.homeActive = false;
        if (g_recorder) g_recorder->flushAsync();
        render_current_chapter();
        set_status_text(g_host.lastError);
    };

    // B5：标签实例 API 契约面 → Linux 快照式标签存储（路径 + 位置 + 已载标记）。
    c.tabs_rebuild = [](const std::vector<std::wstring>& paths) {
        g_host.tabPaths.clear();
        g_host.tabScroll.clear();
        g_host.tabSpine.clear();
        g_host.tabLoaded.clear();
        if (g_host.tabs) {
            g_host.suppressTabEvent = true;
            g_host.tabs->DeleteAllPages();
            g_host.suppressTabEvent = false;
        }
        for (const auto& p : paths) {
            g_host.tabPaths.push_back(p);
            g_host.tabScroll.push_back(0.0f);
            g_host.tabSpine.push_back(0);
            g_host.tabLoaded.push_back(false);
            if (g_host.tabs) g_host.tabs->AddPage(new wxPanel(g_host.tabs),
                wxFileName(p).GetFullName(), false);
        }
        g_host.activeTab = paths.empty() ? -1 : 0;
        if (!paths.empty()) open_book(paths.front());
    };
    c.tabs_add_instance = [](const std::wstring& p) -> int {
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == p) return static_cast<int>(i);
        if (static_cast<int>(g_host.tabPaths.size()) >= 8) return -1;
        g_host.tabPaths.push_back(p);
        g_host.tabScroll.push_back(0.0f);
        g_host.tabSpine.push_back(0);
        g_host.tabLoaded.push_back(false);
        if (g_host.tabs) g_host.tabs->AddPage(new wxPanel(g_host.tabs),
            wxFileName(p).GetFullName(), false);
        return static_cast<int>(g_host.tabPaths.size()) - 1;
    };
    c.tabs_switch = [](int idx) -> bool {
        if (idx < 0 || idx >= static_cast<int>(g_host.tabPaths.size())) return false;
        snapshot_save_active();
        open_book(g_host.tabPaths[idx]);
        g_host.tabLoaded[idx] = true;
        g_host.activeTab = idx;
        return true;
    };
    c.tabs_close = [](int idx) {
        if (idx < 0 || idx >= static_cast<int>(g_host.tabPaths.size())) return;
        g_host.tabPaths.erase(g_host.tabPaths.begin() + idx);
        g_host.tabScroll.erase(g_host.tabScroll.begin() + idx);
        g_host.tabSpine.erase(g_host.tabSpine.begin() + idx);
        g_host.tabLoaded.erase(g_host.tabLoaded.begin() + idx);
        if (g_host.tabs) {
            g_host.suppressTabEvent = true;
            g_host.tabs->DeletePage(idx);
            g_host.suppressTabEvent = false;
        }
        if (g_host.activeTab == idx) g_host.activeTab = -1;
        else if (g_host.activeTab > idx) --g_host.activeTab;
    };
    c.tabs_find_path = [](const std::wstring& p) -> int {
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == p) return static_cast<int>(i);
        return -1;
    };
    c.tabs_last_switch_us = [] { return 0; };   // 快照存储无实例切换计时

    c.destroy_host = [] {
        g_host.book.reset();
        g_host.doc.reset();
        g_host.container.reset();
        g_host.target.reset();
        g_host.metrics.reset();
        g_host.scroll_y = 0.0f;
        g_host.cur_spine = 0;
        g_host.zoom = 1.0f;
        g_host.homeActive = false;
        g_host.lastError.clear();
        hide_tooltip();
        if (g_host.findBar) g_host.findBar->Hide();
    };
    host::set_contract(std::move(c));
}

// ================= B5：tooltip 弹层（#11） =================

static void hide_tooltip()
{
    if (g_host.tooltip && g_host.tooltip->IsShown()) g_host.tooltip->Hide();
    if (g_host.tooltipTimer) g_host.tooltipTimer->Stop();
}

static void show_tooltip_now()
{
    if (!g_host.tooltip || g_host.tooltipPending.empty()) return;
    g_host.tooltipLabel->SetLabel(wxString::FromUTF8(g_host.tooltipPending.c_str()));
    g_host.tooltip->Fit();
    g_host.tooltip->Position(g_host.tooltipPos + wxPoint(12, 16), wxSize(0, 0));
    g_host.tooltip->Show();
}

static void schedule_tooltip(const std::string& text, const wxPoint& pos)
{
    g_host.tooltipPending = text;
    g_host.tooltipPos = pos;
    if (g_host.tooltipTimer) {
        g_host.tooltipTimer->Stop();
        g_host.tooltipTimer->StartOnce(g_cfg.tooltip_delay_ms > 0 ? g_cfg.tooltip_delay_ms : 300);
    }
}

// ================= B5：查找条（#2 章节内命中） =================

static void run_find_impl()
{
    if (!g_host.findText || !g_host.findHits) return;
    const std::string q = to_lower(w_to_u8(g_host.findText->GetValue().ToStdWstring()));
    g_host.hitOffsets.clear();
    g_host.findHits->Clear();
    g_host.findSel = -1;
    if (q.empty()) return;

    const std::string plain = g_host.chapterPlain;
    const std::string hay = to_lower(plain);
    size_t pos = 0;
    while ((pos = hay.find(q, pos)) != std::string::npos) {
        g_host.hitOffsets.push_back(pos);
        const size_t begin = std::max<size_t>(0, pos - 12);
        std::string snip = plain.substr(begin, q.size() + 24);
        g_host.findHits->Append(wxString::FromUTF8(snip.c_str()));
        pos += q.size();
    }
    if (!g_host.hitOffsets.empty()) {
        g_host.findSel = 0;
        g_host.findHits->SetSelection(0);
        jump_to_hit_impl();
    }
}

static void jump_to_hit_impl()
{
    if (!g_host.findHits || g_host.hitOffsets.empty()) return;
    const int sel = g_host.findHits->GetSelection();
    if (sel < 0) return;
    g_host.findSel = sel;
    const size_t off = g_host.hitOffsets[sel];
    const size_t total = std::max<size_t>(1, g_host.chapterPlain.size());
    const float ratio = static_cast<float>(off) / static_cast<float>(total);
    const int vh = g_host.canvas ? std::max(1, g_host.canvas->GetClientSize().GetHeight()) : 1;
    g_host.scroll_y = std::clamp(ratio * g_host.doc_h, 0.0f,
        std::max(0.0f, g_host.doc_h - vh));
    if (g_host.canvas) g_host.canvas->Refresh(false);
}

static void find_next_impl(bool forward)
{
    if (g_host.hitOffsets.empty()) { run_find_impl(); return; }
    const int n = static_cast<int>(g_host.hitOffsets.size());
    int next = g_host.findSel;
    next = forward ? (next + 1) % n : (next - 1 + n) % n;
    g_host.findSel = next;
    g_host.findHits->SetSelection(next);
    jump_to_hit_impl();
}

static void close_find_bar_impl()
{
    if (g_host.findBar) g_host.findBar->Hide();
    if (g_host.canvas) g_host.canvas->SetFocus();
}

} // namespace

wxWindow* create_host(wxWindow* parent) {
    // batch23 遗留 / batch25：portable host 启动即载入全局设置（TOML），确保
    // 主题/字号/状态栏等偏好在 Linux 侧同样保留（与 wx_main.cpp:46 对齐）。
    g_cfg.load_global();

    if (!g_recorder) {
        const std::string docs = plat::documents_dir();
        if (!docs.empty()) {
            std::filesystem::path dbPath = std::filesystem::path(reinterpret_cast<const char8_t*>(docs.c_str())) / g_cfg.appName / "data";
            g_recorder = std::make_unique<ReadingRecorder>(dbPath);
        }
    }
    // batch25：根面板 + 竖向 sizer——顶部标签条（单标签时隐藏）+ 下部分栏宿主。
    // create_host 返回值仅供判空，调用方未将其加入 sizer，故此处自建根布局。
    wxPanel* root = new wxPanel(parent, wxID_ANY);
    auto* rootSizer = new wxBoxSizer(wxVERTICAL);
    g_host.tabs = new wxNotebook(root, wxID_ANY);
    g_host.tabs->Hide();   // 单标签自动隐藏
    rootSizer->Add(g_host.tabs, 0, wxEXPAND);

    g_host.splitter = new wxSplitterWindow(root, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_LIVE_UPDATE);
    rootSizer->Add(g_host.splitter, 1, wxEXPAND);
    root->SetSizer(rootSizer);

    // 让根面板铺满父 frame（frame 本身无 sizer）
    auto* frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(root, 1, wxEXPAND);
    parent->SetSizer(frameSizer);

    g_host.toc = new wxTreeCtrl(g_host.splitter, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                wxTR_DEFAULT_STYLE | wxTR_HIDE_ROOT);
    g_host.canvas = new wxWindow(g_host.splitter, wxID_ANY);
    g_host.canvas->SetBackgroundStyle(wxBG_STYLE_PAINT);

    g_host.canvas->Bind(wxEVT_PAINT, on_paint);
    // B5：尺寸变化 60ms 防抖重排（避免 GTK 拖动分栏时逐帧重建文档）。
    g_host.relayoutTimer = new wxTimer(g_host.canvas);
    g_host.canvas->Bind(wxEVT_SIZE, [](wxSizeEvent& e) {
        e.Skip();
        if (g_host.relayoutTimer && !g_host.relayoutTimer->IsRunning())
            g_host.relayoutTimer->StartOnce(60);
    });
    g_host.canvas->Bind(wxEVT_MOUSEWHEEL, [](wxMouseEvent& e) {
        if (e.ControlDown()) {
            zoom_delta(e.GetWheelRotation() > 0 ? 1.1f : (1.0f / 1.1f));
        } else {
            scroll_by(e.GetWheelRotation() > 0 ? -80 : 80);
        }
    });
    // B5：画布键盘导航（PgUp/PgDn/Home/End/方向键/空格）；快捷键由帧加速器表映射。
    g_host.canvas->Bind(wxEVT_KEY_DOWN, [](wxKeyEvent& e) {
        switch (e.GetKeyCode()) {
        case WXK_PAGEUP:   page_delta(-1); return;
        case WXK_PAGEDOWN: page_delta(+1); return;
        case WXK_HOME:      g_host.scroll_y = 0.0f; g_host.canvas->Refresh(false); return;
        case WXK_END:       if (g_host.doc_h > 0) g_host.scroll_y = g_host.doc_h; g_host.canvas->Refresh(false); return;
        case WXK_UP:        scroll_by(-40); return;
        case WXK_DOWN:     scroll_by(+40); return;
        case WXK_SPACE:    page_delta(+1); return;
        default: break;
        }
        e.Skip();
    });
    // B5：主页双击 → 打开文件对话框（对齐 Win 首页双击链路）。
    g_host.canvas->Bind(wxEVT_LEFT_DCLICK, [](wxMouseEvent&) {
        if (!g_host.book) open_file_dialog();
    });

    g_host.toc->Bind(wxEVT_TREE_SEL_CHANGED, [](wxTreeEvent& e) {
        if (auto* d = dynamic_cast<TocItemData*>(g_host.toc->GetItemData(e.GetItem()))) {
            g_host.cur_spine = d->spine_idx;
            g_host.scroll_y = 0.0f;
            render_current_chapter();
        }
    });
    // B5：目录悬停 → 状态栏章节名 + tooltip 延迟弹层（#4/#11 通道接线）。
    g_host.toc->Bind(wxEVT_MOTION, [](wxMouseEvent& e) {
        wxTreeItemId item = g_host.toc->HitTest(e.GetPosition());
        if (!item.IsOk()) { hide_tooltip(); e.Skip(); return; }
        if (g_host.toc->GetItemData(item)) {
            const wxString label = g_host.toc->GetItemText(item);
            set_status_text(w_to_u8(label.ToStdWstring()));
            schedule_tooltip(w_to_u8(label.ToStdWstring()), g_host.toc->ClientToScreen(e.GetPosition()));
        }
        e.Skip();
    });
    g_host.toc->Bind(wxEVT_LEAVE_WINDOW, [](wxMouseEvent&) { hide_tooltip(); });

    // batch25：标签页切换——快照当前位置，重新 open_book 目标（快照语义，
    // Linux 无 VirtualDoc 实例层，沿用阶段 1 record 恢复链）。
    g_host.tabs->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [](wxBookCtrlEvent& e) {
        if (g_host.suppressTabEvent) { e.Skip(); return; }
        const int sel = static_cast<int>(e.GetSelection());
        if (sel < 0 || sel >= static_cast<int>(g_host.tabPaths.size())) { e.Skip(); return; }
        snapshot_save_active();
        g_host.activeTab = sel;
        open_book(g_host.tabPaths[sel]);
        e.Skip();
    });

    // batch17：拖放目标挂在画布/目录树/分栏窗口三处（GTK 按最深注册窗口
    // 命中，children 未注册时事件落到父窗口）
    g_host.canvas->SetDropTarget(new BookDropTarget());
    g_host.toc->SetDropTarget(new BookDropTarget());
    g_host.splitter->SetDropTarget(new BookDropTarget());

    // B5：查找条（#2）——默认隐藏，Ctrl+F 弹出；章节内文本命中 + 列表跳转。
    g_host.findBar = new wxPanel(root, wxID_ANY);
    auto* findSizer = new wxBoxSizer(wxHORIZONTAL);
    g_host.findText = new wxTextCtrl(g_host.findBar, wxID_ANY, wxEmptyString,
                                     wxDefaultPosition, wxSize(220, -1),
                                     wxTE_PROCESS_ENTER);
    auto* btnPrev  = new wxButton(g_host.findBar, wxID_ANY, L"‹");
    auto* btnNext  = new wxButton(g_host.findBar, wxID_ANY, L"›");
    auto* btnClose = new wxButton(g_host.findBar, wxID_CANCEL, L"×");
    g_host.findHits = new wxListBox(g_host.findBar, wxID_ANY, wxDefaultPosition, wxSize(260, 90));
    findSizer->Add(g_host.findText, 0, wxALIGN_CENTER | wxALL, 4);
    findSizer->Add(btnPrev, 0, wxALIGN_CENTER | wxALL, 2);
    findSizer->Add(btnNext, 0, wxALIGN_CENTER | wxALL, 2);
    findSizer->Add(g_host.findHits, 1, wxALIGN_CENTER | wxALL, 4);
    findSizer->Add(btnClose, 0, wxALIGN_CENTER | wxALL, 4);
    g_host.findBar->SetSizer(findSizer);
    g_host.findBar->Hide();
    rootSizer->Insert(1, g_host.findBar, 0, wxEXPAND);

    g_host.findText->Bind(wxEVT_TEXT, [](wxCommandEvent&) { run_find_impl(); });
    g_host.findText->Bind(wxEVT_TEXT_ENTER, [](wxCommandEvent&) { find_next_impl(true); });
    btnPrev->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { find_next_impl(false); });
    btnNext->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { find_next_impl(true); });
    btnClose->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { close_find_bar_impl(); });
    g_host.findHits->Bind(wxEVT_LISTBOX, [](wxCommandEvent&) { jump_to_hit_impl(); });

    // B5：tooltip 弹层（#11）——延迟定时器入 wxTimer；内容经 offscreen 位图通道等价。
    g_host.tooltip = new wxPopupTransientWindow(g_host.canvas);
    g_host.tooltipLabel = new wxStaticText(g_host.tooltip, wxID_ANY, wxEmptyString);
    // #23/#24：Linux 侧 ColorRGBA8 token 在使用处转 wxColor（rgba8），头文件不碰 GDI。
    {
        const theme::ThemeTokens& tt = theme::current();
        g_host.tooltipLabel->SetBackgroundColour(rgba8(tt.hover_bg));
        g_host.tooltipLabel->SetForegroundColour(rgba8(tt.text_primary));
    }
    auto* ttSizer = new wxBoxSizer(wxVERTICAL);
    ttSizer->Add(g_host.tooltipLabel, 1, wxALL, 4);
    g_host.tooltip->SetSizer(ttSizer);
    g_host.tooltipTimer = new wxTimer(g_host.canvas);
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) { show_tooltip_now(); },
                        g_host.tooltipTimer->GetId());

    // B5：重排防抖 / 记录 tick / 测试钩子轮询定时器。
    // 注意：wxEVT_TIMER 投递给定时器 owner（canvas），事件须 Bind 在 owner 上并按
    // timer id 分派；Bind 在 timer 对象自身不会收到回调（对齐 Win 壳 MainFrame 模式）。
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) { render_current_chapter(); },
                        g_host.relayoutTimer->GetId());
    g_host.recordTimer = new wxTimer(g_host.canvas);
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) { snapshot_save_active(); },
                        g_host.recordTimer->GetId());
    g_host.recordTimer->Start(g_cfg.record_update_interval_ms > 0 ? g_cfg.record_update_interval_ms : 1000);
    g_host.hookTimer = new wxTimer(g_host.canvas);
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) { poll_test_hooks(); },
                        g_host.hookTimer->GetId());
    g_host.hookTimer->Start(500);

    if (g_cfg.displayTOC) {
        g_host.splitter->SplitVertically(g_host.toc, g_host.canvas, 220);
    } else {
        g_host.toc->Hide();
        g_host.splitter->Initialize(g_host.canvas);
    }
    render_current_chapter();
    register_portable_contract();   // B2：中性宿主契约命令面接线
    return root;
}

bool open_book(const std::wstring& path) {
    auto b = BookFactory::create(path);
    if (!b || !b->load(path)) {
        // B5：失败文案经契约 on_book_load_error 通道落错误页（Payload.message）。
        notify::Payload p;
        p.message = b ? b->get_error() : std::string("unsupported format");
        if (p.message.empty()) p.message = "load failed";
        host::on_book_load_error(p);
        return false;
    }
    g_host.lastError.clear();
    g_host.homeActive = false;

    // batch25：登记标签（快照语义）。同一路径只登记一次；程序性页切换不重入。
    if (g_host.tabs)
    {
        int existing = -1;
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == path) { existing = static_cast<int>(i); break; }
        if (existing < 0 && static_cast<int>(g_host.tabPaths.size()) < 8)
        {
            g_host.tabPaths.push_back(path);
            g_host.tabScroll.push_back(0.0f);
            g_host.tabSpine.push_back(0);
            g_host.tabLoaded.push_back(false);
            const wxString leaf = wxFileName(path).GetFullName();
            g_host.tabs->AddPage(new wxPanel(g_host.tabs), leaf, false);
            existing = static_cast<int>(g_host.tabPaths.size()) - 1;
        }
        if (existing >= 0 && g_host.tabs->GetSelection() != existing)
        {
            g_host.suppressTabEvent = true;
            g_host.tabs->SetSelection(existing);
            g_host.activeTab = existing;
            g_host.suppressTabEvent = false;
        }
        if (g_host.tabPaths.size() > 1 && !g_host.tabs->IsShown())
        {
            g_host.tabs->Show();
            g_host.tabs->GetParent()->Layout();
        }
    }

    // batch25 验证探针：SR_SETTINGS_DIR 存在时写标签数 + load_global 后的字号，
    // 供 xvfb 自动化断言"标签栏接线 + 设置保留生效"。
    if (const char* dir = std::getenv("SR_SETTINGS_DIR")) {
        const std::string probe = std::string(dir) + "/sr_linux_tabs.txt";
        if (FILE* f = std::fopen(probe.c_str(), "w")) {
            std::fprintf(f, "tabs=%zu font_size=%d\n",
                         g_host.tabPaths.size(), static_cast<int>(g_cfg.font_size));
            std::fclose(f);
        }
    }

    g_host.book = b;
    g_host.cur_spine = 0;
    g_host.scroll_y = 0.0f;
    for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
        if (g_host.tabPaths[i] == path && i < g_host.tabLoaded.size())
            g_host.tabLoaded[i] = true;
    if (g_recorder) {
        g_recorder->openBook(b->get_book_path());
        const int max_sp = std::max(0, static_cast<int>(b->get_spine().size()) - 1);
        g_host.cur_spine = std::clamp(g_recorder->m_book_record.lastSpineId, 0, max_sp);
        g_host.scroll_y = static_cast<float>(std::max(0, g_recorder->m_book_record.lastOffset));
    }
    if (g_host.container) g_host.container->set_book(b);

    if (g_host.toc) {
        g_host.toc->DeleteAllItems();
        wxTreeItemId root = g_host.toc->AddRoot(L"TOC");
        const auto& spine = b->get_spine();
        for (size_t i = 0; i < spine.size(); ++i) {
            std::string label = b->get_chapter_name_by_id(static_cast<int>(i));
            if (label.empty()) label = "Chapter " + std::to_string(i + 1);
            g_host.toc->AppendItem(root, wxString::FromUTF8(label.c_str()), -1, -1,
                                   new TocItemData(static_cast<int>(i)));
        }
    }
    render_current_chapter();
    // batch17：立即冲刷挂起的重绘（gdk_window_process_updates）。wxGTK 下
    // Refresh 排队的 damage 若并入 GTK 首轮全量绘制周期，实测可能被裁剪
    // 丢弃，画布停留在未绘制状态；Update() 强制同步出图，三种开书入口
    // （argv/菜单/拖放）统一受益。
    if (g_host.canvas) g_host.canvas->Update();
    // batch16 遗留-3：窗口标题随书名更新（沿父链找 wxFrame；argv/菜单/拖放
    // 三种入口统一在此生效）
    for (wxWindow* w = g_host.canvas; w; w = w->GetParent()) {
        if (auto* frame = dynamic_cast<wxFrame*>(w)) {
            frame->SetTitle(L"SimpleReader - " + wxString(path.c_str()));
            break;
        }
    }
    return true;
}

void layout_host() {
    if (g_host.tabs && g_host.tabs->GetParent())
        g_host.tabs->GetParent()->Layout();
    if (g_host.splitter) g_host.splitter->Layout();
    render_current_chapter();
}

void refresh_view() {
    if (g_host.canvas) g_host.canvas->Refresh(false);
}

void apply_theme_and_relayout() {
    render_current_chapter();
}

void toggle_toc(bool show) {
    if (!g_host.splitter || !g_host.toc || !g_host.canvas) return;
    if (show && !g_host.splitter->IsSplit()) {
        g_host.toc->Show();
        g_host.splitter->SplitVertically(g_host.toc, g_host.canvas, 220);
    } else if (!show && g_host.splitter->IsSplit()) {
        g_host.splitter->Unsplit(g_host.toc);
    }
}

void scroll_by(int dy) {
    if (!g_host.canvas) return;
    const int h = std::max(1, g_host.canvas->GetClientSize().GetHeight());
    g_host.scroll_y = std::clamp(g_host.scroll_y + static_cast<float>(dy),
                                 0.0f, std::max(0.0f, g_host.doc_h - h));
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = g_host.cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.scroll_y);
    }
    g_host.canvas->Refresh(false);
}

void page_delta(int delta) {
    if (!g_host.canvas) return;
    const int h = std::max(1, g_host.canvas->GetClientSize().GetHeight());
    scroll_by(delta * std::max(100, h - 40));
}

void zoom_delta(float factor) {
    g_host.zoom = std::clamp(g_host.zoom * factor, 0.25f, 4.0f);
    if (g_host.canvas) g_host.canvas->Refresh(false);
}

void zoom_reset() {
    g_host.zoom = 1.0f;
    if (g_host.canvas) g_host.canvas->Refresh(false);
}

void font_size_delta(int delta) {
    g_cfg.font_size = std::clamp(g_cfg.font_size + delta, 8, 48);
    render_current_chapter();
}

// ============================================================================
// B5：壳层公开命令面（菜单 / 快捷键调用）
// ============================================================================

namespace {

static wxFrame* parent_frame()
{
    for (wxWindow* w = g_host.canvas; w; w = w->GetParent())
        if (auto* f = dynamic_cast<wxFrame*>(w)) return f;
    return nullptr;
}

static void write_test_snapshot()
{
    const std::string dir = settings_dir();
    if (dir.empty()) return;
    std::ofstream f(dir + "sr_tab_snapshot.txt");
    if (!f) return;
    for (size_t i = 0; i < g_host.tabPaths.size(); ++i) {
        f << i << '\t' << w_to_u8(g_host.tabPaths[i]) << '\t'
          << g_host.tabScroll[i] << '\t' << "0\t0\t"
          << (i < g_host.tabLoaded.size() && g_host.tabLoaded[i] ? 1 : 0) << '\n';
    }
}

} // namespace

void attach_status_bar(wxStatusBar* sb) { g_host.status = sb; }
void attach_menu_bar(wxMenuBar* mb) { g_host.menubar = mb; }

bool is_book_loaded() { return static_cast<bool>(g_host.book); }

int tab_count() { return static_cast<int>(g_host.tabPaths.size()); }
int tab_active() { return g_host.activeTab; }

void set_bookmarks_changed_sink(std::function<void()> sink)
{
    g_host.bookmarksChanged = std::move(sink);
}

void open_file_dialog()
{
    wxFileDialog dlg(parent_frame(), L"打开书籍", wxEmptyString, wxEmptyString,
        L"支持的格式 (*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr)"
        L"|*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr"
        L"|所有文件 (*.*)|*.*",
        wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() == wxID_OK) open_book(dlg.GetPath().ToStdWstring());
}

void show_homepage()
{
    g_host.book.reset();
    g_host.lastError.clear();
    render_current_chapter();
}

void open_find_bar()
{
    if (!g_host.findBar) return;
    g_host.findBar->Show();
    g_host.findBar->GetParent()->Layout();
    if (g_host.findText) { g_host.findText->SetFocus(); g_host.findText->SelectAll(); }
}

void close_find_bar() { close_find_bar_impl(); }
void find_next(bool forward) { find_next_impl(forward); }

// ---- 偏好设置（#39：Linux 对等接线；持久化与 Win 壳同源 g_cfg TOML） ----
void show_preferences_dialog()
{
    wxDialog dlg(parent_frame(), wxID_ANY, L"偏好设置", wxDefaultPosition, wxSize(400, -1));
    auto* root = new wxBoxSizer(wxVERTICAL);
    auto* grid = new wxFlexGridSizer(2, 10, 10);

    auto* spinFont = new wxSpinCtrl(&dlg, wxID_ANY, std::to_string(g_cfg.font_size),
        wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 8, 72, g_cfg.font_size);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, L"字号"));
    grid->Add(spinFont);

    auto* spinLine = new wxSpinCtrlDouble(&dlg, wxID_ANY, wxEmptyString,
        wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 1.0, 3.0, g_cfg.line_height, 0.1);
    spinLine->SetIncrement(0.1);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, L"行距"));
    grid->Add(spinLine);

    const wxString themes[5] = { L"白天", L"棕褐", L"夜间", L"豆沙绿", L"高对比" };
    auto* comboTheme = new wxChoice(&dlg, wxID_ANY, wxDefaultPosition, wxDefaultSize, 5, themes);
    comboTheme->SetSelection(std::clamp(g_cfg.theme_id, 0, 4));
    grid->Add(new wxStaticText(&dlg, wxID_ANY, L"主题"));
    grid->Add(comboTheme);

    auto* chkToc = new wxCheckBox(&dlg, wxID_ANY, L"显示目录");
    chkToc->SetValue(g_cfg.displayTOC);
    auto* chkStatus = new wxCheckBox(&dlg, wxID_ANY, L"显示状态栏");
    chkStatus->SetValue(g_cfg.displayStatusBar);
    auto* chkScroll = new wxCheckBox(&dlg, wxID_ANY, L"显示滚动条");
    chkScroll->SetValue(g_cfg.displayScrollBar);
    auto* chkMenu = new wxCheckBox(&dlg, wxID_ANY, L"显示菜单栏");
    chkMenu->SetValue(g_cfg.displayMenuBar);
    auto* chkRestore = new wxCheckBox(&dlg, wxID_ANY, L"启动时恢复上次标签会话");
    chkRestore->SetValue(g_cfg.restore_last_tabs);

    root->Add(grid, 0, wxALL, 10);
    root->Add(chkToc, 0, wxLEFT | wxRIGHT, 10);
    root->Add(chkStatus, 0, wxLEFT | wxRIGHT, 10);
    root->Add(chkScroll, 0, wxLEFT | wxRIGHT, 10);
    root->Add(chkMenu, 0, wxLEFT | wxRIGHT, 10);
    root->Add(chkRestore, 0, wxLEFT | wxRIGHT, 10);

    auto* btns = dlg.CreateButtonSizer(wxOK | wxCANCEL);
    root->Add(btns, 0, wxALL | wxEXPAND, 10);
    dlg.SetSizer(root);
    dlg.Fit();

    if (dlg.ShowModal() != wxID_OK) return;

    g_cfg.font_size = spinFont->GetValue();
    g_cfg.line_height = static_cast<float>(spinLine->GetValue());
    theme::apply(comboTheme->GetSelection());
    g_cfg.displayTOC = chkToc->GetValue();
    g_cfg.displayStatusBar = chkStatus->GetValue();
    g_cfg.displayScrollBar = chkScroll->GetValue();
    g_cfg.displayMenuBar = chkMenu->GetValue();
    g_cfg.restore_last_tabs = chkRestore->GetValue();
    g_cfg.save_global();

    toggle_toc(g_cfg.displayTOC);
    if (g_host.menubar) g_host.menubar->Show(g_cfg.displayMenuBar);
    render_current_chapter();
}

// ---- 阅读统计（#6 框架：只读记录汇总；D2D 图表渲染顺延 B6） ----
void show_stats_dialog()
{
    wxDialog dlg(parent_frame(), wxID_ANY, L"阅读统计", wxDefaultPosition, wxSize(420, -1));
    auto* root = new wxBoxSizer(wxVERTICAL);

    const int64_t totalSec = g_recorder ? g_recorder->getTotalTime() : 0;
    const BookRecord& rec = g_recorder ? g_recorder->m_book_record : BookRecord{};

    std::ostringstream os;
    os << "总阅读时长：" << w_to_u8(seconds2string(totalSec)) << "\n"
       << "当前书打开次数：" << rec.openCount << "\n"
       << "当前书字数：" << rec.totalWords << "\n"
       << "当前章节：" << g_host.cur_spine + 1 << " / 偏移：" << static_cast<int>(g_host.scroll_y);
    root->Add(new wxStaticText(&dlg, wxID_ANY, wxString::FromUTF8(os.str().c_str())),
        0, wxALL, 10);

    auto* frags = new wxListBox(&dlg, wxID_ANY, wxDefaultPosition, wxSize(380, 140));
    if (g_recorder) {
        for (const auto& f : g_recorder->m_time_frag) {
            std::string line = f.title.empty() ? f.path : f.title;
            if (!f.chapter.empty()) line += " — " + f.chapter;
            frags->Append(wxString::FromUTF8(line.c_str()));
        }
    }
    root->Add(frags, 1, wxALL | wxEXPAND, 10);
    root->Add(new wxStaticText(&dlg, wxID_ANY, L"（统计图表渲染顺延 B6；本框为只读记录汇总）"),
        0, wxLEFT | wxRIGHT | wxBOTTOM, 10);

    auto* btns = dlg.CreateButtonSizer(wxOK);
    root->Add(btns, 0, wxALL | wxEXPAND, 10);
    dlg.SetSizer(root);
    dlg.Fit();
    dlg.ShowModal();
}

// ---- 书签（#39：落记录 + 列表跳转） ----
void add_bookmark()
{
    if (!g_recorder) { set_status_text("recorder unavailable"); return; }
    std::string label;
    if (g_host.book) label = g_host.book->get_chapter_name_by_id(g_host.cur_spine);
    if (label.empty()) label = "Chapter " + std::to_string(g_host.cur_spine + 1);
    if (g_recorder->addBookmark(g_host.cur_spine, static_cast<int>(g_host.scroll_y), label)) {
        set_status_text("bookmark added: " + label);
        if (g_host.bookmarksChanged) g_host.bookmarksChanged();
    } else {
        set_status_text("bookmark failed");
    }
}

std::vector<std::string> bookmark_labels()
{
    std::vector<std::string> out;
    if (!g_recorder) return out;
    for (const auto& b : g_recorder->listBookmarks())
        out.push_back(b.label + " · 第" + std::to_string(b.spine_id + 1) + "章");
    return out;
}

bool jump_bookmark(int index)
{
    if (!g_recorder || !g_host.book) return false;
    const auto bms = g_recorder->listBookmarks();
    if (index < 0 || index >= static_cast<int>(bms.size())) return false;
    const auto& b = bms[index];
    const auto& spine = g_host.book->get_spine();
    g_host.cur_spine = std::clamp(b.spine_id, 0, static_cast<int>(spine.size()) - 1);
    g_host.scroll_y = static_cast<float>(b.offset);
    render_current_chapter();
    return true;
}

// ---- 图片窗（#10：章节已解码图片；wxDialog + wxBitmap 缩放拖拽） ----
void show_image_dialog()
{
    if (!g_host.container) { wxMessageBox(L"当前无书籍", L"图片窗"); return; }
    const auto& imgs = g_host.container->images();
    if (imgs.empty()) { set_status_text("chapter has no image"); return; }

    const auto& src = imgs.begin()->second;
    if (src.w <= 0 || src.h <= 0 || src.rgba.empty()) return;

    g_host.image = wxImage(src.w, src.h);
    bool hasAlpha = false;
    for (int y = 0; y < src.h; ++y) {
        for (int x = 0; x < src.w; ++x) {
            const size_t i = static_cast<size_t>(y * src.w + x) * 4;
            g_host.image.SetRGB(x, y, src.rgba[i], src.rgba[i + 1], src.rgba[i + 2]);
            if (src.rgba[i + 3] != 255) hasAlpha = true;
        }
    }
    if (hasAlpha) {
        g_host.image.InitAlpha();
        for (int y = 0; y < src.h; ++y) {
            for (int x = 0; x < src.w; ++x) {
                const size_t i = static_cast<size_t>(y * src.w + x) * 4;
                g_host.image.SetAlpha(x, y, src.rgba[i + 3]);
            }
        }
    }
    g_host.imageZoom = 1.0;
    g_host.imageDrag = wxPoint(0, 0);
    g_host.imageDragging = false;

    g_host.imageDlg = new wxDialog(parent_frame(), wxID_ANY, L"图片预览",
        wxDefaultPosition, wxSize(640, 480));
    g_host.imageBmp = new wxStaticBitmap(g_host.imageDlg, wxID_ANY, wxBitmap(g_host.image));
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(g_host.imageBmp, 1, wxEXPAND);
    g_host.imageDlg->SetSizer(sizer);

    auto repaint_image = [] {
        if (!g_host.imageBmp || !g_host.image.IsOk()) return;
        const int w = std::max(1, static_cast<int>(g_host.image.GetWidth() * g_host.imageZoom));
        const int h = std::max(1, static_cast<int>(g_host.image.GetHeight() * g_host.imageZoom));
        wxImage scaled = g_host.image.Scale(w, h, wxIMAGE_QUALITY_HIGH);
        g_host.imageBmp->SetBitmap(wxBitmap(scaled));
        g_host.imageBmp->Refresh(false);
    };

    g_host.imageBmp->Bind(wxEVT_MOUSEWHEEL, [repaint_image](wxMouseEvent& e) {
        g_host.imageZoom = std::clamp(g_host.imageZoom * (e.GetWheelRotation() > 0 ? 1.2 : 1.0 / 1.2),
            0.25, 5.0);
        repaint_image();
    });
    g_host.imageBmp->Bind(wxEVT_LEFT_DOWN, [](wxMouseEvent& e) {
        g_host.imageDragging = true;
        g_host.imageDrag = e.GetPosition();
        g_host.imageBmp->CaptureMouse();
    });
    g_host.imageBmp->Bind(wxEVT_LEFT_UP, [](wxMouseEvent&) {
        g_host.imageDragging = false;
        if (g_host.imageBmp) g_host.imageBmp->ReleaseMouse();
    });
    g_host.imageBmp->Bind(wxEVT_MOTION, [](wxMouseEvent& e) {
        if (!g_host.imageDragging) return;
        const wxPoint delta = e.GetPosition() - g_host.imageDrag;
        g_host.imageDrag = e.GetPosition();
        g_host.imageBmp->Move(g_host.imageBmp->GetPosition() + delta);
    });

    g_host.imageDlg->ShowModal();
    g_host.imageDlg->Destroy();
    g_host.imageDlg = nullptr;
    g_host.imageBmp = nullptr;
}

// ---- 截图通道（#39：画布位图落盘到 SR_SETTINGS_DIR） ----
void screenshot_to_file()
{
    if (!g_host.canvas) return;
    const wxSize sz = g_host.canvas->GetClientSize();
    wxBitmap bmp(sz);
    wxMemoryDC mem;
    mem.SelectObject(bmp);
    wxClientDC dc(g_host.canvas);
    mem.Blit(wxPoint(0, 0), sz, &dc, wxPoint(0, 0));
    mem.SelectObject(wxNullBitmap);

    const std::string dir = settings_dir();
    const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char name[64];
    std::strftime(name, sizeof(name), "sr_shot_%Y%m%d_%H%M%S.png", std::localtime(&t));
    const std::string path = dir + name;
    if (bmp.SaveFile(wxString::FromUTF8(path.c_str()), wxBITMAP_TYPE_PNG))
        set_status_text("screenshot: " + path);
    else
        set_status_text("screenshot failed");
}

void toggle_menubar()
{
    g_cfg.displayMenuBar = !g_cfg.displayMenuBar;
    g_cfg.save_global();
    if (g_host.menubar) g_host.menubar->Show(g_cfg.displayMenuBar);
}

// ---- 测试钩子（#36：轮询 SR_SETTINGS_DIR 请求文件） ----
void poll_test_hooks()
{
    const std::string dir = settings_dir();
    if (dir.empty()) return;

    {
        std::ifstream f(dir + "sr_test_open.txt");
        if (f) {
            std::string path;
            std::getline(f, path);
            while (!path.empty() && (path.back() == '\r' || path.back() == '\n')) path.pop_back();
            if (!path.empty()) open_book(u8_to_w(path));
            std::filesystem::remove(dir + "sr_test_open.txt");
        }
    }
    {
        std::ifstream f(dir + "sr_test_switch.txt");
        if (f) {
            int target = -1;
            f >> target;
            if (target >= 0 && target < static_cast<int>(g_host.tabPaths.size()))
                host::tabs_switch(target);
            std::filesystem::remove(dir + "sr_test_switch.txt");
        }
    }
    {
        if (std::filesystem::exists(dir + "sr_test_snapshot.txt")) {
            write_test_snapshot();
            std::filesystem::remove(dir + "sr_test_snapshot.txt");
        }
    }
}

} // namespace ui_portable

#endif // !__WXMSW__
