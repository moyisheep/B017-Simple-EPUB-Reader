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
#include <wx/image.h>
#include <wx/bitmap.h>
#include <wx/dnd.h>       // batch17：wxFileDropTarget（拖放打开）
#include <wx/frame.h>     // batch17：open_book 成功后沿父链更新窗口标题
#include <wx/notebook.h>  // batch25：Linux 标签栏接线（wxNotebook 页签）
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/filename.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>

#include "ReadingRecorder.h"
#include "Platform.h"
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

struct HostState {
    wxSplitterWindow* splitter = nullptr;
    wxTreeCtrl* toc = nullptr;
    wxWindow* canvas = nullptr;

    // batch25：Linux 标签栏接线——快照式标签（路径 + 位置），单渲染宿主复用。
    wxNotebook* tabs = nullptr;
    bool suppressTabEvent = false;
    std::vector<std::wstring> tabPaths;
    std::vector<float> tabScroll;
    std::vector<int> tabSpine;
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
} g_host;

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
    }
    if (html.empty()) {
        html = "<html><body style='padding:32px;'><h2>Simple Reader (Linux)</h2>"
               "<p>Use File &rarr; Open (Ctrl+O) to open an EPUB/TXT/HTML/MOBI/CBZ/CBR/CHM/DjVu/PDF book.</p></body></html>";
    }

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
    c.destroy_host = [] {
        g_host.book.reset();
        g_host.doc.reset();
        g_host.container.reset();
        g_host.target.reset();
        g_host.metrics.reset();
        g_host.scroll_y = 0.0f;
        g_host.cur_spine = 0;
        g_host.zoom = 1.0f;
    };
    host::set_contract(std::move(c));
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
    g_host.canvas->Bind(wxEVT_SIZE, [](wxSizeEvent& e) {
        e.Skip();
        render_current_chapter();
    });
    g_host.canvas->Bind(wxEVT_MOUSEWHEEL, [](wxMouseEvent& e) {
        if (e.ControlDown()) {
            zoom_delta(e.GetWheelRotation() > 0 ? 1.1f : (1.0f / 1.1f));
        } else {
            scroll_by(e.GetWheelRotation() > 0 ? -80 : 80);
        }
    });
    g_host.toc->Bind(wxEVT_TREE_SEL_CHANGED, [](wxTreeEvent& e) {
        if (auto* d = dynamic_cast<TocItemData*>(g_host.toc->GetItemData(e.GetItem()))) {
            g_host.cur_spine = d->spine_idx;
            g_host.scroll_y = 0.0f;
            render_current_chapter();
        }
    });

    // batch25：标签页切换——快照当前位置，重新 open_book 目标（快照语义，
    // Linux 无 VirtualDoc 实例层，沿用阶段 1 record 恢复链）。
    g_host.tabs->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [](wxBookCtrlEvent& e) {
        if (g_host.suppressTabEvent) { e.Skip(); return; }
        const int sel = static_cast<int>(e.GetSelection());
        if (sel < 0 || sel >= static_cast<int>(g_host.tabPaths.size())) { e.Skip(); return; }
        // 保存离场标签位置到 Books.db record
        if (g_host.activeTab >= 0 && g_host.activeTab < static_cast<int>(g_host.tabPaths.size())) {
            g_host.tabScroll[g_host.activeTab] = g_host.scroll_y;
            g_host.tabSpine[g_host.activeTab] = g_host.cur_spine;
            if (g_recorder && g_recorder->m_book_record.id >= 0) {
                g_recorder->m_book_record.lastSpineId = g_host.cur_spine;
                g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.scroll_y);
                g_recorder->flush();
            }
        }
        g_host.activeTab = sel;
        open_book(g_host.tabPaths[sel]);
        e.Skip();
    });

    // batch17：拖放目标挂在画布/目录树/分栏窗口三处（GTK 按最深注册窗口
    // 命中，children 未注册时事件落到父窗口）
    g_host.canvas->SetDropTarget(new BookDropTarget());
    g_host.toc->SetDropTarget(new BookDropTarget());
    g_host.splitter->SetDropTarget(new BookDropTarget());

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
    if (!b || !b->load(path)) return false;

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

} // namespace ui_portable

#endif // !__WXMSW__
