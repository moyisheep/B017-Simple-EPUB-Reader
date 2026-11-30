// wx_portable_host.cpp — 双平台唯一中性宿主实现（Windows wxMSW / Linux wxGTK3 同源）。

#include "wx_portable_host.h"

#include "HostContract.h"   // B2：中性宿主契约命令面注册
#include "BookFactory.h"
#include "Book.h"
#include "AppSettings.h"
#include "JsChapter.h"
#include "Theme.h"
#include "MathLayout.h"
#include "MathRasterSkia.h"
#include "MediaFallback.h"
#include "NightColor.h"   // N2：夜间文档颜色亮度反转（中性纯算法，图片通道排除）
#include "Lang.h"
#include "AccelDefs.h"
#include "../SimpleReader/FullBookSearch.h"  // A1-1：全书搜索中性引擎
#include "../SimpleReader/SelectionModel.h"  // L1-b：选区/链接导航中性模型
#include "../SimpleReader/Commands.h"  // A4-9：手势解析与冲突归一化
#include "../SimpleReader/DebugLog.h"  // A5-6：私有字体解码失败明确留痕（SR_DEBUG 门控）
#include "../SimpleReader/Breadcrumbs.h"  // 可观测性批：环形面包屑
#include "../SimpleReader/ObsLog.h"       // 可观测性批：分级日志 + 不变量守卫
#include "SoftwareBackend.h"
#include <litehtml/render_item.h>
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
#include <wx/dataobj.h>
#include <wx/dialog.h>
#include <wx/filepicker.h>
#include <wx/filedlg.h>
#include <wx/font.h>
#include <wx/fontenum.h>
#include <wx/listbox.h>
#include <wx/msgdlg.h>
#include <wx/popupwin.h>
#include <wx/settings.h>
#include <wx/slider.h>
#include <wx/spinctrl.h>
#include <wx/statbmp.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/menu.h>
#include <wx/scrolbar.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <functional>
#include <set>
#include <string>
#include <vector>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <fstream>
#include <iterator>
#include <sstream>
#include <unordered_set>
#include <cctype>

#include <sqlite3.h>
#include "ReadingRecorder.h"
#include "Platform.h"
#include "StatsCsv.h"      // P5：阅读统计 CSV 导出（中性拼装模块）
#include "StatsModel.h"    // 统计中性数据面（Books.db/Time.db 只读聚合，双平台同源）
#include "Tools.h"          // seconds2string / to_lower（纯算法，Linux 可编）
#include "HomepageTemplate.h"  // 首页模板占位符注入 + 内置兜底（纯标准库）
#include <filesystem>

extern AppSettings g_cfg;
extern std::unique_ptr<ReadingRecorder> g_recorder;

namespace ui_portable {

void apply_toc_visibility();

namespace {

using lang::tr;

// P3b 字体助手前置声明（定义见 settings_dir() 之后）。
static std::string fnv1a_hex(const std::string& s);
static bool looks_like_font(const std::string& href);
static std::string font_suffix(const std::string& href);
static std::string write_font_temp(const std::vector<std::uint8_t>& bin,
                                  const std::string& href, const std::string& book_key);

// N2：夜间重映射门控——与 night_bg_sync 同一语义位（g_cfg.night_mode）。
// 容器回调在绘制时实时读取，夜间切换无需重建文档（复用 P2 排版缓存，仅重绘）。
static bool night_remap_on() { return g_cfg.night_mode != 0; }

// B8：CSS 字符串字面量转义（反斜杠 / 双引号 / 单引号）；族名来自系统枚举，
// 正常不含特殊字符，此处理论兜底防 user_css 注入破坏规则结构。
static std::string css_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\\' || c == '"' || c == '\'') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

// v2：菜单/按钮文案取 tr 值并剥掉 "\t快捷键" 后缀（按钮上不显示加速器）。
static wxString tr_label(const char* key)
{
    std::string s = lang::tr(key);
    const auto t = s.find('\t');
    if (t != std::string::npos) s = s.substr(0, t);
    return wxString::FromUTF8(s.c_str());
}

class PortableContainer final : public litehtml::document_container {
public:
    PortableContainer(render::IMetrics* m, render::IRenderTarget* rt, int w, int h)
        : m_(m), rt_(rt), w_(w), h_(h) {}

    void set_viewport(int w, int h) { w_ = w; h_ = h; }
    // 版心宽（排版实际使用的 layout_w）；viewport/media_features 与 doc->render 同口径。
    void set_layout_w(int w) { layout_w_ = w; }
    int layout_width() const { return layout_w_; }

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
        // N2：夜间文字色经亮度反转（色相保持）；图片不走此通道。
        rt_->draw_text(hFont, text, nightcolor::remap(color, remap_enabled()), pos);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return m_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override {
        return static_cast<litehtml::pixel_t>(g_cfg.font_size);
    }
    const char* get_default_font_name() const override {
        // B8：正文默认族 = 用户选定族（g_cfg.font_name，TOML 持久化）；空值回退系统默认族。
        return !g_cfg.font_name.empty() ? g_cfg.font_name.c_str() : g_cfg.default_font_name.c_str();
    }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker) override {
        // N2：列表标记色随文字同一通道反转（复制一份，不改 litehtml 入参）。
        litehtml::list_marker m = marker;
        m.color = nightcolor::remap(marker.color, remap_enabled());
        // A2-6：image marker——经 img_cache_ 取解码位图，按 marker.pos 直绘；
        // 未命中/无图时回落圆点/序号符号通道。
        if (!marker.image.empty() && book_) {
            const std::string base = (marker.baseurl && *marker.baseurl)
                ? marker.baseurl : book_->get_current_dir();
            const std::string key = base + "|" + marker.image;
            auto it = img_cache_.find(key);
            if (it == img_cache_.end()) {
                load_image(marker.image.c_str(), marker.baseurl, false);
                it = img_cache_.find(key);
            }
            if (it != img_cache_.end() && it->second.w > 0 && it->second.h > 0) {
                rt_->draw_image_rgba(static_cast<float>(marker.pos.x),
                                     static_cast<float>(marker.pos.y),
                                     static_cast<float>(marker.pos.width),
                                     static_cast<float>(marker.pos.height),
                                     it->second.rgba.data(),
                                     static_cast<std::size_t>(it->second.w) * 4);
                return;
            }
        }
        rt_->draw_list_marker(m);
    }
    struct DecodedImg {
        int w = 0;
        int h = 0;
        std::vector<std::uint8_t> rgba;
    };

    // 解码位图 LRU 上限：翻页/长图滚动时淘汰最久未用，防整本书 RGBA 常驻失控。
    static constexpr std::size_t IMG_CACHE_MAX = 16;
    void img_touch(const std::string& key) {
        auto it = std::find(img_order_.begin(), img_order_.end(), key);
        if (it != img_order_.end()) { img_order_.erase(it); img_order_.push_back(key); }
    }
    void img_evict() {
        while (img_order_.size() > IMG_CACHE_MAX) {
            const std::string f = img_order_.front();
            img_order_.erase(img_order_.begin());
            img_cache_.erase(f);
        }
    }

    void load_image(const char* src, const char* baseurl, bool /*redraw*/) override {
        if (!src || !*src || !book_) return;
        const std::string base = (baseurl && *baseurl) ? baseurl : book_->get_current_dir();
        const std::string key = base + "|" + src;
        if (img_cache_.contains(key)) { img_touch(key); return; }

        // data: URI（数学栅格内联位图）先在本地解码，不走包内资源解析。
        std::vector<std::uint8_t> bin;
        {
            std::vector<std::uint8_t> du;
            if (src && srmath::decode_data_uri(src, du)) bin = std::move(du);
            else bin = book_->get_binary(base, src);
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
                if (data && w > 0 && h > 0) {
                    img.w = w;
                    img.h = h;
                    img.rgba.assign(data, data + static_cast<std::size_t>(w) * h * 4);
                }
                if (data) stbi_image_free(data);
            }
        }
        img_cache_.emplace(key, std::move(img));
        img_order_.push_back(key);
        img_evict();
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
            img_touch(key);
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
        img_touch(key);
        // 必须走带源像素尺寸的 draw_image 通道：draw_image_rgba 原语仅有目标盒 w/h，
        // 按目标网格假定源尺寸；图片被 CSS 缩放（如 DjVu 整页扫描 max-width:100%）时
        // 源缓冲与盒尺寸不一致，会误采样为左上裁剪块（GUI 整幅暗块根因）。
        rt_->draw_image(layer, url, it->second.rgba.data(),
                        static_cast<std::size_t>(it->second.w) * 4,
                        it->second.w, it->second.h);
    }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color) override {
        // N2：书内纯色卡片/段落底色随夜间反转（浅底 → 深底）；透明色原样透传。
        const litehtml::web_color c = nightcolor::remap(color, remap_enabled());
        rt_->fill_rect(static_cast<float>(layer.border_box.x),
                       static_cast<float>(layer.border_box.y),
                       static_cast<float>(layer.border_box.width),
                       static_cast<float>(layer.border_box.height), c);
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
        // N2：四周边框色随夜间反转（复制一份，逐边 remap，不改 litehtml 入参）。
        litehtml::borders bd = borders;
        bd.left.color   = nightcolor::remap(bd.left.color, remap_enabled());
        bd.top.color    = nightcolor::remap(bd.top.color, remap_enabled());
        bd.right.color  = nightcolor::remap(bd.right.color, remap_enabled());
        bd.bottom.color = nightcolor::remap(bd.bottom.color, remap_enabled());
        rt_->draw_borders(bd, draw_pos, root);
    }
    void set_caption(const char*) override {}
    // L1-b：文档基址记录（相对 href 解析口径；宿主导航侧另以 Book 当前目录为准）。
    void set_base_url(const char* url) override {
        if (url && *url) base_url_ = url;
    }
    // <link rel=...> 资源声明：本批无消费方，保留空实现。
    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
    // L1-b：锚点/链接点击 → 宿主导航 sink（书内锚跳转 / 外部链接提示）。
    void on_anchor_click(const char* url, const litehtml::element::ptr& el) override {
        if (anchor_sink_ && url && *url) anchor_sink_(std::string(url), el);
    }
    // #39-4：文档悬停命中（enter/leave）→ 宿主预览浮层 sink（文本锚点摘要 / 图片缩略）。
    void on_mouse_event(const litehtml::element::ptr& el, litehtml::mouse_event event) override {
        if (event == litehtml::mouse_event_leave) {
            if (hover_leave_sink_) hover_leave_sink_();
            return;
        }
        if (!el) return;
        const char* tag = el->get_tagName();
        if (!tag) return;
        if (std::strcmp(tag, "img") == 0) {
            if (hover_image_sink_) hover_image_sink_(el);
        } else if (std::strcmp(tag, "a") == 0) {
            if (hover_anchor_sink_) hover_anchor_sink_(el);
        }
        // 注：容器回调无事件对象，坐标回落鼠标全局位置；画布事件路径另传 ClientToScreen。
    }
    // L1-b：CSS cursor → 宿主光标 sink（pointer/hand = 手型，其余回落箭头）。
    void set_cursor(const char* cursor) override {
        if (cursor_sink_) cursor_sink_(cursor ? std::string(cursor) : std::string());
    }
    void set_nav_sinks(std::function<void(const std::string&, const litehtml::element::ptr&)> anchor,
                       std::function<void(const std::string&)> cursor) {
        anchor_sink_ = std::move(anchor);
        cursor_sink_ = std::move(cursor);
    }
    void set_hover_sinks(std::function<void(const litehtml::element::ptr&)> anchor,
                         std::function<void(const litehtml::element::ptr&)> image,
                         std::function<void()> leave) {
        hover_anchor_sink_ = std::move(anchor);
        hover_image_sink_ = std::move(image);
        hover_leave_sink_ = std::move(leave);
    }
    const std::string& current_base_url() const { return base_url_; }
    void transform_text(std::string&, litehtml::text_transform) override {}
    // A2-2：自定义 CJK 分段（旧 B7 修复随迁移丢失后补回）——CJK/假名/谚文/全角等
    // 范围逐字成词，拉丁数字按空白成词；范围比 litehtml 默认实现更宽。
    void split_text(const char* text,
                    const std::function<void(const char*)>& on_word,
                    const std::function<void(const char*)>& on_space) override {
        if (!text || !*text) return;
        const litehtml::utf8_to_utf32 conv(text);
        const char32_t* s = conv;
        const auto is_cjk = [](char32_t c) {
            return (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) ||
                   (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) ||
                   (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFFEF) ||
                   (c >= 0x3000 && c <= 0x303F) || (c >= 0x3040 && c <= 0x30FF);
        };
        std::u32string run;
        auto flush_word = [&]() {
            if (!run.empty()) {
                on_word(litehtml::utf32_to_utf8(run).c_str());
                run.clear();
            }
        };
        for (const char32_t* p = s; *p; ++p) {
            const char32_t c = *p;
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                flush_word();
                on_space(" ");
            } else if (is_cjk(c)) {
                flush_word();
                const std::u32string one(1, c);
                on_word(litehtml::utf32_to_utf8(one).c_str());
            } else {
                run.push_back(c);
            }
        }
        flush_word();
    }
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
        const float vw = layout_w_ > 0 ? static_cast<float>(layout_w_) : static_cast<float>(w_);
        client = { 0, 0, vw, static_cast<float>(h_) };
    }
    litehtml::element::ptr create_element(const char*, const litehtml::string_map&,
                                          const std::shared_ptr<litehtml::document>&) override {
        return nullptr;
    }
    void get_media_features(litehtml::media_features& mf) const override {
        mf.type = litehtml::media_type_screen;
        mf.width = layout_w_ > 0 ? static_cast<float>(layout_w_) : static_cast<float>(w_);
        mf.height = static_cast<float>(h_);
    }
    void get_language(std::string& language, std::string& culture) const override {
        // A2-3：按当前 UI 语言返回（旧版硬编码 zh/CN）。current_code 口径
        // "zh-CN" / "en-US"，映射为 ISO 语言/地区两段。
        const std::string code = lang::current_code();
        if (code.rfind("zh", 0) == 0) { language = "zh"; culture = "CN"; }
        else { language = "en"; culture = "US"; }
    }

    void set_book(std::shared_ptr<Book> b) {
        book_ = std::move(b);
        img_cache_.clear();
        img_order_.clear();
        reset_fonts();
        register_manifest_fonts();
    }

    // N2：宿主合成页（主页/错误页，颜色已按 Theme token 适配）不参与夜间重映射；
    // 仅书内文档走颜色反转。由 render_current_chapter 按 g_host.book 是否在位设置。
    void set_host_page(bool host_page) { host_page_ = host_page; }

    // ---- P3b：内嵌字体注册链路（manifest 枚举 + @font-face 钩子）----
    void reset_fonts() {
        pending_fonts_.clear();
        pending_alias_.clear();
        seen_font_urls_.clear();
    }

    // 开书后遍历 manifest 字体资源（EPUB/MOBI 通吃），字节落临时目录并登记待加载。
    void register_manifest_fonts() {
        if (!book_) return;
        const auto& items = book_->get_ocf_package().manifest;
        const std::string base = book_->get_current_dir();
        for (const auto& it : items) {
            if (!looks_like_font(it.href)) continue;
            auto bin = book_->get_binary(base, it.href);
            if (bin.empty()) continue;
            add_pending_font(bin, it.href);
        }
    }

    // @font-face 钩子（litehtml 解析 CSS 时回调）：包内 url() 源落盘登记，
    // 并把 CSS 族名 → 字体路径写入别名表；local() 为系统族名，跳过由系统回退。
    void on_font_face(const litehtml::font_face_descriptor& face,
                      const std::string& baseurl) override {
        if (!book_ || face.family.empty()) return;
        const std::string base = baseurl.empty() ? book_->get_current_dir() : baseurl;
        for (const auto& src : face.sources) {
            if (src.url.empty()) continue;
            if (!seen_font_urls_.insert(src.url).second) continue;
            auto bin = book_->get_binary(base, src.url);
            if (bin.empty()) continue;
            const std::string path = add_pending_font(bin, src.url);
            if (!path.empty()) pending_alias_[face.family].push_back(path);
        }
        // 解析期即刻同步：createFromString 内部会在下方显式 sync 之前就触发
        // create_font，@font-face 别名若此时未进度量，会被系统回退字面抢先命中。
        sync_private_fonts();
    }

    // 把待登记私有字体/别名表同步进后端度量（换书先 clear，避免上一书字面串入）。
    void sync_private_fonts() {
        if (!m_) return;
        m_->clear_private_fonts();
        // 验收 A/B 口径：SR_NO_PRIVATE_FONTS=1 时跳过包内 @font-face/清单字体登记，
        // 仅留系统回退字面，用于同一二进制下"私有字体生效前后"对照。
        const bool skipPrivate = std::getenv("SR_NO_PRIVATE_FONTS") != nullptr;
        if (!skipPrivate) {
            // A5-6：先走内存通道（字节不落盘直解析）；失败回落临时文件；两者皆败时
            // 给出明确提示（区分 woff/woff2 编码——当前 Skia/freetype 不保证解压）。
            for (const auto& pf : pending_fonts_) {
                bool ok = m_->add_private_font_memory(pf.bin.data(), pf.bin.size());
                if (!ok && !pf.temp_path.empty())
                    ok = m_->add_private_font_file(pf.temp_path.c_str());
                if (!ok) {
                    const bool woff2 = pf.href.size() >= 5 &&
                        pf.href.compare(pf.href.size() - 5, 5, ".woff2") == 0;
                    sr_dbg("private font load failed: " + pf.href +
                           (woff2 ? " (woff2 未解码)" : " (woff/ttf/otf 解析失败)"));
                }
            }
            m_->set_font_alias_map(&pending_alias_);
        }
        m_->reset_font_cache();
    }

    std::string add_pending_font(const std::vector<std::uint8_t>& bin, const std::string& href) {
        if (!book_ || bin.empty()) return {};
        const std::string path = write_font_temp(bin, href, book_->get_book_path());
        pending_fonts_.push_back(PendingFont{ bin, href, path });
        return path;
    }

    // B5：图片窗枚举章节已解码图片（只读视图；key = base|src）。
    const std::unordered_map<std::string, DecodedImg>& images() const { return img_cache_; }

private:
    // N2：重映射门控 = 夜间开关打开 且 当前不是宿主合成页。
    bool remap_enabled() const { return night_remap_on() && !host_page_; }

    render::IMetrics* m_;
    render::IRenderTarget* rt_;
    std::shared_ptr<Book> book_;
    bool host_page_ = false;
    std::string base_url_;
    std::function<void(const std::string&, const litehtml::element::ptr&)> anchor_sink_;
    std::function<void(const std::string&)> cursor_sink_;
    std::function<void(const litehtml::element::ptr&)> hover_anchor_sink_;
    std::function<void(const litehtml::element::ptr&)> hover_image_sink_;
    std::function<void()> hover_leave_sink_;
    std::unordered_map<std::string, DecodedImg> img_cache_;
    std::vector<std::string> img_order_;   // LRU 顺序：front 最久未用
    int w_, h_;
    int layout_w_ = 0;
    // A5-6：待登记内嵌字体——字节保留走内存通道（add_private_font_memory），
    // temp_path 仅作内存解析失败时的文件回退（临时文件仍由 write_font_temp 落盘）。
    struct PendingFont { std::vector<std::uint8_t> bin; std::string href; std::string temp_path; };
    std::vector<PendingFont> pending_fonts_;
    render::FontAliasMap pending_alias_;
    std::unordered_set<std::string> seen_font_urls_;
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
        open_book(std::string(files[0].utf8_str()));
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

// ---- P3b：内嵌字体临时落盘助手（EPUB/MOBI 包内字体字节 → settings_dir/fonts/...）----
static std::string fnv1a_hex(const std::string& s)
{
    std::uint32_t h = 0x811c9dc5u;
    for (unsigned char c : s) { h ^= c * 1u; h *= 0x01000193u; }
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%08x", h);
    return std::string(buf);
}

static bool looks_like_font(const std::string& href)
{
    const size_t dot = href.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = href.substr(dot + 1);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == "ttf" || ext == "otf" || ext == "woff" || ext == "woff2" || ext == "ttc";
}

static std::string font_suffix(const std::string& href)
{
    return looks_like_font(href) ? href.substr(href.rfind('.') + 1) : std::string("ttf");
}

// 字体字节落 SR_SETTINGS_DIR（或文档目录）下 fonts/<bookhash>/<hrefhash>.<ext>；
// 已存在则复用，不重复写盘。返回 UTF-8 窄路径。
static std::string write_font_temp(const std::vector<std::uint8_t>& bin,
                                   const std::string& href, const std::string& book_key)
{
    namespace fs = std::filesystem;
    const std::string root = settings_dir();
    if (root.empty() || bin.empty()) return {};
    std::error_code ec;
    fs::path dir = fs::u8path(root) / "fonts" / fs::u8path(fnv1a_hex(book_key));
    fs::create_directories(dir, ec);
    if (ec) return {};
    fs::path p = dir / fs::u8path(fnv1a_hex(href) + "." + font_suffix(href));
    if (!fs::exists(p, ec)) {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        if (!f) return {};
        f.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
    }
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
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

// A1-1：Book → 全书搜索章节源适配。纯文本口径与章节内查找一致（html_to_plain）；
// 取文异常在引擎 step 内按章跳过，不中断全书扫描。
class BookChapterSource : public fbs::IChapterSource {
public:
    explicit BookChapterSource(Book* b) : book_(b) {}
    void reset(Book* b) { book_ = b; }

    int chapter_count() const override {
        if (!book_) return 0;
        return static_cast<int>(book_->get_spine().size());
    }
    std::string chapter_title(int i) const override {
        if (!book_) return {};
        return book_->get_chapter_name_by_id(i);
    }
    std::string chapter_plain(int i) const override {
        if (!book_) return {};
        const auto& spine = book_->get_spine();
        if (i < 0 || i >= static_cast<int>(spine.size())) return {};
        return html_to_plain(book_->get_string(spine[i].href));
    }
private:
    Book* book_ = nullptr;
};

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

// 首页锚点路径百分号编码（UTF-8 字节）：仅保留未保留字符，其余 %XX。
static std::string url_encode(const std::string& s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        const bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                          c == '.' || c == '~';
        if (keep) { o += static_cast<char>(c); }
        else {
            o += '%';
            o += hex[(c >> 4) & 0x0F];
            o += hex[c & 0x0F];
        }
    }
    return o;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static std::string url_decode(const std::string& s)
{
    std::string o;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hex_nibble(s[i + 1]);
            const int lo = hex_nibble(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                o += static_cast<char>((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        o += s[i];
    }
    return o;
}

// ---------- B6：中性颜色混合（双平台 wxDC 自绘件共用） ----------
// b 按 pct% 叠到 a 上（pct 0..100），通道线性混合。
static wxColor blend_rgba(const ColorRGBA8& a, const ColorRGBA8& b, int pct)
{
    const double t = std::clamp(pct, 0, 100) / 100.0;
    return wxColor(
        static_cast<int>(a.r + (b.r - a.r) * t + 0.5),
        static_cast<int>(a.g + (b.g - a.g) * t + 0.5),
        static_cast<int>(a.b + (b.b - a.b) * t + 0.5));
}

// 本地时间换算（中性：std::localtime 拷贝；对齐 MOBIBook 口径）。
static bool localtime_port(time_t t, struct tm& out)
{
    std::tm* p = std::localtime(&t);
    if (!p) return false;
    out = *p;
    return true;
}

// ============================================================================
// B6 #7：阅读统计数据层（只读 sqlite3；移植自退役 StatsPanel，去 D2D/DWrite）
// ============================================================================

struct BookStat
{
    std::string title;        // books.title（为空回退路径文件名）
    std::string author;       // books.author（可空）
    std::string path;         // books.path（UTF-8 绝对路径，可空）
    bool        orphan = false;      // 碎片在册书已不在 Books.db（孤儿/失联）
    int         openCount = 0;
    int         totalWords = 0;
    int64_t     totalSec = 0;        // Time.db 碎片合计秒（排行/占比口径）
    int64_t     cachedTotalSec = 0;  // Books.db total_time_s 缓存（对照，不参与排行）
    int64_t     lastOpenUs = 0;      // books.last_open_us（微秒）
    int         sessionCount = 0;    // 会话段数（30 分钟间隔切分，近似）
    int64_t     avgSessionSec = 0;   // 累计时长 / 会话数
    int64_t     longestSessionUs = 0;
};

struct StatsDayBucket
{
    int64_t dayNum = 0;
    int64_t us = 0;
};

struct StatsData
{
    bool    timeOk  = false;
    bool    booksOk = false;
    int64_t totalSec = 0;
    int64_t todaySec = 0;
    int64_t monthSec = 0;     // 本月（本地日历月）合计秒数
    int64_t dayAvgSec = 0;    // 近 7 日合计 / 近 7 日活跃天数
    int     streak   = 0;
    int     bookCount = 0;    // Books.db 累计书目数（全表计数，不受 TopN 截断）
    int64_t weekTotalSec = 0;
    int     weekActiveDays = 0;
    double  day7Sec[7] = {};   // index 0 = 6 天前，6 = 今天
    int64_t day7Num[7] = {};
    int64_t todayNum  = 0;
    std::string day7Label[7];
    std::array<int64_t, 24> hourUs{};          // 24h 时段分布（碎片开始时刻本地小时）
    std::vector<StatsDayBucket> last30;        // 近 30 天趋势（旧 → 新）
    std::vector<StatsDayBucket> heatDays;       // 热力图：所有有阅读记录的日（旧 → 新）
    int64_t longestSessionSec = 0;             // 全局最长单次阅读（秒）
    std::vector<BookStat> books;
};

static int64_t stats_now_us()
{
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

// 本地日序号：本地零点 epoch 秒 +43200 吸附到天中点，避免 DST 半天抖动。
// 仅用于“最后阅读相对时间”展示；日级聚合已收口至 StatsModel。
static int64_t stats_day_num(int64_t us)
{
    const time_t secs = static_cast<time_t>(us / 1000000);
    struct tm ltm {};
    if (!localtime_port(secs, ltm)) return 0;
    struct tm md = ltm;
    md.tm_hour = 0; md.tm_min = 0; md.tm_sec = 0;
    const time_t base = mktime(&md);
    if (base < 0) return 0;
    return (static_cast<int64_t>(base) + 43200) / 86400;
}

// 时长（秒）→ 模板化文案（lang 键 stats.dur.*）。
static std::string stats_fmt_duration(int64_t sec)
{
    if (sec <= 0) return lang::tr("stats.dur.zero");
    char buf[96]{};
    const int64_t dd = sec / 86400;
    const int64_t hh = (sec % 86400) / 3600;
    const int64_t mm = (sec % 3600) / 60;
    const int64_t ss = sec % 60;
    if (dd > 0)      std::snprintf(buf, sizeof(buf), lang::tr("stats.dur.days_hours"), (long long)dd, (long long)hh);
    else if (hh > 0) std::snprintf(buf, sizeof(buf), lang::tr("stats.dur.hours_mins"), (long long)hh, (long long)mm);
    else if (mm > 0) std::snprintf(buf, sizeof(buf), lang::tr("stats.dur.mins_secs"), (long long)mm, (long long)ss);
    else             std::snprintf(buf, sizeof(buf), lang::tr("stats.dur.secs"), (long long)ss);
    return buf;
}

// 图表数值标签短格式（lang 键 stats.short.*）。
static std::string stats_fmt_short(double sec)
{
    char buf[64]{};
    if (sec < 1.0)    return lang::tr("stats.short.zero");
    if (sec < 60.0)   { std::snprintf(buf, sizeof(buf), lang::tr("stats.short.secs"), sec);  return buf; }
    if (sec < 3600.0) { std::snprintf(buf, sizeof(buf), lang::tr("stats.short.mins"), sec / 60.0); return buf; }
    if (sec < 36000.0){ std::snprintf(buf, sizeof(buf), lang::tr("stats.short.hours1"), sec / 3600.0); return buf; }
    std::snprintf(buf, sizeof(buf), lang::tr("stats.short.hours"), sec / 3600.0);
    return buf;
}

// 最后阅读相对时间：今天 / 昨天 / N 天前 / 日期（lang 键 stats.rel.*）。
static std::string stats_fmt_relative(int64_t us, int64_t todayNum)
{
    if (us <= 0) return lang::tr("stats.rel.unknown");
    const int64_t diff = todayNum - stats_day_num(us);
    if (diff <= 0) return lang::tr("stats.day.today");
    if (diff == 1) return lang::tr("stats.rel.yesterday");
    if (diff <= 30) {
        char buf[48]{};
        std::snprintf(buf, sizeof(buf), lang::tr("stats.rel.days_ago"), (long long)diff);
        return buf;
    }
    const time_t secs = static_cast<time_t>(us / 1000000);
    struct tm ltm {};
    if (!localtime_port(secs, ltm)) return lang::tr("stats.rel.unknown");
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), lang::tr("stats.rel.date"), ltm.tm_year + 1900, ltm.tm_mon + 1, ltm.tm_mday);
    return buf;
}

static std::string default_data_dir()
{
    const std::string docs = plat::documents_dir();
    if (docs.empty()) return std::string();
    std::string d = docs;
    while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
    return d + "/" + g_cfg.appName + "/data/";
}

// P5：解析记录库目录（Books/Settings/Time.db 与统计读取共用）。
// g_cfg.data_dir 非空且可创建/可写 → 自定义目录；否则回退默认目录。
// fellBack 非空时回填「是否发生回退」（供状态栏提示）。
static std::string resolve_data_dir(bool* fellBack = nullptr)
{
    if (fellBack) *fellBack = false;
    const std::string& ov = g_cfg.data_dir;
    if (!ov.empty()) {
        std::string d = ov;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        std::error_code ec;
        std::filesystem::create_directories(plat::fs_path_from_utf8(d), ec);
        const std::string probe = d + "/.sr_write_probe";
        FILE* f = plat::fopen_utf8(probe, "wb");
        if (f) {
            std::fclose(f);
            std::error_code rmc;
            std::filesystem::remove(plat::fs_path_from_utf8(probe), rmc);
        }
        if (!ec && f) {
            if (!d.empty() && d.back() != '/') d += "/";
            return d;
        }
        if (fellBack) *fellBack = true;
    }
    return default_data_dir();
}

static std::string stats_data_dir()
{
    return resolve_data_dir();
}

// A4-2：数据目录切换时把旧目录记录文件安全复制到新目录。
// 选型：复制而非移动（旧目录副本留作回退）；不覆盖新目录既有文件；WAL/-shm
// 伴文件一并处理；settings.toml 始终落在配置目录，不随 data_dir 自举。
// 新目录记录库在下次启动时生效（与 P5 既有"重启生效"口径一致）。
static void copy_record_files(const std::string& from8, const std::string& to8)
{
    if (from8.empty() || to8.empty() || from8 == to8) return;
    const char* bases[] = { "Books.db", "Time.db", "Settings.db" };
    for (const char* base : bases) {
        for (const char* side : { "", "-wal", "-shm" }) {
            const std::string src = from8 + base + side;
            const std::string dst = to8 + base + side;
            std::error_code ec;
            if (!std::filesystem::exists(plat::fs_path_from_utf8(src), ec)) continue;
            if (std::filesystem::exists(plat::fs_path_from_utf8(dst), ec)) continue;
            std::filesystem::copy_file(plat::fs_path_from_utf8(src),
                                       plat::fs_path_from_utf8(dst),
                                       std::filesystem::copy_options::skip_existing, ec);
        }
    }
}

// v1 Settings.db → settings.toml 一次性迁移：只读旧库九开关，并入 TOML 补缺省键；
// 成功后旧库改名 Settings.db.bak（含 WAL 侧伴文件），不删除、可回退。
static void migrate_legacy_settings_db(const std::string& dir8)
{
    const std::string settingsDb = dir8 + "Settings.db";
    std::error_code ec;
    if (!std::filesystem::exists(plat::fs_path_from_utf8(settingsDb), ec)) return;

    LegacySettings legacy;
    if (!ReadingRecorder::readLegacySettingsDb(settingsDb, legacy)) return;
    LegacySettingsV1 v1;
    v1.enableEPUBFonts           = legacy.enableEPUBFonts;
    v1.enableScrollAnimation     = legacy.enableScrollAnimation;
    v1.enableHoverPreview        = legacy.enableHoverPreview;
    v1.enableClickPreview        = legacy.enableClickPreview;
    v1.enableFontRealtimePreview = legacy.enableFontRealtimePreview;
    v1.displayTOC                = legacy.displayTOC;
    v1.displayStatusBar          = legacy.displayStatusBar;
    v1.displayScrollBar          = legacy.displayScrollBar;
    v1.displayFrameRate          = legacy.displayFrameRate;
    g_cfg.mergeLegacySettings(v1);

    const std::string bak = dir8 + "Settings.db.bak";
    std::filesystem::rename(plat::fs_path_from_utf8(settingsDb),
                            plat::fs_path_from_utf8(bak), ec);
    for (const char* side : { "-wal", "-shm" }) {
        std::filesystem::rename(plat::fs_path_from_utf8(settingsDb + side),
                                plat::fs_path_from_utf8(bak + side), ec);
    }
}

// 统计数据面：委托中性 StatsModel 只读聚合 Books.db / Time.db v2，宿主仅做
// 结构映射与展示。时长事实源 = Time.db 碎片；Books.db 缓存累计值仅作对照。
static void stats_load(StatsData& d)
{
    const stats_model::Model m = stats_model::load(stats_data_dir());

    d.timeOk   = m.timeOk;
    d.booksOk  = m.booksOk;
    d.totalSec = m.totalSec;
    d.todaySec = m.todaySec;
    d.monthSec = m.monthSec;
    d.dayAvgSec = m.dayAvgSec;
    d.streak   = m.streak;
    d.bookCount = m.bookCount;
    d.weekTotalSec = m.weekSec;
    d.weekActiveDays = m.activeDays;
    for (int i = 0; i < 7; ++i) {
        d.day7Sec[i]   = m.day7Sec[i];
        d.day7Num[i]   = m.day7Num[i];
        // 模型对“今天”槽位存的是 lang 键名，宿主侧翻译；其余槽位已是 MM/DD 文案。
        d.day7Label[i] = (i == 6) ? std::string(lang::tr("stats.day.today")) : m.day7Label[i];
    }
    d.todayNum = m.day7Num[6];
    d.hourUs   = m.hourUs;
    for (const auto& b : m.last30)  d.last30.push_back(StatsDayBucket{b.dayNum, b.us});
    for (const auto& b : m.heatDays) d.heatDays.push_back(StatsDayBucket{b.dayNum, b.us});
    d.longestSessionSec = m.longestSessionUs / 1000000;

    for (const auto& mb : m.books) {
        BookStat b;
        b.title  = mb.title;
        b.author = mb.author;
        b.path   = mb.path;
        b.orphan = mb.orphan;
        b.openCount  = mb.openCount;
        b.totalWords = mb.totalWords;
        b.totalSec   = mb.totalSec;
        b.cachedTotalSec = mb.cachedTotalSec;
        b.lastOpenUs = mb.lastOpenUs;
        b.sessionCount = mb.sessionCount;
        b.avgSessionSec = mb.avgSessionSec;
        b.longestSessionUs = mb.longestSessionUs;
        if (b.title.empty()) {
            const size_t pos = b.path.find_last_of("/\\");
            b.title = pos == std::string::npos ? b.path : b.path.substr(pos + 1);
        }
        if (b.title.empty()) b.title = std::string(lang::tr("stats.book.unknown"));
        d.books.push_back(std::move(b));
    }
}

// 读取 exe 同级 res/homepage.html 设计语料；缺失/不可读返回空串（走内置兜底）。
static std::string load_homepage_template()
{
    const std::string dir = plat::exe_dir();
    if (dir.empty()) return {};
    const std::string path = dir + "/res/homepage.html";
    std::ifstream f(plat::fs_path_from_utf8(path), std::ios::binary);
    if (!f) return {};
    std::ostringstream oss;
    oss << f.rdbuf();
    return oss.str();
}

// B5：主页 HTML 合成。设计语料在 res/homepage.html（占位符 {{key}}），宿主只负责
// 注入 Theme token / 双语文案 / 轻量统计；模板缺失或损坏时由模板模块回退内置最简版。
static std::string home_meta_line(const BookStat& b, const StatsData& sd, bool withAuthor)
{
    std::vector<std::string> parts;
    if (withAuthor && !b.author.empty()) parts.push_back(escape_html(b.author));
    const std::string rel = stats_fmt_relative(b.lastOpenUs, sd.todayNum);
    if (!rel.empty()) parts.push_back(escape_html(rel));
    const std::string dur = stats_fmt_duration(b.totalSec);
    if (!dur.empty() && dur != lang::tr("stats.dur.zero")) parts.push_back(escape_html(dur));
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += " · ";
        out += parts[i];
    }
    return out;
}

static std::string compose_homepage_html()
{
    const theme::ThemeTokens& tok = theme::current();
    sr_homepage::Vars v;
    v.bg     = hex8(tok.window_bg);
    v.text   = hex8(tok.text_primary);
    v.text2  = hex8(tok.text_secondary);
    v.accent = hex8(tok.accent);
    v.border = hex8(tok.border);
    v.card   = hex4f(tok.content_bg);
    v.inset  = hex8(tok.status_bg);
    v.hover  = hex8(tok.hover_bg);

    const bool en = (g_cfg.ui_lang == 2);
    v.title      = escape_html(std::string(lang::tr_or("home.title", "Simple Reader")));
    v.subtitle   = escape_html(std::string(lang::tr_or("home.subtitle", "轻量本地图书阅读器")));
    v.secTime    = escape_html(std::string(lang::tr_or("home.section.time", "总阅读时长")));
    v.secBooks   = escape_html(std::string(lang::tr_or("home.section.books", "收藏书目")));
    v.secGuide   = escape_html(std::string(lang::tr_or("home.section.guide", "如何开始阅读")));
    v.secContinue = escape_html(std::string(lang::tr_or("home.section.continue", "继续阅读")));
    v.secRecent  = escape_html(std::string(lang::tr_or("home.section.recent", "最近阅读")));
    v.secActions = escape_html(std::string(lang::tr_or("home.section.actions", "快捷入口")));
    v.hint       = escape_html(std::string(lang::tr_or("home.hint", "双击主页空白处即可打开文件")));
    v.guideMenu      = escape_html(std::string(lang::tr_or("home.guide.menu", "菜单栏打开 - 使用顶部菜单栏：文件 → 打开，选择 EPUB 文件")));
    v.guideDrag      = escape_html(std::string(lang::tr_or("home.guide.drag", "拖放打开 - 将 EPUB 文件直接拖放到此窗口即可打开")));
    v.guideDblclick  = escape_html(std::string(lang::tr_or("home.guide.assoc", "双击打开 - 在主页双击即可弹出文件选择")));

    v.labWeek   = escape_html(std::string(lang::tr_or("home.stat.week", "本周")));
    v.labStreak = escape_html(std::string(lang::tr_or("home.stat.streak", "连续天数")));
    v.labBooks  = escape_html(std::string(lang::tr_or("home.stat.books", "书目")));
    v.actOpen  = escape_html(std::string(lang::tr_or("home.action.open", "打开文件")));
    v.actStats = escape_html(std::string(lang::tr_or("home.action.stats", "阅读统计")));
    v.actPrefs = escape_html(std::string(lang::tr_or("home.action.prefs", "偏好设置")));
    v.actFont  = escape_html(std::string(lang::tr_or("home.action.font", "字体")));
    v.emptyTitle = escape_html(std::string(lang::tr_or("home.empty.title", "还没有阅读记录")));
    v.emptyText  = escape_html(std::string(lang::tr_or("home.empty.text", "打开一本图书开始阅读，这里会显示你的继续阅读与最近书目。")));
    v.emptyCta   = escape_html(std::string(lang::tr_or("home.empty.cta", "打开文件")));
    v.continueResume = escape_html(std::string(lang::tr_or("home.continue.resume", "继续阅读")));

    const int64_t seconds = g_recorder ? g_recorder->getTotalTime() : 0;
    v.totalTime = escape_html(sr_homepage::format_total_time(seconds, !en));

    StatsData sd;
    stats_load(sd);
    v.bookCount = std::to_string(sd.bookCount);
    v.weekTime  = escape_html(stats_fmt_short(static_cast<double>(sd.weekTotalSec)));
    v.streak    = std::to_string(sd.streak);

    // 最近书目按最后打开时间倒序；首本进续读卡，其余进最近列表。
    std::vector<BookStat> recent = sd.books;
    std::sort(recent.begin(), recent.end(), [](const BookStat& a, const BookStat& b) {
        return a.lastOpenUs > b.lastOpenUs;
    });

    const bool noRecords = recent.empty() && sd.totalSec <= 0;

    if (!recent.empty()) {
        const BookStat& b = recent.front();
        const std::string meta = home_meta_line(b, sd, false);
        std::string openTag = "<div class=\"cont-card\">";
        std::string closeTag = "</div>";
        if (!b.path.empty()) {
            openTag  = "<a class=\"cont-card\" href=\"sr://open/" + url_encode(b.path) + "\">";
            closeTag = "</a>";
        }
        v.continueBlock += "<div class=\"section\">";
        v.continueBlock += "<div class=\"section-title\">" + v.secContinue + "</div>";
        v.continueBlock += openTag;
        v.continueBlock += "<div class=\"cont-title\">" + escape_html(b.title) + "</div>";
        if (!b.author.empty()) v.continueBlock += "<div class=\"cont-author\">" + escape_html(b.author) + "</div>";
        v.continueBlock += "<div class=\"cont-meta\">" + meta +
                           " <span class=\"cont-resume\">" + v.continueResume + "</span></div>";
        v.continueBlock += closeTag;
        v.continueBlock += "</div>";
    }

    if (recent.size() > 1) {
        v.recentBlock += "<div class=\"section\">";
        v.recentBlock += "<div class=\"section-title\">" + v.secRecent + "</div>";
        const size_t n = std::min<size_t>(recent.size() - 1, 5);
        for (size_t i = 1; i <= n; ++i) {
            const BookStat& b = recent[i];
            const std::string meta = home_meta_line(b, sd, true);
            std::string openTag = "<div class=\"row\">";
            std::string closeTag = "</div>";
            if (!b.path.empty()) {
                openTag  = "<a class=\"row\" href=\"sr://open/" + url_encode(b.path) + "\">";
                closeTag = "</a>";
            }
            v.recentBlock += openTag;
            v.recentBlock += "<div class=\"row-title\">" + escape_html(b.title) + "</div>";
            v.recentBlock += "<div class=\"row-meta\">" + meta + "</div>";
            v.recentBlock += closeTag;
        }
        v.recentBlock += "</div>";
    }

    if (!noRecords) {
        v.statsBlock += "<div class=\"section\"><div class=\"stats-row\">";
        auto add_stat = [&](const std::string& num, const std::string& label) {
            v.statsBlock += "<div class=\"stat\"><div class=\"num\">" + num +
                            "</div><div class=\"label\">" + label + "</div></div>";
        };
        add_stat(v.totalTime, v.secTime);
        add_stat(v.weekTime, v.labWeek);
        add_stat(v.streak, v.labStreak);
        add_stat(v.bookCount, v.labBooks);
        v.statsBlock += "</div></div>";

        v.actionsBlock += "<div class=\"section\"><div class=\"section-title\">" + v.secActions +
                          "</div><div class=\"actions\">";
        v.actionsBlock += "<a class=\"btn btn-primary\" href=\"sr://open\">" + v.actOpen + "</a>";
        v.actionsBlock += "<a class=\"btn btn-ghost\" href=\"sr://stats\">" + v.actStats + "</a>";
        v.actionsBlock += "<a class=\"btn btn-ghost\" href=\"sr://prefs\">" + v.actPrefs + "</a>";
        v.actionsBlock += "<a class=\"btn btn-ghost\" href=\"sr://font\">" + v.actFont + "</a>";
        v.actionsBlock += "</div></div>";
    } else {
        v.emptyBlock += "<div class=\"section empty\">";
        v.emptyBlock += "<div class=\"empty-title\">" + v.emptyTitle + "</div>";
        v.emptyBlock += "<div class=\"empty-text\">" + v.emptyText + "</div>";
        v.emptyBlock += "<a class=\"btn btn-primary\" href=\"sr://open\">" + v.emptyCta + "</a>";
        v.emptyBlock += "</div>";
    }

    return sr_homepage::render(load_homepage_template(), v);
}

// B5：加载失败错误页（契约 on_book_load_error 通道文案落画布）。
static std::string compose_error_html(const std::string& msg)
{
    const theme::ThemeTokens& tok = theme::current();
    const std::string bg     = hex8(tok.window_bg);
    const std::string fg     = hex8(tok.text_primary);
    const std::string fg2    = hex8(tok.text_secondary);
    const std::string accent = hex8(tok.accent);
    const std::string border = hex8(tok.border);
    const std::string cardBg = hex4f(tok.content_bg);

    std::string html;
    html += "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>";
    html += "body{font-family:sans-serif;background:" + bg + ";color:" + fg + ";margin:0;}";
    html += ".card{max-width:640px;margin:8vh auto;background:" + cardBg + ";border:1px solid " + border +
            ";border-radius:10px;padding:32px 40px;}";
    html += "h1{font-size:22px;color:" + accent + ";margin:0 0 12px;}p{color:" + fg2 + ";line-height:1.7;}";
    html += "</style></head><body><div class=\"card\">";
    html += "<h1>&#9888; " + std::string(lang::tr_or("msg.load_failed_title", "文件加载失败")) + "</h1>";
    html += "<p>" + std::string(lang::tr_or("msg.load_failed_body", "无法打开该文件：可能是不支持的格式、文件损坏或解包器遇到错误。")) + "</p>";
    html += "<p>" + std::string(lang::tr_or("msg.load_failed_detail", "详细信息：")) + "<b>" +
        escape_html(msg) + "</b></p>";
    html += "<p>EPUB / MOBI / AZW3 / PDF / DJVU / CHM / CBZ / CBR / TXT / HTML / MD</p>";
    html += "</div></body></html>";
    return html;
}

// ============================================================================
// B6 #3：查找命中列表自绘项（wxPanel + wxDC；双平台同源）
//   行高 36 DIP 随 DPI 缩放；两行布局：章名行（次要/主文字）+ 上下文行，命中段
//   按 ctx_hit_off/len 偏移以 accent 高亮；悬停/选中/分隔线走 theme token。
// ============================================================================

struct FindHit
{
    std::string chapter;   // 章名行
    std::string context;   // 上下文纯文本（UTF-8）
    size_t hit_off = 0;    // 命中段在 context 内字节偏移
    size_t hit_len = 0;    // 命中段字节长度
    int    spine = -1;     // A1-1：章节下标（全书模式；章节内查找为 -1）
    size_t chapter_offset = 0; // A1-1：命中段在本章纯文本内偏移（章内定位）
};

class FindHitList : public wxPanel
{
public:
    std::function<void(int)> OnSelect;

    explicit FindHitList(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        m_scroll = new wxScrollBar(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSB_VERTICAL);
        Bind(wxEVT_PAINT, &FindHitList::OnPaint, this);
        Bind(wxEVT_MOTION, &FindHitList::OnMotion, this);
        Bind(wxEVT_LEAVE_WINDOW, &FindHitList::OnLeave, this);
        Bind(wxEVT_LEFT_DOWN, &FindHitList::OnDown, this);
        Bind(wxEVT_MOUSEWHEEL, &FindHitList::OnWheel, this);
        Bind(wxEVT_SCROLL_TOP, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_BOTTOM, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_LINEUP, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_LINEDOWN, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_PAGEUP, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_PAGEDOWN, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_THUMBTRACK, &FindHitList::OnScroll, this);
        Bind(wxEVT_SIZE, [](wxSizeEvent& e) { e.Skip(); });
    }

    void SetHits(std::vector<FindHit> hits, std::vector<size_t> plainOffsets)
    {
        m_hits = std::move(hits);
        m_plain = std::move(plainOffsets);
        m_queried = true;
        m_sel = -1; m_hover = -1; m_top = 0;
        SyncScroll();
        Refresh(false);
    }
    void Clear()
    {
        m_hits.clear(); m_plain.clear();
        m_queried = false;
        m_sel = -1; m_hover = -1; m_top = 0;
        SyncScroll();
        Refresh(false);
    }
    int GetSelection() const { return m_sel; }
    void SetSelection(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_hits.size())) return;
        m_sel = idx;
        if (idx < m_top) m_top = idx;
        else if (idx >= m_top + VisRows()) m_top = idx - VisRows() + 1;
        SyncScroll();
        Refresh(false);
    }
    size_t PlainOffset(int i) const
    {
        return i >= 0 && i < static_cast<int>(m_plain.size()) ? m_plain[i] : 0;
    }

private:
    std::vector<FindHit> m_hits;
    std::vector<size_t> m_plain;
    wxScrollBar* m_scroll = nullptr;
    int m_sel = -1, m_hover = -1, m_top = 0;
    bool m_queried = false;   // 是否已发起过查找（区分"待输入"与"无匹配"空态）

    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    int RowH() const { return std::max(28, static_cast<int>(36 * DpiS())); }
    int VisRows() const { return std::max(1, GetClientSize().GetHeight() / RowH()); }

    void SyncScroll()
    {
        const int maxTop = std::max(0, static_cast<int>(m_hits.size()) - VisRows());
        m_top = std::clamp(m_top, 0, maxTop);
        if (m_scroll)
            m_scroll->SetScrollbar(m_top, VisRows(), static_cast<int>(m_hits.size()), VisRows());
    }
    int HitTest(const wxPoint& p) const
    {
        const int row = m_top + p.y / RowH();
        return row >= 0 && row < static_cast<int>(m_hits.size()) ? row : -1;
    }
    void OnPaint(wxPaintEvent&);
    void OnMotion(wxMouseEvent& e) { m_hover = HitTest(e.GetPosition()); Refresh(false); e.Skip(); }
    void OnLeave(wxMouseEvent&) { m_hover = -1; Refresh(false); }
    void OnDown(wxMouseEvent& e)
    {
        const int r = HitTest(e.GetPosition());
        if (r >= 0) { SetSelection(r); if (OnSelect) OnSelect(r); }
    }
    void OnWheel(wxMouseEvent& e)
    {
        const int d = e.GetWheelRotation() > 0 ? -1 : 1;
        m_top = std::clamp(m_top + d, 0, std::max(0, static_cast<int>(m_hits.size()) - VisRows()));
        SyncScroll(); Refresh(false);
    }
    void OnScroll(wxScrollEvent&)
    {
        if (m_scroll) m_top = m_scroll->GetThumbPosition();
        SyncScroll(); Refresh(false);
    }
};

void FindHitList::OnPaint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    const theme::ThemeTokens& t = theme::current();
    const int rowH = RowH();
    const wxSize sz = GetClientSize();
    dc.SetBackground(rgba8(t.find_popup_bg));
    dc.Clear();
    const bool sbVis = m_scroll && static_cast<int>(m_hits.size()) > VisRows();
    if (m_scroll) {
        m_scroll->Show(sbVis);
        if (sbVis) m_scroll->SetSize(sz.x - 16, 0, 16, sz.y);
    }
    const int sbW = sbVis ? 16 : 0;
    const int textW = sz.x - sbW;
    const int pad = static_cast<int>(12 * DpiS());
    dc.SetFont(*wxNORMAL_FONT);

    // v2：空态提示——未输入 / 已查无匹配，两类文案区分。
    if (m_hits.empty()) {
        dc.SetTextForeground(rgba8(t.text_secondary));
        const wxString msg = wxString::FromUTF8(
            std::string(lang::tr(m_queried ? "ui.find.none" : "ui.find.empty")).c_str());
        const wxSize ext = dc.GetTextExtent(msg);
        dc.DrawText(msg, std::max(pad, (textW - ext.x) / 2), std::max(pad, (sz.y - ext.y) / 2));
        return;
    }

    for (int i = m_top; i < static_cast<int>(m_hits.size()); ++i) {
        const int y = (i - m_top) * rowH;
        if (y >= sz.y) break;
        const FindHit& h = m_hits[i];
        const bool sel = i == m_sel;
        const bool hot = !sel && i == m_hover;
        wxColor bg = rgba8(t.find_popup_bg);
        if (sel)      bg = blend_rgba(t.find_popup_bg, t.selection_bg, 20);
        else if (hot) bg = rgba8(t.hover_bg);
        dc.SetBrush(bg);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRectangle(0, y, textW, rowH);

        if (i + 1 < static_cast<int>(m_hits.size())) {
            dc.SetPen(rgba8(t.border));
            dc.DrawLine(pad, y + rowH - 1, textW - pad, y + rowH - 1);
        }

        dc.SetClippingRegion(0, y, textW, rowH);

        // 行 1：章名（选中=主文字，否则次要文字）
        dc.SetTextForeground(sel ? rgba8(t.text_primary) : rgba8(t.text_secondary));
        dc.DrawText(wxString::FromUTF8(h.chapter.c_str()), pad,
                    y + static_cast<int>(2 * DpiS()));

        // 行 2：上下文（命中段 accent 高亮，偏移 ctx_hit_off/len 还原）
        const size_t off = std::min(h.hit_off, h.context.size());
        const size_t len = std::min(h.hit_len, h.context.size() - off);
        const wxString pre = wxString::FromUTF8(h.context.substr(0, off).c_str());
        const wxString hit = wxString::FromUTF8(h.context.substr(off, len).c_str());
        const wxString post = wxString::FromUTF8(h.context.substr(off + len).c_str());
        const int cy = y + static_cast<int>(19 * DpiS());
        int x = pad;
        dc.SetTextForeground(rgba8(t.text_primary));
        dc.DrawText(pre, x, cy);
        x += dc.GetTextExtent(pre).x;
        dc.SetTextForeground(rgba8(t.accent));
        dc.DrawText(hit, x, cy);
        x += dc.GetTextExtent(hit).x;
        dc.SetTextForeground(rgba8(t.text_primary));
        dc.DrawText(post, x, cy);

        dc.DestroyClippingRegion();
    }
}


// A1-2：命令项生效快捷键——按加速器默认表 + g_cfg.keys 覆盖解析；未登记回落目录默认值。
static std::string palette_shortcut_for(const palette::Entry& e)
{
    for (std::size_t i = 0; i < accel::count(); ++i) {
        const auto& d = accel::table()[i];
        const bool match = (e.kind == palette::Kind::Shell && d.shellId == e.shellId)
                         || (e.kind == palette::Kind::Cmd && d.cmd == e.cmd);
        if (match) {
            const auto it = g_cfg.keys.find(d.key);
            return it != g_cfg.keys.end() ? it->second : std::string(d.def);
        }
    }
    return e.shortcut;
}

// A1-2：命令面板结果列表（自绘面板；单行：命令名 + 分类 + 右侧快捷键回显）。
class PaletteList : public wxPanel
{
public:
    std::function<void(int)> OnActivate;

    explicit PaletteList(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &PaletteList::OnPaint, this);
        Bind(wxEVT_MOTION, &PaletteList::OnMotion, this);
        Bind(wxEVT_LEAVE_WINDOW, &PaletteList::OnLeave, this);
        Bind(wxEVT_LEFT_DOWN, &PaletteList::OnDown, this);
        Bind(wxEVT_MOUSEWHEEL, &PaletteList::OnWheel, this);
    }

    void SetRows(std::vector<palette::Entry> rows)
    {
        m_rows = std::move(rows);
        m_sel = m_rows.empty() ? -1 : 0;
        m_hover = -1; m_top = 0;
        Refresh(false);
    }
    int GetSelection() const { return m_sel; }
    void SetSelection(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        m_sel = idx;
        if (idx < m_top) m_top = idx;
        else if (idx >= m_top + VisRows()) m_top = idx - VisRows() + 1;
        Refresh(false);
    }
    void MoveSelection(int delta)
    {
        if (m_rows.empty()) return;
        const int next = std::clamp(m_sel + delta, 0, static_cast<int>(m_rows.size()) - 1);
        SetSelection(next);
    }
    const palette::Entry* Row(int i) const
    {
        return i >= 0 && i < static_cast<int>(m_rows.size()) ? &m_rows[i] : nullptr;
    }

private:
    std::vector<palette::Entry> m_rows;
    int m_sel = -1, m_hover = -1, m_top = 0;

    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    int RowH() const { return std::max(28, static_cast<int>(32 * DpiS())); }
    int VisRows() const { return std::max(1, GetClientSize().GetHeight() / RowH()); }

    int HitTest(const wxPoint& p) const
    {
        const int row = m_top + p.y / RowH();
        return row >= 0 && row < static_cast<int>(m_rows.size()) ? row : -1;
    }
    void OnPaint(wxPaintEvent&);
    void OnMotion(wxMouseEvent& e) { m_hover = HitTest(e.GetPosition()); Refresh(false); e.Skip(); }
    void OnLeave(wxMouseEvent&) { m_hover = -1; Refresh(false); }
    void OnDown(wxMouseEvent& e)
    {
        const int r = HitTest(e.GetPosition());
        if (r >= 0) { SetSelection(r); if (OnActivate) OnActivate(r); }
    }
    void OnWheel(wxMouseEvent& e)
    {
        const int d = e.GetWheelRotation() > 0 ? -1 : 1;
        m_top = std::clamp(m_top + d, 0, std::max(0, static_cast<int>(m_rows.size()) - VisRows()));
        Refresh(false);
    }
};

void PaletteList::OnPaint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    const theme::ThemeTokens& t = theme::current();
    const int rowH = RowH();
    const wxSize sz = GetClientSize();
    dc.SetBackground(rgba8(t.find_popup_bg));
    dc.Clear();
    const int pad = static_cast<int>(12 * DpiS());
    dc.SetFont(*wxNORMAL_FONT);

    if (m_rows.empty()) {
        dc.SetTextForeground(rgba8(t.text_secondary));
        const wxString msg = wxString::FromUTF8(std::string(lang::tr("ui.palette.none")).c_str());
        const wxSize ext = dc.GetTextExtent(msg);
        dc.DrawText(msg, std::max(pad, (sz.x - ext.x) / 2), std::max(pad, (sz.y - ext.y) / 2));
        return;
    }

    for (int i = m_top; i < static_cast<int>(m_rows.size()); ++i) {
        const int y = (i - m_top) * rowH;
        if (y >= sz.y) break;
        const palette::Entry& e = m_rows[i];
        const bool sel = i == m_sel;
        const bool hot = !sel && i == m_hover;
        wxColor bg = rgba8(t.find_popup_bg);
        if (sel)      bg = blend_rgba(t.find_popup_bg, t.selection_bg, 20);
        else if (hot) bg = rgba8(t.hover_bg);
        dc.SetBrush(bg);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRectangle(0, y, sz.x, rowH);

        if (i + 1 < static_cast<int>(m_rows.size())) {
            dc.SetPen(rgba8(t.border));
            dc.DrawLine(pad, y + rowH - 1, sz.x - pad, y + rowH - 1);
        }

        dc.SetClippingRegion(0, y, sz.x, rowH);
        const int cy = y + (rowH - dc.GetCharHeight()) / 2;

        const wxString label = wxString::FromUTF8(std::string(lang::tr(e.labelKey.c_str())).c_str());
        dc.SetTextForeground(sel ? rgba8(t.text_primary) : rgba8(t.text_primary));
        dc.DrawText(label, pad, cy);
        int x = pad + dc.GetTextExtent(label).x + static_cast<int>(8 * DpiS());

        const wxString cat = wxString::FromUTF8(std::string(lang::tr(e.categoryKey.c_str())).c_str());
        dc.SetTextForeground(rgba8(t.text_secondary));
        dc.DrawText(cat, x, cy);

        // 快捷键回显右对齐（配置覆盖后的生效手势）。
        const wxString shortcut = wxString::FromUTF8(palette_shortcut_for(e).c_str());
        if (!shortcut.empty()) {
            const int sw = dc.GetTextExtent(shortcut).x;
            dc.SetTextForeground(rgba8(t.text_secondary));
            dc.DrawText(shortcut, sz.x - pad - sw, cy);
        }
        dc.DestroyClippingRegion();
    }
}


// ============================================================================
// B6 #7：近 7 日时长柱状图（wxDC 自绘；替代退役 D2D 独立 Factory/RenderTarget）
// ============================================================================

class StatsChartPanel : public wxPanel
{
public:
    explicit StatsChartPanel(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 180), wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &StatsChartPanel::OnPaint, this);
    }
    void SetData(const StatsData* d) { m_data = d; Refresh(false); }

private:
    const StatsData* m_data = nullptr;
    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    void OnPaint(wxPaintEvent&);
};

static double stats_nice_max(double maxSec)
{
    static const double kSteps[] = {
        30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800,
        21600, 43200, 86400, 172800, 604800, 2592000 };
    const double want = maxSec < 1.0 ? 1.0 : maxSec * 1.02;
    for (double v : kSteps) if (v >= want) return v;
    return (maxSec / 86400.0) < 1.0 ? 86400.0
        : (static_cast<double>(static_cast<int64_t>(maxSec / 86400.0)) + 1.0) * 86400.0;
}

void StatsChartPanel::OnPaint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    const theme::ThemeTokens& t = theme::current();
    const wxSize sz = GetClientSize();
    const int W = std::max(1, sz.x);
    const int H = std::max(1, sz.y);
    const double s = DpiS();

    dc.SetBackground(rgba8(t.window_bg));
    dc.Clear();
    dc.SetFont(*wxNORMAL_FONT);

    const int px0 = static_cast<int>(16 * s), px1 = W - static_cast<int>(16 * s);
    const int top = static_cast<int>(16 * s), bottom = H - static_cast<int>(30 * s);
    if (!m_data || bottom <= top + static_cast<int>(20 * s) || px1 <= px0 + static_cast<int>(20 * s)) return;

    double maxSec = 0.0;
    for (double v : m_data->day7Sec) if (v > maxSec) maxSec = v;

    if (maxSec <= 0.0) {
        // 7 天内无阅读记录（或库不可读）
        dc.SetPen(rgba8(t.border));
        dc.DrawLine(px0, bottom, px1, bottom);
        dc.SetTextForeground(rgba8(t.text_secondary));
        const std::string empty = m_data->timeOk
            ? std::string(lang::tr("stats.chart.empty")) : std::string(lang::tr("stats.chart.no_db"));
        dc.DrawText(wxString::FromUTF8(empty.c_str()), px0, (top + bottom) / 2);
        return;
    }

    const double nice = stats_nice_max(maxSec);
    const int plotH = bottom - top;
    const double slot = static_cast<double>(px1 - px0) / 7.0;
    double barW = slot * 0.5;
    if (barW > 70.0 * s) barW = 70.0 * s;

    dc.SetPen(rgba8(t.border));
    dc.DrawLine(px0, bottom, px1, bottom);

    for (int i = 0; i < 7; ++i) {
        const double cx = px0 + slot * (i + 0.5);
        const double v = m_data->day7Sec[i];
        int bh = static_cast<int>(v / nice * plotH);
        bh = std::clamp(bh, 0, plotH - 1);

        if (v > 0.0) {
            dc.SetBrush(rgba8(t.accent));
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.DrawRectangle(static_cast<int>(cx - barW * 0.5), bottom - bh,
                             static_cast<int>(barW), bh);
        } else {
            // 零值占位短柱，保持 7 槽可见
            dc.SetBrush(rgba8(t.border));
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.DrawRectangle(static_cast<int>(cx - barW * 0.5), bottom - 3,
                             static_cast<int>(barW), 2);
        }

        // 数值标签（柱顶上方居中）
        const wxString vs = wxString::FromUTF8(stats_fmt_short(v).c_str());
        const wxSize vsz = dc.GetTextExtent(vs);
        int vy = bottom - bh - 22 * static_cast<int>(s);
        if (vy < 2 * static_cast<int>(s)) vy = 2 * static_cast<int>(s);
        dc.SetTextForeground(rgba8(t.accent));
        dc.DrawText(vs, static_cast<int>(cx - vsz.x / 2.0), vy);

        // 日期标签（基线下方居中）
        dc.SetTextForeground(rgba8(t.text_secondary));
        const wxString ds = wxString::FromUTF8(m_data->day7Label[i].c_str());
        const wxSize dsz = dc.GetTextExtent(ds);
        dc.DrawText(ds, static_cast<int>(cx - dsz.x / 2.0), bottom + 2 * static_cast<int>(s));
    }
}

// ============================================================================
// B6 #7：Top10 占比条列表（wxPanel + wxDC；排名/书名/比例条/占比/时长/最后阅读）
// ============================================================================

class StatsBookList : public wxPanel
{
public:
    explicit StatsBookList(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &StatsBookList::OnPaint, this);
    }
    void SetData(const StatsData* d) { m_data = d; Refresh(false); }
    int RowCount() const { return m_data ? static_cast<int>(m_data->books.size()) : 0; }
    int SuggestHeight() const { return RowCount() * RowH() + 8; }

private:
    const StatsData* m_data = nullptr;
    int m_hover = -1;
    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    int RowH() const { return std::max(42, static_cast<int>(46 * DpiS())); }
    void OnPaint(wxPaintEvent&);
};

void StatsBookList::OnPaint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    const theme::ThemeTokens& t = theme::current();
    const wxSize sz = GetClientSize();
    const double s = DpiS();
    dc.SetBackground(rgba8(t.window_bg));
    dc.Clear();
    dc.SetFont(*wxNORMAL_FONT);

    if (!m_data) return;
    if (m_data->books.empty()) {
        dc.SetTextForeground(rgba8(t.text_secondary));
        dc.DrawText(wxString::FromUTF8(std::string(lang::tr("stats.books.empty")).c_str()), 12, 12);
        return;
    }

    const int rowH = RowH();
    const int pad = static_cast<int>(12 * s);
    // 固定指标列（右起，收窄，标题区弹性优先）：最后阅读 / 均单次 / 开书次数 / 时长 / 占比
    const int wLast = static_cast<int>(88 * s), wAvg = static_cast<int>(64 * s);
    const int wSess = static_cast<int>(50 * s), wDur = static_cast<int>(74 * s);
    const int wPct = static_cast<int>(38 * s), gap = static_cast<int>(10 * s);
    const int right = sz.x - pad;
    const int xLast = right - wLast;
    const int xAvg  = xLast - gap - wAvg;
    const int xSess = xAvg - gap - wSess;
    const int xDur  = xSess - gap - wDur;
    const int xPct  = xDur - gap - wPct;

    const int tx = pad + static_cast<int>(28 * s) + pad;
    const int tRight = xPct - gap;
    const int titleW = std::max(0, tRight - tx);

    const int64_t first = m_data->books.empty() ? 0 : m_data->books.front().totalSec;

    for (size_t idx = 0; idx < m_data->books.size(); ++idx) {
        const BookStat& bk = m_data->books[idx];
        const int y = static_cast<int>(idx * rowH);
        if (y >= sz.y) break;

        dc.SetBrush(rgba8(t.window_bg));
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRectangle(0, y, sz.x, rowH);

        // 排名（次要文字）
        dc.SetTextForeground(rgba8(t.text_secondary));
        wxString rank;
        rank.Printf(L"%llu.", static_cast<unsigned long long>(idx + 1));
        dc.DrawText(rank, pad, y + 6 * static_cast<int>(s));

        const int pct = first > 0
            ? std::clamp(static_cast<int>(bk.totalSec * 100.0 / first + 0.5), 0, 100) : 0;

        // 书名（主文字）；副标题行：作者 · 字数 · 孤儿标记（次要文字）
        dc.SetTextForeground(rgba8(t.text_primary));
        if (titleW > 0) {
            dc.SetClippingRegion(tx, y, titleW, rowH);
            dc.DrawText(wxString::FromUTF8(bk.title.c_str()), tx, y + 6 * static_cast<int>(s));
            dc.DestroyClippingRegion();
        }

        std::string meta;
        if (!bk.author.empty()) meta = bk.author;
        if (bk.totalWords > 0) {
            if (!meta.empty()) meta += " · ";
            meta += std::to_string(bk.totalWords) + " " + std::string(lang::tr("stats.book.words_unit"));
        }
        if (bk.orphan) {
            if (!meta.empty()) meta += " · ";
            meta += std::string(lang::tr("stats.book.orphan"));
        }
        if (!meta.empty()) {
            dc.SetTextForeground(rgba8(t.text_secondary));
            if (titleW > 0) {
                dc.SetClippingRegion(tx, y, titleW, rowH);
                dc.DrawText(wxString::FromUTF8(meta.c_str()), tx, y + 22 * static_cast<int>(s));
                dc.DestroyClippingRegion();
            }
        }

        // 相对占比条：落在标题区底部（轨道 = 背景与边框 50% 混合，填充 = accent × 占比）
        if (titleW > 0) {
            const int barH = static_cast<int>(6 * s);
            const int by = y + rowH - barH - static_cast<int>(6 * s);
            dc.SetBrush(blend_rgba(t.window_bg, t.border, 50));
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.DrawRectangle(tx, by, titleW, barH);
            if (pct > 0) {
                dc.SetBrush(rgba8(t.accent));
                dc.DrawRectangle(tx, by, titleW * pct / 100, barH);
            }
        }

        // 占比 / 时长 / 开书次数 / 均单次 / 最后阅读（次要文字）
        dc.SetTextForeground(rgba8(t.text_secondary));
        wxString pctTxt; pctTxt.Printf(L"%d%%", pct);
        const wxSize psz = dc.GetTextExtent(pctTxt);
        dc.DrawText(pctTxt, xPct + wPct - psz.x, y + rowH / 2 - psz.y / 2);
        dc.DrawText(wxString::FromUTF8(stats_fmt_duration(bk.totalSec).c_str()),
                    xDur, y + rowH / 2 - dc.GetCharHeight() / 2);
        wxString openTxt; openTxt.Printf(L"×%d", bk.openCount);
        dc.DrawText(openTxt, xSess, y + rowH / 2 - dc.GetCharHeight() / 2);
        dc.DrawText(wxString::FromUTF8(stats_fmt_duration(bk.avgSessionSec).c_str()),
                    xAvg, y + rowH / 2 - dc.GetCharHeight() / 2);
        dc.DrawText(wxString::FromUTF8(stats_fmt_relative(bk.lastOpenUs, m_data->todayNum).c_str()),
                    xLast, y + rowH / 2 - dc.GetCharHeight() / 2);

        // 分隔线：1px border，最后一行不画
        if (idx + 1 < m_data->books.size()) {
            dc.SetPen(rgba8(t.border));
            dc.DrawLine(pad, y + rowH - 1, right, y + rowH - 1);
        }
    }
}

// ---- 近 30 天趋势折线（复用 StatsChartPanel 的 nice-max / accent 绘制口径） ----
class StatsTrendPanel : public wxPanel
{
public:
    explicit StatsTrendPanel(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 160), wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &StatsTrendPanel::OnPaint, this);
    }
    void SetData(const StatsData* d) { m_data = d; Refresh(false); }

private:
    const StatsData* m_data = nullptr;
    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    void OnPaint(wxPaintEvent&);
};

void StatsTrendPanel::OnPaint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    const theme::ThemeTokens& t = theme::current();
    const wxSize sz = GetClientSize();
    const int W = std::max(1, sz.x);
    const int H = std::max(1, sz.y);
    const double s = DpiS();
    dc.SetBackground(rgba8(t.window_bg));
    dc.Clear();
    dc.SetFont(*wxNORMAL_FONT);

    const int px0 = static_cast<int>(16 * s), px1 = W - static_cast<int>(16 * s);
    const int top = static_cast<int>(16 * s), bottom = H - static_cast<int>(28 * s);
    if (!m_data || m_data->last30.empty() || bottom <= top || px1 <= px0) return;

    double maxSec = 0.0;
    for (const auto& d : m_data->last30) maxSec = std::max(maxSec, d.us / 1000000.0);
    if (maxSec <= 0.0) {
        dc.SetPen(rgba8(t.border));
        dc.DrawLine(px0, bottom, px1, bottom);
        dc.SetTextForeground(rgba8(t.text_secondary));
        dc.DrawText(wxString::FromUTF8(std::string(lang::tr("stats.chart.empty")).c_str()),
                    px0, (top + bottom) / 2);
        return;
    }

    const double nice = stats_nice_max(maxSec);
    const int plotH = bottom - top;
    const int n = static_cast<int>(m_data->last30.size());
    const double slot = static_cast<double>(px1 - px0) / std::max(1, n - 1);

    dc.SetPen(rgba8(t.border));
    dc.DrawLine(px0, bottom, px1, bottom);

    // 折线 + 端点圆点（accent）。
    dc.SetPen(rgba8(t.accent));
    wxPoint prev;
    bool havePrev = false;
    for (int i = 0; i < n; ++i) {
        const double v = m_data->last30[i].us / 1000000.0;
        const int x = static_cast<int>(px0 + slot * i);
        const int y = bottom - static_cast<int>(v / nice * plotH);
        if (havePrev) dc.DrawLine(prev.x, prev.y, x, y);
        prev = wxPoint(x, y);
        havePrev = true;
        dc.SetBrush(rgba8(t.accent));
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawCircle(x, y, static_cast<int>(2.2 * s));
        dc.SetPen(rgba8(t.accent));
    }

    // 每 5 天一个日期标签（MM/DD）。
    dc.SetTextForeground(rgba8(t.text_secondary));
    for (int i = 0; i < n; i += 5) {
        const int64_t dayNum = m_data->last30[i].dayNum;
        const std::time_t daySec = static_cast<std::time_t>(dayNum * 86400 - 43200);
        std::tm dl {};
        if (localtime_port(daySec, dl)) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%02d/%02d", dl.tm_mon + 1, dl.tm_mday);
            const wxString ds = wxString::FromUTF8(buf);
            const wxSize dsz = dc.GetTextExtent(ds);
            const int x = static_cast<int>(px0 + slot * i);
            dc.DrawText(ds, x - dsz.x / 2, bottom + 2 * static_cast<int>(s));
        }
    }
}

// ---- 24h 时段分布（细柱；按碎片开始时刻本地小时归属） ----
class StatsHourPanel : public wxPanel
{
public:
    explicit StatsHourPanel(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 150), wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &StatsHourPanel::OnPaint, this);
    }
    void SetData(const StatsData* d) { m_data = d; Refresh(false); }

private:
    const StatsData* m_data = nullptr;
    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    void OnPaint(wxPaintEvent&);
};

void StatsHourPanel::OnPaint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    const theme::ThemeTokens& t = theme::current();
    const wxSize sz = GetClientSize();
    const int W = std::max(1, sz.x);
    const int H = std::max(1, sz.y);
    const double s = DpiS();
    dc.SetBackground(rgba8(t.window_bg));
    dc.Clear();
    dc.SetFont(*wxNORMAL_FONT);

    const int px0 = static_cast<int>(16 * s), px1 = W - static_cast<int>(16 * s);
    const int top = static_cast<int>(16 * s), bottom = H - static_cast<int>(28 * s);
    if (!m_data || bottom <= top || px1 <= px0) return;

    double maxUs = 0;
    for (auto v : m_data->hourUs) maxUs = std::max(maxUs, static_cast<double>(v));
    if (maxUs <= 0.0) {
        dc.SetPen(rgba8(t.border));
        dc.DrawLine(px0, bottom, px1, bottom);
        dc.SetTextForeground(rgba8(t.text_secondary));
        dc.DrawText(wxString::FromUTF8(std::string(lang::tr("stats.chart.empty")).c_str()),
                    px0, (top + bottom) / 2);
        return;
    }

    const double nice = stats_nice_max(maxUs / 1000000.0) * 1000000.0;
    const int plotH = bottom - top;
    const double slot = static_cast<double>(px1 - px0) / 24.0;
    const double barW = slot * 0.62;

    dc.SetPen(rgba8(t.border));
    dc.DrawLine(px0, bottom, px1, bottom);

    for (int h = 0; h < 24; ++h) {
        const double v = m_data->hourUs[h];
        const int x = static_cast<int>(px0 + slot * h + (slot - barW) / 2);
        int bh = static_cast<int>(v / nice * plotH);
        bh = std::clamp(bh, 0, plotH - 1);
        dc.SetBrush(rgba8(v > 0 ? t.accent : t.border));
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRectangle(x, bottom - bh, static_cast<int>(barW), bh);
    }

    dc.SetTextForeground(rgba8(t.text_secondary));
    for (int h = 0; h < 24; h += 6) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%02d", h);
        const wxString ds = wxString::FromUTF8(buf);
        const wxSize dsz = dc.GetTextExtent(ds);
        const int x = static_cast<int>(px0 + slot * h + slot / 2);
        dc.DrawText(ds, x - dsz.x / 2, bottom + 2 * static_cast<int>(s));
    }
}

// ---- 阅读日历热力图（GitHub 风格；近 120 天，按日格子 + 四级 accent 深浅） ----
class StatsHeatPanel : public wxPanel
{
public:
    explicit StatsHeatPanel(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 170), wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &StatsHeatPanel::OnPaint, this);
    }
    void SetData(const StatsData* d) { m_data = d; Refresh(false); }

private:
    const StatsData* m_data = nullptr;
    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    void OnPaint(wxPaintEvent&);
};

void StatsHeatPanel::OnPaint(wxPaintEvent&)
{
    wxPaintDC dc(this);
    const theme::ThemeTokens& t = theme::current();
    const wxSize sz = GetClientSize();
    const int W = std::max(1, sz.x);
    const int H = std::max(1, sz.y);
    const double s = DpiS();
    dc.SetBackground(rgba8(t.window_bg));
    dc.Clear();
    dc.SetFont(*wxNORMAL_FONT);

    if (!m_data) return;
    std::map<int64_t, int64_t> active;
    int64_t maxSec = 0;
    for (const auto& d : m_data->heatDays) {
        active[d.dayNum] = d.us;
        maxSec = std::max(maxSec, d.us);
    }
    const int64_t todayNum = m_data->todayNum;
    const int px0 = static_cast<int>(16 * s), top = static_cast<int>(16 * s);
    const int cell = static_cast<int>(12 * s), gap = static_cast<int>(3 * s);
    const int days = 120;

    if (maxSec <= 0) {
        dc.SetTextForeground(rgba8(t.text_secondary));
        dc.DrawText(wxString::FromUTF8(std::string(lang::tr("stats.chart.empty")).c_str()),
                    px0, top + static_cast<int>(20 * s));
        return;
    }

    // 列 = 周，行 = 星期（0=周日 … 6=周六）；从 today-119 起铺到今天。
    for (int i = days - 1; i >= 0; --i) {
        const int64_t dayNum = todayNum - i;
        const int col = (days - 1 - i) / 7;
        const int row = static_cast<int>(((dayNum % 7) + 7) % 7);
        const int x = px0 + col * (cell + gap);
        const int y = top + row * (cell + gap);
        if (x + cell > W) break;

        const auto it = active.find(dayNum);
        wxColor fill;
        if (it == active.end() || it->second <= 0) {
            fill = blend_rgba(t.window_bg, t.border, 35);
        } else {
            const double ratio = static_cast<double>(it->second) / static_cast<double>(maxSec);
            const int level = ratio >= 0.75 ? 4 : ratio >= 0.5 ? 3 : ratio >= 0.25 ? 2 : 1;
            static const int kAlpha[] = { 0, 28, 52, 76, 100 };
            fill = blend_rgba(t.window_bg, t.accent, kAlpha[level]);
        }
        dc.SetBrush(fill);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRectangle(x, y, cell, cell);
    }
}

class BookChapterSource;  // A1-1：Book → 章节源适配（定义见 html_to_plain 之后）

struct HostState {
    wxSplitterWindow* splitter = nullptr;
    wxTreeCtrl* toc = nullptr;
    wxWindow* canvas = nullptr;
    wxPanel* canvasWrap = nullptr;   // 画布 + 原生纵向滚动条横向容器
    wxScrollBar* vscroll = nullptr;  // 文档区原生标准纵向滚动条（wx 平台绘制，随 Appearance 亮暗适配）
    // v2 状态栏：宿主根面板底部一行自建（章节主字段 + 右侧排版元信息），不用原生 wxStatusBar。
    wxPanel* statusRow = nullptr;
    wxStaticText* statusChapter = nullptr;
    wxStaticText* statusMeta = nullptr;
    wxPanel* statusSep = nullptr;
    wxMenuBar* menubar = nullptr;

    // v2：TOC 树节点与 spine 下标对齐映射（回写当前章选中态用）。
    std::vector<wxTreeItemId> tocIds;
    bool suppressTocEvent = false;

    // batch25：Linux 标签栏接线——快照式标签（路径 + 位置），单渲染宿主复用。
    wxNotebook* tabs = nullptr;
    bool suppressTabEvent = false;
    std::vector<std::string> tabPaths;
    std::vector<float> tabScroll;
    std::vector<int> tabSpine;
    std::vector<bool> tabLoaded;
    int activeTab = -1;
    // CrashFix：open_book 重入抑制位。开书过程中若定时器/模态消息泵再次投递
    // 开书事件，直接跳过，避免嵌套开书导致递归（旧版曾经异常对话框模态泵重入
    // 标签登记/排版路径，层层叠加耗尽栈）。
    bool openBookBusy = false;

    std::unique_ptr<render::IMetrics> metrics;
    std::unique_ptr<render::SoftwareRenderTarget> target;
    std::unique_ptr<PortableContainer> container;
    std::shared_ptr<Book> book;
    litehtml::document::ptr doc;

    // ---- P2：跨帧复用的离屏位图缓冲（on_paint 不再每帧分配 w*h*3 字节） ----
    wxImage paintImage;
    int paintW = 0;
    int paintH = 0;

    // ---- P2：章节文档/排版缓存身份键（命中则跳过 createFromString+render） ----
    const Book* cacheBook = nullptr;
    int cacheSpine = -1;
    std::string cacheHtml;
    int cacheFontSize = -1;
    float cacheLineHeight = -1.0f;
    int cacheDocWidth = -1;
    int cacheLayoutW = -1;
    int cacheWidthMode = -1;
    // B8：字体族 / 族覆盖开关同为排版缓存身份键（换族须重建文档，不沿用旧排版）。
    std::string cacheFontFamily;
    bool cacheFamilyOverride = false;
    // v2：D7 排版参数同为排版缓存身份键（段距/缩进/两端对齐/字号覆盖）。
    int   cacheParaSpacing = -1;
    float cacheIndentEm = -1.0f;
    bool  cacheJustify = false;
    bool  cacheSizeOverride = false;

    int cur_spine = 0;
    float scroll_y = 0.0f;
    float doc_h = 0.0f;
    float zoom = 1.0f;
    // 版心水平居中偏移（文档坐标，已除 zoom）；窄窗（画布宽 ≤ 版心宽）时为 0。
    float offset_x_doc = 0.0f;

    // ---- B5/B6：查找条（#2 框架 + #3 命中列表自绘） ----
    wxPanel*    findBar = nullptr;
    wxTextCtrl* findText = nullptr;
    FindHitList* findHits = nullptr;
    wxStaticText* findCount = nullptr;
    wxTimer*    findFocusTimer = nullptr;  // 失焦延迟收起浮层
    std::vector<size_t> hitOffsets;
    std::string chapterPlain;
    int findSel = -1;
    bool findKeepOpen = false;  // 测试钩子置位：采帧期间禁用失焦自动收起

    // ---- A1-2：命令面板浮层（Ctrl+K；复用查找浮层主题 token 与失焦收起口径） ----
    wxPanel*      palettePanel = nullptr;
    wxTextCtrl*   paletteText = nullptr;
    PaletteList*  paletteList = nullptr;
    wxTimer*      paletteFocusTimer = nullptr;
    std::vector<palette::Entry> paletteRows;
    bool          paletteKeepOpen = false;
    std::function<void(const palette::Entry&)> paletteExecutor;

    // ---- A1-1：全书搜索（跨章分片；wxTimer 驱动，取消位章边界检查） ----
    std::unique_ptr<fbs::Searcher> fbs;
    std::unique_ptr<BookChapterSource> fbsSource;
    wxTimer*    fbsTimer = nullptr;
    wxChoice*   fbsMode = nullptr;
    wxStaticText* fbsProgress = nullptr;
    wxButton*   fbsCancel = nullptr;
    std::vector<fbs::Hit> fbsHits;
    bool fbsModeFull = false;
    bool fbsAutoJump = false;       // 测试钩子：扫描完成后自动选中首条命中并跳转
    bool pendingHit = false;        // 跨章跳转后待应用的章内定位偏移
    size_t pendingHitOffset = 0;

    // ---- L1-b：文本选区 / 链接锚导航 ----
    sel::Range  selection;          // 文档坐标选区（锚点 / 焦点）
    std::string pendingFragment;    // 跨章跳转后待定位的锚点名（#id / #name）
    std::string copiedText;         // 最近一次复制内容（测试钩子取证）

    // ---- B5：tooltip 弹层（#11；#39-4 文档悬停：文本摘要 / 图片缩略双形态） ----
    wxFrame* tooltip = nullptr;
    wxStaticText* tooltipLabel = nullptr;
    wxStaticBitmap* tooltipBitmap = nullptr;
    wxTimer* tooltipTimer = nullptr;
    std::string tooltipPending;
    wxImage  tooltipImage;
    bool     tooltipIsImage = false;
    litehtml::element::ptr lastHoverEl;
    wxPoint tooltipPos;

    // ---- B5：图片窗（#10） ----
    wxDialog*      imageDlg = nullptr;
    wxStaticBitmap* imageBmp = nullptr;
    wxImage        image;
    double         imageZoom = 1.0;
    wxPoint        imageDrag;
    bool           imageDragging = false;
    // v2：多图切换（本章图片表顺序快照 + 当前下标）。
    std::vector<std::string> imageKeys;
    int            imageIndex = -1;
    wxButton*      imgPrev = nullptr;
    wxButton*      imgNext = nullptr;
    wxStaticText*  imgZoomLabel = nullptr;

    // ---- N3：自定义背景图解码缓存（路径变更时重建；空 = 无图，沿用纯色清屏） ----
    std::string  bgCachePath;
    int          bgCacheW = 0;
    int          bgCacheH = 0;
    std::vector<std::uint8_t> bgCacheRgba;
    // 拉伸模式预缩放缓冲（draw_image_rgba 通道约定源网格 = 目标 w/h；消费侧先按
    // 视口尺寸最近邻缩放，引擎 TU 不改）。
    int          bgScaleW = 0;
    int          bgScaleH = 0;
    std::vector<std::uint8_t> bgScaleRgba;

    // ---- B5：定时器（重排防抖 / 记录 tick / drain 落盘 / 测试钩子轮询） ----
    wxTimer* relayoutTimer = nullptr;
    wxTimer* recordTimer = nullptr;
    wxTimer* flushTimer = nullptr;
    wxTimer* hookTimer = nullptr;

    // ---- R1/R4：tick 计时与前台活跃判定 ----
    int64_t lastTickUs = 0;
    bool appActive = true;
    int64_t inactiveSinceUs = 0;

    // ---- R3：待应用的进度锚点（首帧排版完成后按三级降级定位） ----
    bool        pendingAnchor = false;
    float       pendingRatio = -1.0f;
    std::string pendingSnippet;
    std::string pendingFingerprint;
    int         pendingLastOffset = 0;

    // ---- B5：状态位 ----
    bool homeActive = false;
    std::string lastError;
    std::function<void()> themeChanged;   // N1：主题变更 → 壳层同步 wx 外观
} g_host;

// N3：背景图解码缓存。stb 内存解码（与书内图片同一解码器）；缓存键 = 配置路径，
// 路径未变不重复读盘；文件缺失 / 解码失败置空，回退纯色背景清屏。
static void ensure_bg_image()
{
    if (g_host.bgCachePath == g_cfg.bg_image_path) return;
    g_host.bgCachePath = g_cfg.bg_image_path;
    g_host.bgCacheW = g_host.bgCacheH = 0;
    g_host.bgCacheRgba.clear();
    g_host.bgScaleW = g_host.bgScaleH = 0;
    g_host.bgScaleRgba.clear();
    if (g_cfg.bg_image_path.empty()) return;

    std::ifstream f(plat::fs_path_from_utf8(g_cfg.bg_image_path), std::ios::binary);
    if (!f.is_open()) return;
    std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.empty()) return;

    int w = 0, h = 0, comp = 0;
    unsigned char* data = stbi_load_from_memory(
        reinterpret_cast<const unsigned char*>(bytes.data()),
        static_cast<int>(bytes.size()), &w, &h, &comp, 4);
    if (data && w > 0 && h > 0) {
        g_host.bgCacheW = w;
        g_host.bgCacheH = h;
        g_host.bgCacheRgba.assign(data, data + static_cast<std::size_t>(w) * h * 4);
    }
    if (data) stbi_image_free(data);
}

// N3：拉伸模式——消费侧最近邻预缩放到目标视口尺寸（draw_image_rgba 通道约定源网格
// = 目标 w/h；不在引擎 TU 内做缩放）。缓存键 = 路径 + 目标宽高。
static void ensure_bg_scaled(int dst_w, int dst_h)
{
    if (dst_w <= 0 || dst_h <= 0) return;
    if (g_host.bgScaleW == dst_w && g_host.bgScaleH == dst_h &&
        !g_host.bgScaleRgba.empty()) return;
    g_host.bgScaleW = dst_w;
    g_host.bgScaleH = dst_h;
    g_host.bgScaleRgba.assign(static_cast<std::size_t>(dst_w) * dst_h * 4, 0);
    const int sw = g_host.bgCacheW;
    const int sh = g_host.bgCacheH;
    if (sw <= 0 || sh <= 0) return;
    // A5-9：背景拉伸双线性插值（旧最近邻放大出现硬锯齿）；RGBA 四通道同步加权。
    const std::uint8_t* src = g_host.bgCacheRgba.data();
    auto sample_bilinear = [&](float fx, float fy, std::uint8_t* dp) {
        fx = std::clamp(fx, 0.0f, static_cast<float>(sw - 1));
        fy = std::clamp(fy, 0.0f, static_cast<float>(sh - 1));
        const int x0 = static_cast<int>(fx);
        const int y0 = static_cast<int>(fy);
        const int x1 = std::min(sw - 1, x0 + 1);
        const int y1 = std::min(sh - 1, y0 + 1);
        const float tx = fx - static_cast<float>(x0);
        const float ty = fy - static_cast<float>(y0);
        const std::uint8_t* p00 = src + (y0 * sw + x0) * 4;
        const std::uint8_t* p10 = src + (y0 * sw + x1) * 4;
        const std::uint8_t* p01 = src + (y1 * sw + x0) * 4;
        const std::uint8_t* p11 = src + (y1 * sw + x1) * 4;
        for (int ch = 0; ch < 4; ++ch) {
            const float v = p00[ch] * (1 - tx) * (1 - ty) + p10[ch] * tx * (1 - ty) +
                            p01[ch] * (1 - tx) * ty +     p11[ch] * tx * ty;
            dp[ch] = static_cast<std::uint8_t>(std::lround(v));
        }
    };
    for (int y = 0; y < dst_h; ++y) {
        const float fy = (static_cast<float>(y) + 0.5f) * static_cast<float>(sh) / dst_h - 0.5f;
        for (int x = 0; x < dst_w; ++x) {
            const float fx = (static_cast<float>(x) + 0.5f) * static_cast<float>(sw) / dst_w - 0.5f;
            sample_bilinear(fx, fy, g_host.bgScaleRgba.data() + (y * dst_w + x) * 4);
        }
    }
}

static void set_status_text(const std::string& utf8)
{
    if (g_host.statusChapter)
        g_host.statusChapter->SetLabel(wxString::FromUTF8(utf8.c_str()));
}

// 快照离场标签的位置 + 阅读记录（内存态；标签切换/关闭路径另调 flushAsync 投递待写）。
static void snapshot_save_active()
{
    if (g_host.activeTab >= 0 && g_host.activeTab < static_cast<int>(g_host.tabPaths.size())) {
        g_host.tabScroll[g_host.activeTab] = g_host.scroll_y;
        g_host.tabSpine[g_host.activeTab] = g_host.cur_spine;
    }
    if (g_recorder && g_recorder->m_book_record.id >= 0) {
        g_recorder->m_book_record.lastSpineId = g_host.cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.scroll_y);
    }
}

// R4：前台活跃判定——壳层激活位 + 顶层窗未最小化。失焦/最小化宽限 60s 内仍计活跃。
static wxFrame* parent_frame();   // 定义见命令面层
static bool foreground_active()
{
    if (!g_host.appActive) return false;
    if (wxFrame* f = parent_frame()) {
        if (f->IsIconized()) return false;
    }
    return true;
}

// R3：把当前进度换算为章内比例 + 文本锚点（片段 + blake16 指纹）写入内存记录。
static void update_anchor_record()
{
    if (!g_recorder) return;
    auto& rec = g_recorder->m_book_record;
    const int vh = std::max(1, g_host.canvas ? g_host.canvas->GetClientSize().GetHeight() : 1);
    const float avail = std::max(0.0f, g_host.doc_h - static_cast<float>(vh));
    float ratio = avail > 1.0f ? g_host.scroll_y / avail : 0.0f;
    ratio = std::clamp(ratio, 0.0f, 1.0f);
    rec.anchorRatio = ratio;

    const std::string& plain = g_host.chapterPlain;
    std::string snippet;
    if (!plain.empty()) {
        const size_t center = std::min(plain.size() - 1,
            static_cast<size_t>(ratio * static_cast<float>(plain.size())));
        const size_t lo = center >= 24 ? center - 24 : 0;
        const size_t hi = std::min(plain.size(), center + 24);
        snippet = plain.substr(lo, hi - lo);
        // 片段内折行/连续空白归一为单空格，保证回搜匹配排版差异。
        for (char& c : snippet) if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        size_t a = 0; while (a < snippet.size() && snippet[a] == ' ') ++a;
        size_t b = snippet.size(); while (b > a && snippet[b - 1] == ' ') --b;
        snippet = snippet.substr(a, b - a);
    }
    rec.anchorSnippet = snippet;
    rec.anchorFingerprint = snippet.empty() ? std::string() : blade16(snippet);
}

// R3：首帧排版完成后按三级降级恢复位置——指纹命中 → 比例偏移 → 像素偏移。
static void apply_pending_anchor()
{
    if (!g_host.pendingAnchor) return;
    g_host.pendingAnchor = false;
    if (!g_host.book) return;
    const int vh = std::max(1, g_host.canvas ? g_host.canvas->GetClientSize().GetHeight() : 1);
    const float avail = std::max(0.0f, g_host.doc_h - static_cast<float>(vh));
    if (avail <= 1.0f) return;

    float ratio = -1.0f;
    // 一级：片段回搜命中且指纹相符 → 按字符占比重定位。
    if (!g_host.pendingSnippet.empty() && !g_host.chapterPlain.empty()) {
        const auto pos = g_host.chapterPlain.find(g_host.pendingSnippet);
        if (pos != std::string::npos) {
            const std::string fp = blade16(g_host.pendingSnippet);
            if (g_host.pendingFingerprint.empty() || fp == g_host.pendingFingerprint) {
                ratio = static_cast<float>(pos) /
                        static_cast<float>(g_host.chapterPlain.size());
            }
        }
    }
    // 二级：保存的章内比例。
    if (ratio < 0.0f && g_host.pendingRatio >= 0.0f) ratio = g_host.pendingRatio;
    // 三级：旧像素偏移折算比例（兼容老库）。
    if (ratio < 0.0f)
        ratio = avail > 0.0f ? static_cast<float>(g_host.pendingLastOffset) / avail : 0.0f;

    ratio = std::clamp(ratio, 0.0f, 1.0f);
    g_host.scroll_y = ratio * avail;
}

// P0 诊断：首页周期定时器回调边界。捕获逃逸 C++ 异常，把定时器名与 what() 追加到
// settings_dir/sr_timer_exc.log 后原样 rethrow（不吞异常，wx 仍弹原框），用于定位首页
// 空闲弹框的具体定时器；根因修复后可移除本包装或保留为日志守卫。
template <class F>
static void run_timer_guarded(const char* timer_name, F&& fn)
{
    try {
        fn();
    } catch (const std::exception& e) {
        try {
            std::ofstream f(settings_dir() + "sr_timer_exc.log", std::ios::app);
            if (f) f << "timer=" << timer_name << " std::exception: " << e.what() << "\n";
        } catch (...) {}
        throw;
    } catch (...) {
        try {
            std::ofstream f(settings_dir() + "sr_timer_exc.log", std::ios::app);
            if (f) f << "timer=" << timer_name << " non-std exception\n";
        } catch (...) {}
        throw;
    }
}

// R1/R2/R4：记录 tick——只更新内存态（时长累计 + 碎片入队 + 锚点快照），不做 DB I/O；
// 落盘合并进 30s drain 批次，写放大降到约 1/30。
static void on_record_tick()
{
    const int64_t now = nowUs();

    // R4 活跃判定：失焦/最小化进入宽限计时；超 60s 暂停累计阅读时长。
    const bool fg = foreground_active();
    if (fg) {
        g_host.inactiveSinceUs = 0;
    } else if (g_host.inactiveSinceUs == 0) {
        g_host.inactiveSinceUs = now;
    }
    constexpr int64_t kInactiveGraceUs = 60LL * 1'000'000;
    const bool counted = fg ||
        (g_host.inactiveSinceUs > 0 && now - g_host.inactiveSinceUs < kInactiveGraceUs);

    int64_t elapsed = 0;
    if (g_host.lastTickUs > 0) elapsed = now - g_host.lastTickUs;
    g_host.lastTickUs = now;
    if (elapsed > 5'000'000) elapsed = 5'000'000;   // 防挂起/长间隙回拨虚增

    snapshot_save_active();   // 标签位置内存快照（内含记录内存字段更新）

    if (g_recorder && g_recorder->m_book_record.id >= 0 && g_host.book) {
        g_recorder->m_book_record.lastSpineId = g_host.cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.scroll_y);
        update_anchor_record();
        if (counted) {
            const std::string chapter =
                g_host.book->get_chapter_name_by_id(g_host.cur_spine);
            g_recorder->accumulateTick(g_host.cur_spine, chapter, elapsed);
        }
    }
}

// R2：周期 drain——把待写队列 + 当前书记录 + 时间碎片合并落盘。
static void on_flush_tick()
{
    if (g_recorder) g_recorder->flush();
}

// ---- B5 交互助手前向声明（定义见匿名命名空间尾部） ----
static void hide_tooltip();
static void show_tooltip_now();
static void schedule_tooltip(const std::string& text, const wxPoint& pos);
static void hover_anchor_el(const litehtml::element::ptr& el, const wxPoint& pos);
static void hover_image_el(const litehtml::element::ptr& el, const wxPoint& pos);
static void hover_leave();
static void run_find_impl();
static void jump_to_hit_impl();
static void find_next_impl(bool forward);
static void close_find_bar_impl();
static void close_palette_impl();
static void refresh_palette_rows();
static void cancel_fullbook_impl();
static void start_fullbook_impl();
static void finish_fullbook_impl();
static void jump_fullbook_hit_impl(int sel);

// ---- L1-b：文本选区 / 链接锚导航 ----

void render_current_chapter();  // 前向声明：导航通道复用既有排版/刷新链路

static sel::Point doc_point_from_client(const wxMouseEvent& e)
{
    sel::ViewMapping vm{ g_host.zoom, g_host.offset_x_doc, g_host.scroll_y };
    return sel::client_to_doc(static_cast<float>(e.GetX()), static_cast<float>(e.GetY()), vm);
}

static void clear_selection()
{
    g_host.selection.clear();
    g_host.copiedText.clear();
}

// L1-b 补丁：Esc 取消选区——有选区清空并重绘，无选区不动作（事件由调用方决定是否放行）。
static void esc_clear_selection()
{
    if (g_host.selection.empty()) return;
    clear_selection();
    if (g_host.canvas) g_host.canvas->Refresh(false);
}

static std::string basename_of(const std::string& p)
{
    const size_t s = p.find_last_of("/\\");
    return s == std::string::npos ? p : p.substr(s + 1);
}

// 锚点定位：当前文档树按 id / name 命中，滚动到元素 placement 顶部。
static bool scroll_to_fragment(const std::string& fragment)
{
    if (!g_host.doc || fragment.empty()) return false;
    std::shared_ptr<litehtml::element> found;
    std::function<void(const std::shared_ptr<litehtml::element>&)> walk =
        [&](const std::shared_ptr<litehtml::element>& el) {
        if (found || !el) return;
        const char* id = el->get_attr("id");
        const char* nm = el->get_attr("name");
        if ((id && *id && fragment == id) || (nm && *nm && fragment == nm)) { found = el; return; }
        for (const auto& c : el->children()) walk(c);
    };
    walk(g_host.doc->root());
    if (!found) return false;
    const litehtml::position pos = found->get_placement();
    const int vh = g_host.canvas ? std::max(1, g_host.canvas->GetClientSize().GetHeight()) : 1;
    g_host.scroll_y = std::clamp(static_cast<float>(pos.y), 0.0f,
                                 std::max(0.0f, g_host.doc_h - vh));
    return true;
}

// 书内链接解析：相对路径 → spine 命中；跨章切章后挂 pendingFragment，本章锚点直接定位。
static void navigate_link(const std::string& href)
{
    // 首页内部动作 scheme：sr://open[/<enc-path>] / stats / prefs / font。
    // 在书籍内链解析之前拦截，派发既有 ui_portable 命令面，不新增平台件。
    if (href.rfind("sr://", 0) == 0) {
        const std::string rest = href.substr(5);
        if (rest == "stats")       { show_stats_dialog(); return; }
        if (rest == "prefs")       { show_preferences_dialog(); return; }
        if (rest == "font")        { show_font_dialog(); return; }
        if (rest == "open")        { open_file_dialog(); return; }
        if (rest.rfind("open/", 0) == 0) {
            const std::string path = url_decode(rest.substr(5));
            if (!path.empty()) open_book(path);
            return;
        }
        return;
    }

    const sel::LinkTarget t = sel::parse_link(href);
    if (t.kind == sel::LinkKind::None) return;

    if (t.kind == sel::LinkKind::External) {
        // 选型（见报告 §2.2）：默认不在阅读器内拉起外部浏览器 / shell，仅状态栏提示原链。
        set_status_text(std::string(tr_label("ui.link.external").utf8_str()) + "：" + t.raw);
        return;
    }
    if (!g_host.book) return;

    const auto& spine = g_host.book->get_spine();
    int target_spine = -1;
    if (!t.path.empty()) {
        const std::string base = g_host.book->get_current_dir();
        const std::string resolved = g_host.book->resolve_path(base, t.path);
        for (int i = 0; i < static_cast<int>(spine.size()); ++i) {
            if (spine[i].href == resolved ||
                basename_of(spine[i].href) == basename_of(resolved)) {
                target_spine = i;
                break;
            }
        }
    }

    clear_selection();
    g_host.pendingFragment = t.fragment;

    if (target_spine >= 0 && target_spine != g_host.cur_spine) {
        g_host.cur_spine = target_spine;
        g_host.scroll_y = 0.0f;
        render_current_chapter();  // 排版完成后在挂接点应用 pendingFragment
    } else {
        if (!t.fragment.empty()) scroll_to_fragment(t.fragment);
        if (g_host.canvas) g_host.canvas->Refresh(false);
        sync_nav();
    }
}

// CSS cursor → 宿主光标：pointer/hand/move/grab 手型，其余回落箭头。
static void apply_cursor(const std::string& cursor)
{
    if (!g_host.canvas) return;
    std::string c = cursor;
    for (char& ch : c) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const bool hand = (c == "pointer" || c == "hand" || c == "move" ||
                       c == "grab" || c == "grabbing");
    g_host.canvas->SetCursor(wxCursor(hand ? wxCURSOR_HAND : wxCURSOR_ARROW));
}

// 选区叠加绘制：遍历渲染盒与选区矩形求交，逐块 fill_rect（仍在 zoom 变换通道内）。
static litehtml::position absolute_ri_box(const std::shared_ptr<litehtml::render_item>& ri);

static void draw_selection_overlay()
{
    if (!g_host.doc || !g_host.target || !g_host.selection.valid || g_host.selection.empty())
        return;
    auto root = g_host.doc->root_render();
    if (!root) return;
    const theme::ThemeTokens& tk = theme::current();
    // 高亮取主题 selection_bg（五预设各自取值，暗预设已适配夜间）；固定覆盖层透明度，
    // 属 UI 覆盖层口径，不进书内 N2 颜色反转通道。
    const litehtml::web_color col(
        tk.selection_bg.r, tk.selection_bg.g, tk.selection_bg.b, 96);
    // 视口可见文档矩形（与 on_paint clip 同口径）：叠加层只画可视区，避免越界填充。
    const int client_h = g_host.canvas
        ? std::max(1, g_host.canvas->GetClientSize().GetHeight()) : 1;
    const float layout_w = static_cast<float>(
        g_host.container ? g_host.container->layout_width() : client_h);
    sel::Rect viewport{ 0.0f, g_host.scroll_y, layout_w / g_host.zoom,
                        static_cast<float>(client_h) / g_host.zoom };
    const auto clip_view = [&](const sel::Rect& r) -> sel::Rect {
        sel::Rect out;
        const float ix1 = std::max(r.x, viewport.x);
        const float iy1 = std::max(r.y, viewport.y);
        const float ix2 = std::min(r.x + r.w, viewport.x + viewport.w);
        const float iy2 = std::min(r.y + r.h, viewport.y + viewport.h);
        if (ix2 > ix1 && iy2 > iy1) {
            out.x = ix1; out.y = iy1; out.w = ix2 - ix1; out.h = iy2 - iy1; out.valid = true;
        }
        return out;
    };
    // 字形级贴合：遍历渲染树文本节点，按行内文本片段盒填充（不再用块/行级元素整盒遮盖）；
    // 几何与 extract_selection_text 同口径（absolute_ri_box 逐级累加父级 m_pos）。
    std::function<void(const std::shared_ptr<litehtml::render_item>&)> walk =
        [&](const std::shared_ptr<litehtml::render_item>& ri) {
        if (!ri) return;
        auto el = ri->src_el();
        if (el && el->is_text()) {
            const litehtml::position p = absolute_ri_box(ri);
            const sel::Rect rb{
                p.x.value(), p.y.value(), p.width.value(), p.height.value() };
            sel::Rect hit = sel::intersect_box(rb, g_host.selection);
            if (hit.valid) hit = clip_view(hit);
            if (hit.valid) {
                // 与 doc->draw 同口径：版心水平偏移 offset_x_doc + 纵向 -scroll_y。
                // 选区锚定文档坐标，滚动只做平移变换；叠加层不在滚动事件里重算偏差。
                const float cx = hit.x + g_host.offset_x_doc;
                const float cy = hit.y - g_host.scroll_y;
                g_host.target->fill_rect(cx, cy, hit.w, hit.h, col);
            }
        }
        for (const auto& c : ri->children()) walk(c);
    };
    walk(root);
}

static bool is_block_tag(const char* tag)
{
    if (!tag) return false;
    static const char* blocks[] = {
        "p", "div", "li", "ul", "ol", "h1", "h2", "h3", "h4", "h5", "h6",
        "td", "tr", "th", "section", "article", "header", "footer",
        "blockquote", "pre", "table", "br"
    };
    for (const char* b : blocks)
        if (std::strcmp(tag, b) == 0) return true;
    return false;
}

// 渲染树项的绝对文档盒：本层 m_pos 逐级累加父级 m_pos（对齐 get_rendering_boxes 口径）。
static litehtml::position absolute_ri_box(const std::shared_ptr<litehtml::render_item>& ri)
{
    litehtml::position p = ri->calc_placement(0, 0);
    for (auto cur = ri->parent(); cur; cur = cur->parent()) {
        p.x += cur->pos().x;
        p.y += cur->pos().y;
    }
    return p;
}

// 选区文本提取：渲染树序遍历，文本节点盒与选区相交则收录；块级父节点段间补空格。
// 几何取自 render_item 排版盒（el_text 的 element 级聚合盒在文本节点上不可靠）。
static std::string extract_selection_text()
{
    if (!g_host.doc || g_host.selection.empty()) return {};
    auto root = g_host.doc->root_render();
    if (!root) return {};
    std::vector<std::pair<std::string, bool>> segs;
    std::function<void(const std::shared_ptr<litehtml::render_item>&)> walk =
        [&](const std::shared_ptr<litehtml::render_item>& ri) {
        if (!ri) return;
        auto el = ri->src_el();
        if (el && el->is_text()) {
            const litehtml::position p = absolute_ri_box(ri);
            const sel::Rect rb{
                p.x.value(), p.y.value(), p.width.value(), p.height.value()
            };
            if (sel::intersect_box(rb, g_host.selection).valid) {
                std::string text;
                el->get_text(text);
                if (!text.empty()) {
                    bool block = false;
                    if (auto par = el->parent())
                        block = is_block_tag(par->get_tagName());
                    segs.emplace_back(text, block);
                }
            }
        }
        for (const auto& c : ri->children()) walk(c);
    };
    walk(root);
    return sel::join_selected_text(segs);
}

static void copy_selection_impl()
{
    const std::string text = extract_selection_text();
    if (text.empty()) return;
    g_host.copiedText = text;
    if (wxTheClipboard->Open()) {
        wxTheClipboard->SetData(new wxTextDataObject(wxString::FromUTF8(text)));
        wxTheClipboard->Close();
    }
    const wxString msg = wxString::Format(tr_label("ui.link.copied"),
                                          static_cast<int>(text.size()));
    set_status_text(std::string(msg.utf8_str()));
}

// ---- 视口分页：连续流排版不变，按视口高整除出页，翻页=页边界跳转 ----
static bool pg_is_paged() { return g_cfg.page_mode == 1; }
static int pg_viewport_h() {
    return g_host.canvas ? std::max(1, g_host.canvas->GetClientSize().GetHeight()) : 1;
}
static int pg_page_count() {
    const int vh = pg_viewport_h();
    return std::max(1, static_cast<int>(std::ceil(std::max(0.0f, g_host.doc_h) / vh)));
}
static int pg_current_page() {
    const int vh = pg_viewport_h();
    return std::clamp(static_cast<int>(std::floor(g_host.scroll_y / vh)), 0, pg_page_count() - 1);
}
static void pg_goto_page(int n) {
    if (!g_host.canvas) return;
    const int vh = pg_viewport_h();
    n = std::clamp(n, 0, pg_page_count() - 1);
    g_host.scroll_y = std::min(static_cast<float>(n * vh),
                               std::max(0.0f, g_host.doc_h - vh));
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = g_host.cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.scroll_y);
    }
    g_host.canvas->Refresh(false);
    sync_nav();
}

void render_current_chapter() {
    if (!g_host.canvas) return;
    // 验收口径：SR_ZOOM 环境变量在首次渲染前注入初始缩放（只应用一次，不覆盖后续
    // 滚轮缩放），用于无头/截图取证，避免运行期二次重排。
    static bool srZoomApplied = false;
    if (!srZoomApplied) {
        srZoomApplied = true;
        if (const char* z = std::getenv("SR_ZOOM")) {
            const float vz = static_cast<float>(std::atof(z));
            if (vz > 0.1f && vz < 8.0f) g_host.zoom = std::clamp(vz, 0.25f, 4.0f);
        }
    }
    const wxSize sz = g_host.canvas->GetClientSize();
    const int w = std::max(1, sz.GetWidth());
    const int h = std::max(1, sz.GetHeight());

    if (!g_host.metrics) g_host.metrics = render::create_software_metrics();
    if (!g_host.target)  g_host.target = render::create_software_target(w, h);
    if (!g_host.container) {
        g_host.container = std::make_unique<PortableContainer>(g_host.metrics.get(), g_host.target.get(), w, h);
        // L1-b：锚点击 / 光标反馈 sink 接到宿主导航与光标通道。
        g_host.container->set_nav_sinks(
            [](const std::string& url, const litehtml::element::ptr&) { navigate_link(url); },
            [](const std::string& c) { apply_cursor(c); });
        // #39-4：文档悬停预览 sink（锚点摘要 / 图片缩略 / 离开收起）。
        g_host.container->set_hover_sinks(
            [](const litehtml::element::ptr& el) { hover_anchor_el(el, wxGetMousePosition()); },
            [](const litehtml::element::ptr& el) { hover_image_el(el, wxGetMousePosition()); },
            []() { hover_leave(); });
    }
    // 不变量守卫：渲染期度量/目标/容器指针必须有效；失败记日志 + 面包屑后提前回退，不静默解引用。
    if (!obs::guard(g_host.metrics && g_host.target && g_host.container.get(),
                    "render: metrics/target/container invalid")) return;
    {
        const wxSize dpi = g_host.canvas->GetDPI();
        obs::guard(dpi.y > 0, "render: dpi <= 0");
        if (g_host.book) {
            const int n = static_cast<int>(g_host.book->get_spine().size());
            if (!obs::guard(g_host.cur_spine >= 0 && g_host.cur_spine < n,
                            "render: spine index out of range"))
                g_host.cur_spine = std::clamp(g_host.cur_spine, 0, std::max(0, n - 1));
        }
    }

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
    // 目录联动：首页/无书收起目录，有书按开关恢复。
    apply_toc_visibility();
    g_host.chapterPlain = html_to_plain(html);

    // DOM 绑定批：预渲染管线 —— 章节 HTML 先进 quickjs 沙箱执行内嵌脚本，
    // JS 对内存 DOM 的修改序列化回 HTML，再交 litehtml 排版。
    // 开关关闭 / 无脚本 / 脚本出错均原样或部分回写，阅读器继续渲染，不致命。
    if (g_cfg.enableJS && g_host.book) {
        auto sr = srjs::run_chapter_scripts(html, true);
        html = std::move(sr.html);
    }

    // Math 批：自有子集栅格化兜底——<math> 段经中性层排版，Skia 离屏绘成内联 PNG <img>。
    // math_render="live" 为遗留占位（KaTeX 实时路径未通，见 katex-integration §12.2）；
    // 默认 static 走栅格位图。超子集 / 光栅失败回退可读纯文本，不伪造图形。
    if (g_cfg.math_render != "live" && g_host.book) {
        const auto tok = theme::current();
        const auto& tc = tok.text_primary;
        const uint32_t fg = (uint32_t(tc.a) << 24) | (uint32_t(tc.r) << 16) |
                            (uint32_t(tc.g) << 8) | uint32_t(tc.b);
        auto rw = srmath::rewrite_math(html, [fg](const srmath::MathLayout& l, std::string& uri) {
            return srmath::raster_layout_png(l, fg, uri);
        });
        html = std::move(rw.html);
    }

    // A5-7：内联 <svg>…</svg> 经 lunasvg 栅格为内联 PNG <img>；后端不可用 / 渲染失败
    // 保留原始内联标记降级（litehtml 不识别则不绘制，不伪造图形）。
    if (g_host.book) {
        auto sw = srmath::rewrite_svg(html, [](const std::string& svg, std::string& uri) {
            return srmath::raster_svg_png(svg, uri);
        });
        html = std::move(sw.html);
    }

    // A5-5：video/audio/iframe 无后端播放器/浏览器，整体降级为可读占位 span，不留空白块。
    if (g_host.book) {
        html = std::move(srhtml::replace_media_placeholders(html).html);
    }

    // N2：无书时为宿主合成页（主页/错误页），颜色已按 Theme token 适配，关闭文档重映射。
    if (g_host.container) g_host.container->set_host_page(g_host.book == nullptr);

    // B8：用户选定正文字体族（g_cfg.font_name，TOML [typography] font_name 持久化）。
    // 非覆盖态：body 规则带 font-family（书内 CSS 显式指定族名处仍以书内为准）；
    // 覆盖态（body_font_family_override）：追加 legacy 同口径 !important 强制规则。
    std::string user_css =
        "body{font-size:" + std::to_string(g_cfg.font_size) + "px;line-height:" +
        std::to_string(g_cfg.line_height) + ";margin:16px;";
    if (!g_cfg.font_name.empty()) {
        user_css += "font-family:\"" + css_escape(g_cfg.font_name) + "\",serif;";
    }
    user_css += "}";
    if (g_cfg.body_font_family_override && !g_cfg.font_name.empty()) {
        user_css += "body,p,li,div,span{font-family:'" + css_escape(g_cfg.font_name) +
                    "' !important;}";
    }
    // v2/D7：段间距 / 首行缩进 / 两端对齐 / 字号覆盖（复用既有 user_css 注入链路）。
    if (g_cfg.body_font_override) {
        user_css += "body,p,li,div,span{font-size:" + std::to_string(g_cfg.font_size) +
                    "px !important;}";
    }
    if (g_cfg.paragraph_spacing_px > 0) {
        user_css += "p{margin-top:" + std::to_string(g_cfg.paragraph_spacing_px) + "px;}";
    }
    if (g_cfg.first_line_indent_em > 0) {
        user_css += "p{text-indent:" + std::to_string(g_cfg.first_line_indent_em) + "em;}";
    }
    if (g_cfg.text_align_justify) {
        user_css += "body,p,li,div{text-align:justify;}";
    }
    // 无书伪书页（主页/错误页）：版心取满宽，卡片在 HTML 内 max-width 居中；
    // 不走正文 600 列宽与版心偏移，避免 body 背景只覆盖左侧窄列、右侧露出底色带。
    // 版心宽：跟随窗口=可用宽（resize 后随动重排）；固定宽度=document_width，窗口内居中。
    const int layout_w = g_host.book
        ? (g_cfg.width_mode == 0
               ? std::max(200, w)
               : std::max(200, std::min(w, g_cfg.document_width)))
        : std::max(200, w);

    // 版心居中：容器 viewport/media_features 与排版同口径报 layout_w；版心在逻辑画布中
    // 水平居中，窄窗（可用宽 ≤ 版心宽）时偏移回退为 0。
    g_host.container->set_layout_w(layout_w);
    const float avail_w = static_cast<float>(w) / g_host.zoom;
    g_host.offset_x_doc = avail_w > static_cast<float>(layout_w)
                              ? (avail_w - layout_w) * 0.5f : 0.0f;

    // P2 排版缓存：同一书/同一章/同一 HTML 且排版参数（字号/行距/版宽/布局宽）未变时，
    // 复用已建文档，跳过 createFromString + render。失效条件任一变化即重建：
    // 换书、换章、HTML 变化、字号/行距/版宽调整、窗口宽度改变布局宽。
    const bool cache_hit =
        g_host.doc &&
        g_host.cacheBook == g_host.book.get() &&
        g_host.cacheSpine == g_host.cur_spine &&
        g_host.cacheHtml == html &&
        g_host.cacheFontSize == g_cfg.font_size &&
        g_host.cacheLineHeight == g_cfg.line_height &&
        g_host.cacheDocWidth == g_cfg.document_width &&
        g_host.cacheLayoutW == layout_w &&
        g_host.cacheWidthMode == g_cfg.width_mode &&
        g_host.cacheFontFamily == g_cfg.font_name &&
        g_host.cacheFamilyOverride == g_cfg.body_font_family_override &&
        g_host.cacheParaSpacing == g_cfg.paragraph_spacing_px &&
        g_host.cacheIndentEm == g_cfg.first_line_indent_em &&
        g_host.cacheJustify == g_cfg.text_align_justify &&
        g_host.cacheSizeOverride == g_cfg.body_font_override;

    if (!cache_hit) {
        g_host.doc = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 },
            g_host.container.get(), litehtml::master_css, user_css);
        if (g_host.doc) {
            // CSS 解析期 @font-face 钩子已把包内字体归入 pending；排版前同步进后端度量。
            g_host.container->sync_private_fonts();
            g_host.doc->render(static_cast<litehtml::pixel_t>(layout_w));
            obs::crumb("render", "spine=" + std::to_string(g_host.cur_spine) +
                                 " w=" + std::to_string(layout_w));
        }
        g_host.cacheBook = g_host.book.get();
        g_host.cacheSpine = g_host.cur_spine;
        g_host.cacheHtml = html;
        g_host.cacheFontSize = g_cfg.font_size;
        g_host.cacheLineHeight = g_cfg.line_height;
        g_host.cacheDocWidth = g_cfg.document_width;
        g_host.cacheLayoutW = layout_w;
        g_host.cacheWidthMode = g_cfg.width_mode;
        g_host.cacheFontFamily = g_cfg.font_name;
        g_host.cacheFamilyOverride = g_cfg.body_font_family_override;
        g_host.cacheParaSpacing = g_cfg.paragraph_spacing_px;
        g_host.cacheIndentEm = g_cfg.first_line_indent_em;
        g_host.cacheJustify = g_cfg.text_align_justify;
        g_host.cacheSizeOverride = g_cfg.body_font_override;
        // L1-b：文档重建（换书/换章/重排参数变化）后旧选区坐标失效，清空避免错位残留。
        clear_selection();
    }

    if (g_host.doc) {
        g_host.doc_h = static_cast<float>(g_host.doc->height());
    } else {
        g_host.doc_h = 0.0f;
    }
    // R3：首帧排版完成后按指纹 → 比例 → 像素三级降级恢复阅读位置。
    apply_pending_anchor();
    // A1-1：跨章命中跳转——排版完成后按章内偏移比例定位（显式命中让位锚点恢复之后）。
    if (g_host.pendingHit) {
        g_host.pendingHit = false;
        const size_t total = std::max<size_t>(1, g_host.chapterPlain.size());
        const size_t off = std::min(g_host.pendingHitOffset, total - 1);
        const float ratio = static_cast<float>(off) / static_cast<float>(total);
        const int vh = g_host.canvas
            ? std::max(1, g_host.canvas->GetClientSize().GetHeight()) : 1;
        g_host.scroll_y = std::clamp(ratio * g_host.doc_h, 0.0f,
            std::max(0.0f, g_host.doc_h - vh));
    }
    // L1-b：跨章锚点跳转——排版完成后定位到 #id / #name 元素顶部。
    if (!g_host.pendingFragment.empty()) {
        const std::string frag = g_host.pendingFragment;
        g_host.pendingFragment.clear();
        scroll_to_fragment(frag);
    }
    // 分页模式：排版/恢复阅读位置后，纵向定位对齐到最近页边界。
    if (pg_is_paged()) {
        const int vh = pg_viewport_h();
        const int pg = std::clamp(static_cast<int>(std::floor(g_host.scroll_y / vh)),
                                  0, pg_page_count() - 1);
        g_host.scroll_y = std::min(static_cast<float>(pg * vh),
                                   std::max(0.0f, g_host.doc_h - vh));
    }
    g_host.scroll_y = std::clamp(g_host.scroll_y, 0.0f, std::max(0.0f, g_host.doc_h - h));
    g_host.canvas->Refresh(false);
    sync_nav();
}

void on_paint(wxPaintEvent&) {
    if (!g_host.canvas) return;
    wxPaintDC dc(g_host.canvas);
    const wxSize sz = g_host.canvas->GetClientSize();
    const int w = std::max(1, sz.GetWidth());    // 逻辑 DIP
    const int h = std::max(1, sz.GetHeight());

    // DPI 物理分辨率：缓冲尺寸 = 逻辑 ClientSize × 内容缩放比取整；文字在物理分辨率
    // 下矢量栅格化，避免低分辨率栅格再被显示缩放拉伸糊化。
    const float dsf = static_cast<float>(g_host.canvas->GetContentScaleFactor());
    const int w_phys = std::max(1, static_cast<int>(std::round(static_cast<float>(w) * dsf)));
    const int h_phys = std::max(1, static_cast<int>(std::round(static_cast<float>(h) * dsf)));

    if (!g_host.target || !g_host.doc) return;
    g_host.target->begin(w_phys, h_phys);
    const auto& tok = theme::current();
    g_host.target->clear_background({
        static_cast<std::uint8_t>(tok.content_bg.r * 255.0f),
        static_cast<std::uint8_t>(tok.content_bg.g * 255.0f),
        static_cast<std::uint8_t>(tok.content_bg.b * 255.0f),
        255
    });
    // 先下发光栅（DPI）缩放，再下发 zoom 变换；后端矩阵为两者相乘。
    g_host.target->set_raster_scale(dsf, dsf);

    // N3：背景图层——处在文档内容层之下。变换只乘光栅缩放（不随 zoom/滚动平移），
    // 文档内容随后在 zoom 变换下绘制。夜间模式：重映射只作用文档内容色，背景图
    // 不反相，仅额外叠加压暗系数（见下方 dim 计算）。
    g_host.target->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    ensure_bg_image();
    if (!g_host.bgCacheRgba.empty()) {
        const int iw = g_host.bgCacheW;
        const int ih = g_host.bgCacheH;
        const std::size_t stride = static_cast<std::size_t>(iw) * 4;
        const float vw = static_cast<float>(w);
        const float vh = static_cast<float>(h);
        const int mode = std::clamp(g_cfg.bg_image_mode, 0, 2);

        if (mode == 0) {
            // 平铺：复用 B-1 repeat 通道（合成 layer：border/clip = 视口，
            // origin_box = 图块原始尺寸；repeat 双轴平铺）。
            litehtml::background_layer layer;
            layer.border_box = { 0, 0, vw, vh };
            layer.clip_box   = { 0, 0, vw, vh };
            layer.origin_box = { 0, 0, static_cast<float>(iw), static_cast<float>(ih) };
            layer.repeat = litehtml::background_repeat_repeat;
            g_host.target->draw_image(layer, "sr-bg-image",
                g_host.bgCacheRgba.data(), stride, iw, ih);
        } else if (mode == 1) {
            // 拉伸：整幅填满视口（消费侧预缩放到视口尺寸，再走 draw_image_rgba 通道）。
            const int dw = std::max(1, static_cast<int>(vw));
            const int dh = std::max(1, static_cast<int>(vh));
            ensure_bg_scaled(dw, dh);
            g_host.target->draw_image_rgba(0.0f, 0.0f, vw, vh,
                g_host.bgScaleRgba.data(), static_cast<std::size_t>(dw) * 4);
        } else {
            // 居中：原始尺寸居中；图大于视口时退化拉伸，避免越出可视域。
            const float dw = static_cast<float>(iw);
            const float dh = static_cast<float>(ih);
            if (dw > vw || dh > vh) {
                g_host.target->draw_image_rgba(0.0f, 0.0f, vw, vh,
                    g_host.bgCacheRgba.data(), stride);
            } else {
                g_host.target->draw_image_rgba((vw - dw) * 0.5f, (vh - dh) * 0.5f,
                    dw, dh, g_host.bgCacheRgba.data(), stride);
            }
        }

        // 压暗遮罩：基础 dim（用户设定）+ 夜间叠加 0.25，钳到 0..1；黑色半透明覆盖。
        float dim = std::clamp(g_cfg.bg_image_dim, 0.0f, 1.0f);
        if (night_remap_on()) dim = std::clamp(dim + 0.25f, 0.0f, 1.0f);
        const std::uint8_t dimA = static_cast<std::uint8_t>(dim * 255.0f + 0.5f);
        g_host.target->fill_rect(0.0f, 0.0f, vw, vh, { 0, 0, 0, dimA });
    }

    // 文档层：zoom 变换下发后再绘制正文。
    g_host.target->set_transform_scale(g_host.zoom, g_host.zoom, 0.0f, 0.0f);

    // 版心居中：clip 用文档坐标（x0=0），水平偏移走 draw 的 x 槽（元素 pos.x += x）；
    // 与纵向 scroll_y 同口径——clip 不随偏移平移，避免正文 doc 坐标 x=0 被裁剪。
    const int layout_w = g_host.container ? g_host.container->layout_width() : w;
    litehtml::position clip{
        0.0f, 0.0f,
        static_cast<float>(layout_w) / g_host.zoom,
        static_cast<float>(h) / g_host.zoom
    };
    // draw(hdc, x, y, clip)：hdc 槽未用；x=版心偏移，y=-scroll_y。
    g_host.doc->draw(0, g_host.offset_x_doc, -g_host.scroll_y, &clip);
    // L1-b：选区高亮叠加层（文档内容之上、离屏缓冲结束之前；同 zoom 变换通道）。
    draw_selection_overlay();
    g_host.target->end();

    const auto& rgba = g_host.target->rgba();
    if (rgba.size() < static_cast<std::size_t>(w_phys) * h_phys * 4) return;

    // P2：离屏位图缓冲跨帧复用——仅在物理尺寸变化时重建，避免每帧分配堆内存。
    if (!g_host.paintImage.Ok() || g_host.paintW != w_phys || g_host.paintH != h_phys) {
        g_host.paintImage.Create(w_phys, h_phys);
        g_host.paintW = w_phys;
        g_host.paintH = h_phys;
    }
    unsigned char* dst = g_host.paintImage.GetData();
    for (int i = 0; i < w_phys * h_phys; ++i) {
        dst[i * 3 + 0] = rgba[i * 4 + 0];
        dst[i * 3 + 1] = rgba[i * 4 + 1];
        dst[i * 3 + 2] = rgba[i * 4 + 2];
    }
    // 落屏 1:1 校验：位图物理像素与 DC 物理分辨率一致时按原像素贴回（false 不拉伸）。
    // 本 wx 版本 wxDC 未提供 SetDeviceScaleFactor；DC 的内容缩放比由窗口在 DPI 感知
    // 模式下内部维护，物理缓冲与物理位图按原像素透传，不再叠加用户缩放校正，避免
    // 双重缩放。
    (void)dsf;
    dc.DrawBitmap(wxBitmap(g_host.paintImage), 0, 0, false);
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
        cancel_fullbook_impl();  // A1-1：开书失败终止在扫的全书扫描
        g_host.book.reset();
        g_host.homeActive = false;
        if (g_recorder) g_recorder->flushAsync();
        render_current_chapter();
        set_status_text(g_host.lastError);
    };

    // B5：标签实例 API 契约面 → Linux 快照式标签存储（路径 + 位置 + 已载标记）。
    c.tabs_rebuild = [](const std::vector<std::string>& paths) {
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
                wxFileName(wxString::FromUTF8(p)).GetFullName(), false);
        }
        g_host.activeTab = paths.empty() ? -1 : 0;
        if (!paths.empty()) open_book(paths.front());
    };
    c.tabs_add_instance = [](const std::string& p) -> int {
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == p) return static_cast<int>(i);
        if (static_cast<int>(g_host.tabPaths.size()) >= 8) return -1;
        g_host.tabPaths.push_back(p);
        g_host.tabScroll.push_back(0.0f);
        g_host.tabSpine.push_back(0);
        g_host.tabLoaded.push_back(false);
        if (g_host.tabs) g_host.tabs->AddPage(new wxPanel(g_host.tabs),
            wxFileName(wxString::FromUTF8(p)).GetFullName(), false);
        return static_cast<int>(g_host.tabPaths.size()) - 1;
    };
    c.tabs_switch = [](int idx) -> bool {
        if (idx < 0 || idx >= static_cast<int>(g_host.tabPaths.size())) return false;
        try {
            snapshot_save_active();
            if (g_recorder) g_recorder->flushAsync();
            if (!open_book(g_host.tabPaths[idx])) return false;
            g_host.tabLoaded[idx] = true;
            g_host.activeTab = idx;
            return true;
        } catch (const std::exception&) {
            // 切换链路逃逸异常在此收敛，不再冒泡到 wx 主循环弹模态异常框
            // （旧版该模态泵会重入开书/排版，叠加成栈溢出）。
            return false;
        } catch (...) {
            return false;
        }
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
    c.tabs_find_path = [](const std::string& p) -> int {
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == p) return static_cast<int>(i);
        return -1;
    };
    c.tabs_last_switch_us = [] { return 0; };   // 快照存储无实例切换计时

    c.destroy_host = [] {
        // B7：退出前先停全部定时器，避免销毁后仍有 timer 事件回调触达已析构控件。
        if (g_host.relayoutTimer) g_host.relayoutTimer->Stop();
        if (g_host.recordTimer)    g_host.recordTimer->Stop();
        if (g_host.flushTimer)      g_host.flushTimer->Stop();
        if (g_host.hookTimer)      g_host.hookTimer->Stop();
        if (g_host.fbsTimer)      g_host.fbsTimer->Stop();
        if (g_host.findFocusTimer)   g_host.findFocusTimer->Stop();
        if (g_host.paletteFocusTimer) g_host.paletteFocusTimer->Stop();
        cancel_fullbook_impl();
        // R2：退出前同步 drain 待写队列 + 当前书记录/碎片，避免崩溃/退出丢进度。
        if (g_recorder) g_recorder->flush();
        hide_tooltip();
        g_host.lastHoverEl.reset();
        g_host.book.reset();
        g_host.doc.reset();
        g_host.container.reset();
        g_host.target.reset();
        g_host.metrics.reset();
        // P2 排版缓存随宿主销毁一并失效
        g_host.cacheBook = nullptr;
        g_host.cacheSpine = -1;
        g_host.cacheHtml.clear();
        g_host.cacheFontSize = -1;
        g_host.cacheLineHeight = -1.0f;
        g_host.cacheDocWidth = -1;
        g_host.cacheLayoutW = -1;
        g_host.cacheFontFamily.clear();
        g_host.cacheFamilyOverride = false;
        g_host.scroll_y = 0.0f;
        g_host.cur_spine = 0;
        g_host.zoom = 1.0f;
        g_host.homeActive = false;
        g_host.lastError.clear();
        g_host.pendingAnchor = false;
        g_host.lastTickUs = 0;
        g_host.inactiveSinceUs = 0;
        if (g_host.findBar) g_host.findBar->Hide();
    };
    host::set_contract(std::move(c));
}

// ================= B5：tooltip 弹层（#11） =================

static std::string tip_normalize_ws(const std::string& in)
{
    std::string out;
    out.reserve(in.size());
    bool lastSpace = true;
    for (char c : in) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!lastSpace) { out.push_back(' '); lastSpace = true; }
        } else { out.push_back(c); lastSpace = false; }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

static void hide_tooltip()
{
    if (g_host.tooltip && g_host.tooltip->IsShown()) g_host.tooltip->Hide();
    if (g_host.tooltipTimer) g_host.tooltipTimer->Stop();
}

static void show_tooltip_now()
{
    if (!g_host.tooltip) return;
    if (g_host.tooltipIsImage) {
        if (!g_host.tooltipImage.IsOk()) return;
        g_host.tooltipLabel->Hide();
        if (g_host.tooltipBitmap) {
            g_host.tooltipBitmap->Show();
            g_host.tooltipBitmap->SetBitmap(wxBitmap(g_host.tooltipImage));
        }
    } else {
        if (g_host.tooltipPending.empty()) return;
        if (g_host.tooltipBitmap) g_host.tooltipBitmap->Hide();
        g_host.tooltipLabel->Show();
        g_host.tooltipLabel->SetLabel(wxString::FromUTF8(g_host.tooltipPending.c_str()));
    }
    g_host.tooltip->Fit();
    g_host.tooltip->SetPosition(g_host.tooltipPos + wxPoint(12, 16));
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

// #39-4：文本锚点悬停 → 内部锚点取目标段落摘要，否则取链接文字 / href；延迟浮层。
static void hover_anchor_el(const litehtml::element::ptr& el, const wxPoint& pos)
{
    if (!g_cfg.enableHoverPreview || !el) return;
    const char* hrefC = el->get_attr("href");
    const std::string href = hrefC ? hrefC : std::string();
    std::string linkText;
    el->get_text(linkText);
    linkText = tip_normalize_ws(linkText);

    std::string preview;
    const size_t h = href.find('#');
    if (h != std::string::npos && g_host.doc) {
        const std::string id = href.substr(h + 1);
        if (!id.empty()) {
            if (auto target = g_host.doc->root()->select_one(("#" + id).c_str())) {
                std::string t;
                target->get_text(t);
                preview = tip_normalize_ws(t);
            }
        }
    }
    if (preview.empty()) preview = !linkText.empty() ? linkText : href;
    if (preview.size() > 120) { preview.resize(120); preview += "…"; }
    if (preview.empty()) return;

    g_host.tooltipIsImage = false;
    g_host.tooltipImage = wxImage();
    schedule_tooltip(preview, pos);
}

// #39-4：图片悬停 → 章节已解码位图缩略浮层（160px 上限），不新增解码 / 不阻塞主渲染。
static void hover_image_el(const litehtml::element::ptr& el, const wxPoint& pos)
{
    if (!g_cfg.enableHoverPreview || !el || !g_host.container) return;
    const char* srcC = el->get_attr("src");
    if (!srcC || !*srcC) return;
    const std::string src = srcC;
    const std::string key = g_host.container->current_base_url() + "|" + src;
    const auto& imgs = g_host.container->images();
    auto it = imgs.find(key);
    if (it == imgs.end()) {
        for (const auto& kv : imgs) {
            const size_t bar = kv.first.rfind('|');
            if (bar != std::string::npos && kv.first.substr(bar + 1) == src) { it = imgs.find(kv.first); break; }
        }
    }
    if (it == imgs.end()) return;
    const auto& im = it->second;
    if (im.w <= 0 || im.h <= 0 || im.rgba.empty()) return;

    wxImage img(im.w, im.h);
    bool hasAlpha = false;
    for (int y = 0; y < im.h; ++y) {
        for (int x = 0; x < im.w; ++x) {
            const size_t i = static_cast<size_t>(y * im.w + x) * 4;
            img.SetRGB(x, y, im.rgba[i], im.rgba[i + 1], im.rgba[i + 2]);
            if (im.rgba[i + 3] != 255) hasAlpha = true;
        }
    }
    if (hasAlpha) {
        img.InitAlpha();
        for (int y = 0; y < im.h; ++y)
            for (int x = 0; x < im.w; ++x) {
                const size_t i = static_cast<size_t>(y * im.w + x) * 4;
                img.SetAlpha(x, y, im.rgba[i + 3]);
            }
    }
    const int maxSide = 160;
    float z = std::min(static_cast<float>(maxSide) / im.w, static_cast<float>(maxSide) / im.h);
    if (z > 1.0f) z = 1.0f;
    const int sw = std::max(1, static_cast<int>(im.w * z));
    const int sh = std::max(1, static_cast<int>(im.h * z));
    g_host.tooltipImage = img.Scale(sw, sh, wxIMAGE_QUALITY_HIGH);
    g_host.tooltipIsImage = true;
    g_host.tooltipPending.clear();
    schedule_tooltip("", pos);
}

static void hover_leave() { hide_tooltip(); }

// 渲染盒树命中：内联 <a>/<img> 的元素级矩形为 0，必须走 render_item 排版盒；
// 命中盒后沿元素链向上归位到链接 / 图片。
static litehtml::element::ptr ri_find_target(const std::shared_ptr<litehtml::render_item>& ri,
                                              int x, int y)
{
    if (!ri) return nullptr;
    for (const auto& c : ri->children()) {
        if (auto hit = ri_find_target(c, x, y)) return hit;
    }
    const litehtml::position bp = absolute_ri_box(ri);
    if (x >= (int)bp.left() && x < (int)bp.right() &&
        y >= (int)bp.top() && y < (int)bp.bottom()) {
        for (auto el = ri->src_el(); el; el = el->parent()) {
            const char* t = el->get_tagName();
            if (t && (std::strcmp(t, "a") == 0 || std::strcmp(t, "img") == 0)) return el;
        }
    }
    return nullptr;
}

// 降级：内联元素排版盒为 0 时，在 litehtml 命中元素子树内取首个 <a>/<img>。
static litehtml::element::ptr descendant_anchor(litehtml::element::ptr el)
{
    if (!el) return nullptr;
    const char* t = el->get_tagName();
    if (t && (std::strcmp(t, "a") == 0 || std::strcmp(t, "img") == 0)) return el;
    for (const auto& c : el->children()) {
        if (auto hit = descendant_anchor(c)) return hit;
    }
    return nullptr;
}

// ================= B5：查找条（#2 章节内命中） =================

static void refresh_find_state();

static void run_find_impl()
{
    if (!g_host.findText || !g_host.findHits) return;
    if (g_host.fbsModeFull) { start_fullbook_impl(); return; }
    const std::string q = to_lower(std::string(g_host.findText->GetValue().utf8_str()));
    g_host.hitOffsets.clear();
    g_host.findHits->Clear();
    g_host.findSel = -1;
    if (q.empty()) return;

    std::string chap;
    if (g_host.book) chap = g_host.book->get_chapter_name_by_id(g_host.cur_spine);
    if (chap.empty()) chap = "Chapter " + std::to_string(g_host.cur_spine + 1);

    const std::string plain = g_host.chapterPlain;
    const std::string hay = to_lower(plain);
    std::vector<FindHit> hits;
    std::vector<size_t> offsets;
    size_t pos = 0;
    while ((pos = hay.find(q, pos)) != std::string::npos) {
        offsets.push_back(pos);
        const size_t begin = pos >= 12 ? pos - 12 : 0;
        const size_t ctxLen = std::min(q.size() + 24, plain.size() - begin);
        FindHit h;
        h.chapter = chap;
        h.context = plain.substr(begin, ctxLen);
        h.hit_off = pos - begin;
        const size_t offC = std::min(h.hit_off, h.context.size());
        h.hit_len = std::min(q.size(), h.context.size() - offC);
        hits.push_back(std::move(h));
        pos += q.size();
    }
    g_host.hitOffsets = std::move(offsets);
    g_host.findHits->SetHits(std::move(hits), g_host.hitOffsets);
    if (!g_host.hitOffsets.empty()) {
        g_host.findSel = 0;
        g_host.findHits->SetSelection(0);
        jump_to_hit_impl();
    }
    refresh_find_state();
}

// v2：查找计数标签 + 上一条/下一条可用态随命中数刷新。
static void refresh_find_state()
{
    if (!g_host.findHits) return;
    const int n = static_cast<int>(g_host.hitOffsets.size());
    if (g_host.findCount) {
        if (n > 0) {
            const wxString fmt = wxString::FromUTF8(std::string(lang::tr("ui.find.count")).c_str());
            g_host.findCount->SetLabel(wxString::Format(fmt, g_host.findSel + 1, n));
        } else {
            g_host.findCount->SetLabel(wxEmptyString);
        }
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
    refresh_find_state();
}

// ---- A1-1：全书搜索（跨章分片扫描；定时器驱动，取消位章边界检查） ----

static void refresh_fullbook_progress()
{
    if (!g_host.fbs || !g_host.fbsProgress) return;
    if (g_host.fbs->done()) {
        if (g_host.fbs->hit_count() == 0) {
            g_host.fbsProgress->SetLabel(wxString::FromUTF8(
                std::string(lang::tr("ui.find.full_none")).c_str()));
        } else {
            const wxString fmt = wxString::FromUTF8(
                std::string(lang::tr("ui.find.done_full")).c_str());
            g_host.fbsProgress->SetLabel(wxString::Format(fmt,
                g_host.fbs->hit_chapters(), static_cast<int>(g_host.fbs->hit_count())));
        }
    } else {
        const wxString fmt = wxString::FromUTF8(
            std::string(lang::tr("ui.find.scanning")).c_str());
        g_host.fbsProgress->SetLabel(wxString::Format(fmt,
            g_host.fbs->scanned(), g_host.fbs->total(),
            static_cast<int>(g_host.fbs->hit_count())));
    }
}

static void finish_fullbook_impl()
{
    if (g_host.fbsTimer) g_host.fbsTimer->Stop();
    if (!g_host.fbs) return;
    g_host.fbsHits = g_host.fbs->hits();
    std::vector<FindHit> rows;
    rows.reserve(g_host.fbsHits.size());
    for (const auto& h : g_host.fbsHits) {
        FindHit fh;
        fh.chapter = h.chapter;
        fh.context = h.context;
        fh.hit_off = h.hit_off;
        fh.hit_len = h.hit_len;
        fh.spine = h.spine;
        fh.chapter_offset = h.chapter_offset;
        rows.push_back(std::move(fh));
    }
    if (g_host.findHits) g_host.findHits->SetHits(std::move(rows), {});
    refresh_fullbook_progress();
    if (g_host.fbsCancel) g_host.fbsCancel->Hide();
    // 测试钩子：自动选中首条命中并走跳转定位通道（采帧验证跨章跳转）。
    if (g_host.fbsAutoJump && !g_host.fbsHits.empty()) {
        g_host.fbsAutoJump = false;
        g_host.findHits->SetSelection(0);
        jump_fullbook_hit_impl(0);
    }
}

static void on_fbs_timer()
{
    if (!g_host.fbs) return;
    const bool more = g_host.fbs->step(12);
    refresh_fullbook_progress();
    if (!more) finish_fullbook_impl();
}

static void cancel_fullbook_impl()
{
    if (g_host.fbsTimer) g_host.fbsTimer->Stop();
    if (g_host.fbs) g_host.fbs->cancel();
    g_host.fbs.reset();
    g_host.fbsSource.reset();
    g_host.fbsHits.clear();
    if (g_host.findHits) g_host.findHits->Clear();
    if (g_host.fbsProgress) g_host.fbsProgress->SetLabel(wxEmptyString);
    if (g_host.fbsCancel) g_host.fbsCancel->Hide();
    g_host.pendingHit = false;
}

static void start_fullbook_impl()
{
    if (!g_host.findText) return;
    cancel_fullbook_impl();
    if (!g_host.book) { refresh_find_state(); return; }

    const std::string q = std::string(g_host.findText->GetValue().utf8_str());
    if (q.empty()) { refresh_find_state(); return; }

    g_host.fbsSource = std::make_unique<BookChapterSource>(g_host.book.get());
    g_host.fbs = std::make_unique<fbs::Searcher>(*g_host.fbsSource);
    g_host.fbs->start(q);

    if (!g_host.fbsTimer) {
        g_host.fbsTimer = new wxTimer(g_host.findBar ? g_host.findBar : g_host.canvas);
        if (g_host.findBar)
            g_host.findBar->Bind(wxEVT_TIMER, [](wxTimerEvent&) { on_fbs_timer(); },
                                 g_host.fbsTimer->GetId());
    }
    if (g_host.fbsCancel) g_host.fbsCancel->Show();
    refresh_fullbook_progress();
    // 空查询 / 无章节即完成：直接收尾；否则定时器分片推进。
    if (g_host.fbs->done()) finish_fullbook_impl();
    else g_host.fbsTimer->Start(30);
}

static void jump_fullbook_hit_impl(int sel)
{
    if (sel < 0 || sel >= static_cast<int>(g_host.fbsHits.size())) return;
    const fbs::Hit& h = g_host.fbsHits[sel];
    if (h.spine < 0) return;
    if (g_host.cur_spine != h.spine) {
        // 跨章跳转：切章后由 render_current_chapter 按 pendingHit 偏移定位。
        g_host.cur_spine = h.spine;
        g_host.scroll_y = 0.0f;
        g_host.pendingHit = true;
        g_host.pendingHitOffset = h.chapter_offset;
        render_current_chapter();
    } else {
        g_host.pendingHit = false;
        const size_t total = std::max<size_t>(1, g_host.chapterPlain.size());
        const size_t off = std::min(h.chapter_offset, total - 1);
        const float ratio = static_cast<float>(off) / static_cast<float>(total);
        const int vh = g_host.canvas
            ? std::max(1, g_host.canvas->GetClientSize().GetHeight()) : 1;
        g_host.scroll_y = std::clamp(ratio * g_host.doc_h, 0.0f,
            std::max(0.0f, g_host.doc_h - vh));
        if (g_host.canvas) g_host.canvas->Refresh(false);
    }
}

// v2：查找浮层焦点是否仍在浮层内（输入框 / 命中列表均算驻留）。
static bool focus_inside_find()
{
    wxWindow* w = wxWindow::FindFocus();
    while (w) {
        if (w == g_host.findBar) return true;
        w = w->GetParent();
    }
    return false;
}

// v2：浮层锚定阅读区（canvasWrap）右上角，留 12px 边距；不进主 sizer，不挤占正文布局。
static void position_find_float()
{
    if (!g_host.findBar || !g_host.canvasWrap) return;
    const wxSize wrap = g_host.canvasWrap->GetClientSize();
    const int margin = 12;
    // A4-8：窄窗下浮层宽度随可用宽度收缩（下限 180），不再按固定 320 外溢被裁切。
    const int w = std::min(320, std::max(180, wrap.x - 2 * margin));
    g_host.findBar->SetSize(wxSize(w, g_host.findBar->GetBestSize().GetHeight()));
    const int x = std::max(0, wrap.x - w - margin);
    g_host.findBar->Move(wxPoint(x, margin));
    g_host.findBar->Raise();  // 游离于 sizer 之外，确保浮层压在画布/滚动条之上
}

static void close_find_bar_impl()
{
    cancel_fullbook_impl();  // A1-1：收起浮层即终止在扫的全书扫描，不留后台回调
    if (g_host.findFocusTimer) g_host.findFocusTimer->Stop();
    if (g_host.findBar) g_host.findBar->Hide();
    if (g_host.canvas) g_host.canvas->SetFocus();
}

// ---- A1-2：命令面板浮层 ----

// 焦点是否仍在命令面板浮层内（输入框 / 结果列表均算驻留）。
static bool focus_inside_palette()
{
    wxWindow* w = wxWindow::FindFocus();
    while (w) {
        if (w == g_host.palettePanel) return true;
        w = w->GetParent();
    }
    return false;
}

// 浮层锚定阅读区（canvasWrap）顶部居中，留 12px 边距；不进主 sizer，不挤占正文布局。
static void position_palette_float()
{
    if (!g_host.palettePanel || !g_host.canvasWrap) return;
    const wxSize wrap = g_host.canvasWrap->GetClientSize();
    const int margin = 12;
    const int w = std::min(520, std::max(280, wrap.x - 2 * margin));
    g_host.palettePanel->SetSize(wxSize(w, g_host.palettePanel->GetBestSize().GetHeight()));
    const int x = std::max(0, (wrap.x - w) / 2);
    g_host.palettePanel->Move(wxPoint(x, margin));
    g_host.palettePanel->Raise();  // 游离于 sizer 之外，确保浮层压在画布/滚动条之上
}

// 按输入刷新结果列表：中性目录 ASCII 子串命中 ∪ 当前语言显示名子串命中（保持目录原序）。
static void refresh_palette_rows()
{
    if (!g_host.paletteList) return;
    std::string q;
    if (g_host.paletteText) q = std::string(g_host.paletteText->GetValue().utf8_str());
    auto rows = palette::query(q);
    const std::string ql = to_lower(q);
    if (!ql.empty()) {
        std::map<std::string, const palette::Entry*> merged;
        for (const auto& r : rows) merged[r.id] = &r;
        // 语言标签补漏：遍历全目录（中性 ASCII 命中为空时，中文标签匹配仍需生效）。
        for (const auto& r : palette::all()) {
            const std::string label = std::string(lang::tr(r.labelKey.c_str()));
            if (to_lower(label).find(ql) != std::string::npos) merged[r.id] = &r;
        }
        rows.clear();
        for (const auto& r : palette::all())
            if (merged.count(r.id)) rows.push_back(r);
    }
    g_host.paletteRows = std::move(rows);
    g_host.paletteList->SetRows(g_host.paletteRows);
}

static void close_palette_impl()
{
    if (g_host.paletteFocusTimer) g_host.paletteFocusTimer->Stop();
    if (g_host.palettePanel) g_host.palettePanel->Hide();
    if (g_host.canvas) g_host.canvas->SetFocus();
}

static void activate_palette_row(int idx)
{
    const palette::Entry* e = g_host.paletteList ? g_host.paletteList->Row(idx) : nullptr;
    if (!e) return;
    if (g_host.paletteExecutor) g_host.paletteExecutor(*e);
    close_palette_impl();
}

} // namespace

wxWindow* create_host(wxWindow* parent) {
    // batch23 遗留 / batch25：portable host 启动即载入全局设置（TOML），确保
    // 主题/字号/状态栏等偏好在 Linux 侧同样保留（与 wx_main.cpp:46 对齐）。
    g_cfg.load_global();

    if (!g_recorder) {
        // P5：记录库目录走解析器（自定义 data_dir 有效则用之，无效/不可写回退默认）。
        bool fellBack = false;
        const std::string dir8 = resolve_data_dir(&fellBack);
        if (!dir8.empty()) {
            // v1 Settings.db 九开关一次性并入 settings.toml，旧库改名 .bak 留档。
            migrate_legacy_settings_db(dir8);
            std::filesystem::path dbPath = plat::fs_path_from_utf8(dir8);
            g_recorder = std::make_unique<ReadingRecorder>(dbPath);
            if (fellBack) set_status_text(std::string(lang::tr("dlg.prefs.data_dir_invalid")));
        }
    }
    // batch25：根面板 + 竖向 sizer——顶部标签条（单标签时隐藏）+ 下部分栏宿主。
    // create_host 返回值仅供判空，调用方未将其加入 sizer，故此处自建根布局。
    wxPanel* root = new wxPanel(parent, wxID_ANY);
    root->SetBackgroundColour(rgba8(theme::current().window_bg));
    auto* rootSizer = new wxBoxSizer(wxVERTICAL);
    g_host.tabs = new wxNotebook(root, wxID_ANY);
    g_host.tabs->Hide();   // 单标签自动隐藏
    rootSizer->Add(g_host.tabs, 0, wxEXPAND);

    g_host.splitter = new wxSplitterWindow(root, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_LIVE_UPDATE);
    rootSizer->Add(g_host.splitter, 1, wxEXPAND);

    // v2 状态栏：底部一行自建——章节主字段左侧自然伸展，右侧排版元信息贴边，
    // 中间一条细竖分隔；高度紧凑（不高于工具栏行高），左右内边距统一 8px。
    g_host.statusRow = new wxPanel(root, wxID_ANY);
    g_host.statusRow->SetMinSize(wxSize(-1, 22));
    auto* statusSizer = new wxBoxSizer(wxHORIZONTAL);
    g_host.statusChapter = new wxStaticText(g_host.statusRow, wxID_ANY, wxEmptyString);
    g_host.statusSep = new wxPanel(g_host.statusRow, wxID_ANY);
    g_host.statusSep->SetMinSize(wxSize(1, 14));
    g_host.statusMeta = new wxStaticText(g_host.statusRow, wxID_ANY, wxEmptyString);
    statusSizer->Add(g_host.statusChapter, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, 8);
    statusSizer->Add(g_host.statusSep, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 8);
    statusSizer->Add(g_host.statusMeta, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    g_host.statusRow->SetSizer(statusSizer);
    rootSizer->Add(g_host.statusRow, 0, wxEXPAND);

    // v2：底部工具条已退役——打开/查找/目录/状态栏/字号 ± 全部由菜单栏与快捷键承担
    // （Ctrl+O / Ctrl+F / 视图菜单勾选 / 字号菜单 Ctrl+=、Ctrl+-），不再保留按钮行。

    root->SetSizer(rootSizer);

    // 让根面板铺满父 frame（frame 本身无 sizer）
    auto* frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(root, 1, wxEXPAND);
    parent->SetSizer(frameSizer);

    g_host.toc = new wxTreeCtrl(g_host.splitter, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                wxTR_DEFAULT_STYLE | wxTR_HIDE_ROOT);
    g_host.toc->SetBackgroundColour(rgba8(theme::current().window_bg));
    g_host.toc->SetForegroundColour(rgba8(theme::current().text_primary));
    // B6 #5：画布 + 圆点导航条横向容器（导航条作为分栏第二窗的右侧窄条）。
    g_host.canvasWrap = new wxPanel(g_host.splitter, wxID_ANY);
    g_host.canvasWrap->SetBackgroundColour(rgba8(theme::current().window_bg));
    // wxWANTS_CHARS：画布直收 PgUp/PgDn/方向键/Space（否则被对话框消息循环拦截，
    // 对齐旧 Win32 壳裸 HWND 直收 WM_KEYDOWN 语义）。
    g_host.canvas = new wxWindow(g_host.canvasWrap, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                 wxWANTS_CHARS);
    g_host.canvas->SetBackgroundStyle(wxBG_STYLE_PAINT);
    // 文档区纵向滚动条：wx 原生标准件，平台绘制，随 wx Appearance 亮暗适配；
    // 不做主题色定制。滚轮/翻页/键盘通道沿用既有 scroll_by / page_delta。
    g_host.vscroll = new wxScrollBar(g_host.canvasWrap, wxID_ANY,
                                      wxDefaultPosition, wxDefaultSize, wxSB_VERTICAL);
    auto* wrapSizer = new wxBoxSizer(wxHORIZONTAL);
    wrapSizer->Add(g_host.canvas, 1, wxEXPAND);
    wrapSizer->Add(g_host.vscroll, 0, wxEXPAND);
    g_host.canvasWrap->SetSizer(wrapSizer);

    auto on_vscroll = [](wxScrollEvent& e) {
        if (!g_host.vscroll || !g_host.canvas) return;
        const int vh = std::max(1, g_host.canvas->GetClientSize().GetHeight());
        const int total = std::max(0, static_cast<int>(g_host.doc_h) - vh);
        const wxEventType t = e.GetEventType();
        if (t == wxEVT_SCROLL_LINEUP)   { scroll_by(-40); return; }
        if (t == wxEVT_SCROLL_LINEDOWN) { scroll_by(+40); return; }
        if (t == wxEVT_SCROLL_PAGEUP)   { page_delta(-1); return; }
        if (t == wxEVT_SCROLL_PAGEDOWN) { page_delta(+1); return; }
        if (t == wxEVT_SCROLL_TOP) {
            g_host.scroll_y = 0.0f;
        } else if (t == wxEVT_SCROLL_BOTTOM) {
            g_host.scroll_y = static_cast<float>(total);
        } else if (t == wxEVT_SCROLL_THUMBTRACK || t == wxEVT_SCROLL_THUMBRELEASE) {
            g_host.scroll_y = std::clamp(
                static_cast<float>(g_host.vscroll->GetThumbPosition()), 0.0f,
                static_cast<float>(total));
        } else {
            return;
        }
        if (g_recorder) {
            g_recorder->m_book_record.lastSpineId = g_host.cur_spine;
            g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.scroll_y);
        }
        g_host.canvas->Refresh(false);
        sync_nav();
    };
    g_host.vscroll->Bind(wxEVT_SCROLL_TOP, on_vscroll);
    g_host.vscroll->Bind(wxEVT_SCROLL_BOTTOM, on_vscroll);
    g_host.vscroll->Bind(wxEVT_SCROLL_LINEUP, on_vscroll);
    g_host.vscroll->Bind(wxEVT_SCROLL_LINEDOWN, on_vscroll);
    g_host.vscroll->Bind(wxEVT_SCROLL_PAGEUP, on_vscroll);
    g_host.vscroll->Bind(wxEVT_SCROLL_PAGEDOWN, on_vscroll);
    g_host.vscroll->Bind(wxEVT_SCROLL_THUMBTRACK, on_vscroll);
    g_host.vscroll->Bind(wxEVT_SCROLL_THUMBRELEASE, on_vscroll);
    g_host.vscroll->Show(g_cfg.displayScrollBar);

    g_host.canvas->Bind(wxEVT_PAINT, on_paint);
    // B5：尺寸变化 60ms 防抖重排（避免 GTK 拖动分栏时逐帧重建文档）。
    g_host.relayoutTimer = new wxTimer(g_host.canvas);
    // 可观测性批：resize 面包屑（1s 节流，避免拖动分栏逐帧刷环）。
    static auto lastResizeCrumb = std::chrono::steady_clock::time_point{};
    g_host.canvas->Bind(wxEVT_SIZE, [](wxSizeEvent& e) {
        e.Skip();
        const auto now = std::chrono::steady_clock::now();
        if (now - lastResizeCrumb > std::chrono::seconds(1)) {
            lastResizeCrumb = now;
            const wxSize sz = g_host.canvas->GetClientSize();
            obs::crumb("ui", "resize " + std::to_string(sz.GetWidth()) + "x" +
                             std::to_string(sz.GetHeight()));
        }
        if (g_host.relayoutTimer && !g_host.relayoutTimer->IsRunning())
            g_host.relayoutTimer->StartOnce(60);
    });
    // 兜底：canvas 未收到 SIZE 的平台/层级情形，wrap 尺寸变化同样触发防抖重排。
    g_host.canvasWrap->Bind(wxEVT_SIZE, [](wxSizeEvent& e) {
        e.Skip();
        if (g_host.relayoutTimer && !g_host.relayoutTimer->IsRunning())
            g_host.relayoutTimer->StartOnce(60);
    });
    // 滚轮：Ctrl = 缩放，否则逐行滚动。wxMSW 下 WM_MOUSEWHEEL 发给焦点窗口，画布
    // 未持焦时事件落到父链；故同一处理器兜底绑定 canvasWrap / splitter / 根面板，
    // 避免焦点在目录树/面板上时滚轮零响应。
    auto on_wheel = [](wxMouseEvent& e) {
        hide_tooltip();
        if (e.ControlDown()) {
            zoom_delta(e.GetWheelRotation() > 0 ? 1.1f : (1.0f / 1.1f));
        } else if (pg_is_paged()) {
            page_delta(e.GetWheelRotation() > 0 ? -1 : 1);
        } else {
            scroll_by(e.GetWheelRotation() > 0 ? -80 : 80);
        }
    };
    g_host.canvas->Bind(wxEVT_MOUSEWHEEL, on_wheel);
    g_host.canvasWrap->Bind(wxEVT_MOUSEWHEEL, on_wheel);
    g_host.splitter->Bind(wxEVT_MOUSEWHEEL, on_wheel);
    root->Bind(wxEVT_MOUSEWHEEL, on_wheel);
    // 点击阅读区即显式落焦（对齐旧壳 WM_LBUTTONDOWN SetFocus），恢复键盘导航通道。
    // L1-b：按下起选区锚点；同步 litehtml 激活态（供锚点点击 / 伪类通道）。
    g_host.canvas->Bind(wxEVT_LEFT_DOWN, [](wxMouseEvent& e) {
        hide_tooltip();
        if (g_host.canvas) g_host.canvas->SetFocus();
        if (g_host.doc) {
            const sel::Point p = doc_point_from_client(e);
            g_host.selection.begin(p);
            g_host.doc->on_lbutton_down(p.x, p.y, e.GetX(), e.GetY(), nullptr);
        }
        e.Skip();
    });
    // L1-b：拖动更新选区焦点；悬停命中（手型光标 / 锚点激活）走 litehtml 既有命中测试。
    g_host.canvas->Bind(wxEVT_MOTION, [](wxMouseEvent& e) {
        if (g_host.doc) {
            const sel::Point p = doc_point_from_client(e);
            g_host.doc->on_mouse_over(p.x, p.y, e.GetX(), e.GetY(), nullptr);
            // #39-4：按命中元素变化分派悬停预览（指针未变不重复触发，节流在元素层）。
            auto target = ri_find_target(g_host.doc->root_render(), static_cast<int>(p.x), static_cast<int>(p.y));
            if (!target) {
                auto ov = std::const_pointer_cast<litehtml::element>(g_host.doc->get_over_element());
                target = descendant_anchor(ov);
            }
            const wxPoint scr = g_host.canvas->ClientToScreen(e.GetPosition());
            if (target != g_host.lastHoverEl) {
                g_host.lastHoverEl = target;
                if (!target) { hover_leave(); }
                else if (std::strcmp(target->get_tagName(), "img") == 0) hover_image_el(target, scr);
                else hover_anchor_el(target, scr);
            }
            if (g_host.selection.dragging) {
                g_host.selection.update(p);
                g_host.canvas->Refresh(false);
            }
        }
        e.Skip();
    });
    g_host.canvas->Bind(wxEVT_LEAVE_WINDOW, [](wxMouseEvent&) { hide_tooltip(); });
    // L1-b：抬起结束拖动态；锚点点击经 litehtml on_lbutton_up → on_anchor_click sink 导航。
    g_host.canvas->Bind(wxEVT_LEFT_UP, [](wxMouseEvent& e) {
        if (g_host.doc) {
            const sel::Point p = doc_point_from_client(e);
            g_host.doc->on_lbutton_up(p.x, p.y, e.GetX(), e.GetY(), nullptr);
        }
        g_host.selection.end();
        if (g_host.selection.empty()) g_host.selection.clear();
        e.Skip();
    });
    // B5：画布键盘导航（PgUp/PgDn/Home/End/方向键/空格）；快捷键由帧加速器表映射。
    g_host.canvas->Bind(wxEVT_KEY_DOWN, [](wxKeyEvent& e) {
        // L1-b：Ctrl+C / Ctrl+Insert 复制当前选区。
        if (e.ControlDown() && (e.GetKeyCode() == 'C' || e.GetKeyCode() == WXK_INSERT)) {
            copy_selection_impl();
            return;
        }
        // L1-b 补丁：Esc 有选区时清除选区并重绘；无选区放行（e.Skip），不吃事件，
        // 不干扰查找浮层自身的 Esc 关闭路径。
        if (e.GetKeyCode() == WXK_ESCAPE) {
            if (!g_host.selection.empty()) {
                esc_clear_selection();
                return;
            }
            e.Skip();
            return;
        }
        switch (e.GetKeyCode()) {
        case WXK_PAGEUP:   page_delta(-1); return;
        case WXK_PAGEDOWN: page_delta(+1); return;
        case WXK_HOME:      g_host.scroll_y = 0.0f; g_host.canvas->Refresh(false); sync_nav(); return;
        case WXK_END: {
            const int vh = std::max(1, g_host.canvas->GetClientSize().GetHeight());
            g_host.scroll_y = std::clamp(g_host.doc_h, 0.0f,
                                         std::max(0.0f, g_host.doc_h - vh));
            g_host.canvas->Refresh(false); sync_nav(); return;
        }
        case WXK_UP:        scroll_by(-40); return;
        case WXK_DOWN:     scroll_by(+40); return;
        case WXK_LEFT:     if (pg_is_paged()) { page_delta(-1); return; } break;
        case WXK_RIGHT:    if (pg_is_paged()) { page_delta(+1); return; } break;
        case WXK_SPACE:    page_delta(+1); return;
        default: break;
        }
        e.Skip();
    });
    // #5：画布右键上下文菜单。条目对齐既有中性命令通道（cmds::Cmd）与壳层入口，
    // 不新造命令；纯 wxMenu 随平台主题渲染，无 Win32 专属分支。
    g_host.canvas->Bind(wxEVT_RIGHT_DOWN, [](wxMouseEvent& e) {
        wxMenu menu;
        const int idCopy  = wxID_HIGHEST + 10;
        const int idOpen  = wxID_HIGHEST + 11;
        const int idToc   = wxID_HIGHEST + 12;
        const int idHome  = wxID_HIGHEST + 13;
        const int idFind  = wxID_HIGHEST + 14;
        const int idNight = wxID_HIGHEST + 15;

        wxMenuItem* miCopy = menu.Append(idCopy, tr_label("menu.ctx.copy"));
        miCopy->Enable(!g_host.selection.empty());
        menu.AppendSeparator();
        menu.Append(idOpen,  tr_label("menu.file.open"));
        menu.Append(idToc,   tr_label("menu.view.toc"));
        menu.Append(idHome,  tr_label("palette.shell.home"));
        menu.Append(idFind,  tr_label("ui.find"));
        menu.AppendSeparator();
        menu.Append(idNight, tr_label("menu.view.night_mode"));

        menu.Bind(wxEVT_MENU, [](wxCommandEvent& ev) {
            switch (ev.GetId()) {
            case idCopy:  copy_selection_impl(); return;
            case idOpen:  open_file_dialog();    return;
            case idToc:   cmds::execute(cmds::Cmd::ToggleToc);
                          refresh_toc_visibility(); return;
            case idHome:  show_homepage();       return;
            case idFind:  open_find_bar();       return;
            case idNight: cmds::execute(cmds::Cmd::NightMode); return;
            }
        });
        g_host.canvas->PopupMenu(&menu, wxPoint(e.GetX(), e.GetY()));
    });
    // B5：主页双击 → 打开文件对话框（对齐 Win 首页双击链路）。
    // L1-b：书内双击选词——命中文本元素后取其排版盒作为选区（元素/行级粒度，见报告 §5）。
    g_host.canvas->Bind(wxEVT_LEFT_DCLICK, [](wxMouseEvent& e) {
        if (!g_host.book) { open_file_dialog(); return; }
        if (g_host.doc) {
            const sel::Point p = doc_point_from_client(e);
            auto root = g_host.doc->root_render();
            auto el = root
                ? root->get_element_by_point(p.x, p.y, e.GetX(), e.GetY(), nullptr)
                : nullptr;
            while (el && !el->is_text()) el = el->parent();
            if (el) {
                const litehtml::position pos = el->get_placement();
                g_host.selection.begin({ static_cast<float>(pos.x), static_cast<float>(pos.y) });
                g_host.selection.update({ static_cast<float>(pos.right()),
                                          static_cast<float>(pos.bottom()) });
                g_host.selection.end();
                g_host.canvas->Refresh(false);
            }
        }
        e.Skip();
    });

    g_host.toc->Bind(wxEVT_TREE_SEL_CHANGED, [](wxTreeEvent& e) {
        if (g_host.suppressTocEvent) return;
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
            set_status_text(std::string(label.utf8_str()));
            schedule_tooltip(std::string(label.utf8_str()), g_host.toc->ClientToScreen(e.GetPosition()));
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
        try {
            snapshot_save_active();
            if (g_recorder) g_recorder->flushAsync();
            g_host.activeTab = sel;
            open_book(g_host.tabPaths[sel]);
        } catch (const std::exception&) {
            // 切换事件链路逃逸异常在此收敛，避免冒泡到 wx 主循环弹模态异常框
            // （模态泵重入开书/排版是旧版栈溢出放大器）。
        } catch (...) {
        }
        e.Skip();
    });

    // v2：标签栏右键上下文菜单——关闭当前/其他/右侧 + 复制路径（入口不埋深）。
    g_host.tabs->Bind(wxEVT_CONTEXT_MENU, [](wxContextMenuEvent& e) {
        const int n = static_cast<int>(g_host.tabPaths.size());
        if (n == 0) return;
        const wxPoint hit = g_host.tabs->ScreenToClient(e.GetPosition());
        int idx = g_host.tabs->HitTest(hit);
        if (idx < 0) idx = g_host.activeTab;
        if (idx < 0) return;

        wxMenu menu;
        const int idClose = wxID_HIGHEST + 1;
        const int idOthers = wxID_HIGHEST + 2;
        const int idRight = wxID_HIGHEST + 3;
        const int idCopy = wxID_HIGHEST + 4;
        menu.Append(idClose, tr_label("tab.close"));
        menu.Append(idOthers, tr_label("tab.close_others"));
        menu.Append(idRight, tr_label("tab.close_right"));
        menu.AppendSeparator();
        menu.Append(idCopy, tr_label("tab.copy_path"));
        menu.Bind(wxEVT_MENU, [idx, n](wxCommandEvent& ev) {
            if (ev.GetId() == idCopy) {
                if (wxTheClipboard->Open()) {
                    wxTheClipboard->SetData(new wxTextDataObject(
                        wxString::FromUTF8(g_host.tabPaths[idx])));
                    wxTheClipboard->Close();
                }
                return;
            }
            std::vector<int> toClose;
            for (int i = 0; i < n; ++i) {
                if (ev.GetId() == idClose)      { if (i == idx) toClose.push_back(i); }
                else if (ev.GetId() == idOthers){ if (i != idx) toClose.push_back(i); }
                else if (ev.GetId() == idRight) { if (i > idx) toClose.push_back(i); }
            }
            std::sort(toClose.rbegin(), toClose.rend());
            for (int i : toClose) host::tabs_close(i);
            if (g_host.activeTab < 0 && !g_host.tabPaths.empty()) host::tabs_switch(0);
        });
        g_host.tabs->PopupMenu(&menu);
    });

    // batch17：拖放目标挂在画布/目录树/分栏窗口三处（GTK 按最深注册窗口
    // 命中，children 未注册时事件落到父窗口）
    g_host.canvas->SetDropTarget(new BookDropTarget());
    g_host.canvasWrap->SetDropTarget(new BookDropTarget());
    g_host.toc->SetDropTarget(new BookDropTarget());
    g_host.splitter->SetDropTarget(new BookDropTarget());

    // v2：查找浮层——默认隐藏，Ctrl+F 从阅读区右上角弹出；仅输入框 + 内嵌计数，
    // 命中列表自浮层下拉展开；不进主 sizer，不挤占正文布局。
    g_host.findBar = new wxPanel(g_host.canvasWrap, wxID_ANY);
    g_host.findBar->SetBackgroundStyle(wxBG_STYLE_PAINT);
    {
        const theme::ThemeTokens& ft = theme::current();
        g_host.findBar->SetBackgroundColour(rgba8(ft.find_popup_bg));
        g_host.findBar->SetForegroundColour(rgba8(ft.text_primary));
    }
    auto* findOuter = new wxBoxSizer(wxVERTICAL);
    auto* findRow = new wxBoxSizer(wxHORIZONTAL);
    // A1-1：查找模式切换——本章（既有章节内查找）/ 全书（跨章分片扫描），两击内可达。
    g_host.fbsMode = new wxChoice(g_host.findBar, wxID_ANY, wxDefaultPosition,
                                  wxSize(-1, -1), 0, nullptr);
    g_host.fbsMode->Append(tr_label("ui.find.mode_chapter"));
    g_host.fbsMode->Append(tr_label("ui.find.mode_full"));
    g_host.fbsMode->SetSelection(0);
    g_host.findText = new wxTextCtrl(g_host.findBar, wxID_ANY, wxEmptyString,
                                     wxDefaultPosition, wxSize(200, -1),
                                     wxTE_PROCESS_ENTER);
    g_host.findText->SetHint(wxString::FromUTF8(std::string(lang::tr("ui.find.hint")).c_str()));
    {
        const theme::ThemeTokens& ft = theme::current();
        g_host.findText->SetBackgroundColour(rgba8(ft.find_popup_bg));
        g_host.findText->SetForegroundColour(rgba8(ft.text_primary));
        g_host.findCount = new wxStaticText(g_host.findBar, wxID_ANY, wxEmptyString);
        g_host.findCount->SetForegroundColour(rgba8(ft.text_secondary));
    }
    findRow->Add(g_host.fbsMode, 0, wxALIGN_CENTER | wxALL, 4);
    findRow->Add(g_host.findText, 1, wxALIGN_CENTER | wxALL, 4);
    // A4-8：计数标签右侧留足内边距，避免窄窗右缘 ~3px 裁切。
    findRow->Add(g_host.findCount, 0, wxALIGN_CENTER | wxTOP | wxBOTTOM | wxLEFT, 4);
    findRow->AddSpacer(4);
    // A1-1：全书扫描进度行（扫描中计数 / 完成汇总 / 取消按钮）；章节模式下隐藏。
    auto* findMetaRow = new wxBoxSizer(wxHORIZONTAL);
    {
        const theme::ThemeTokens& ft = theme::current();
        g_host.fbsProgress = new wxStaticText(g_host.findBar, wxID_ANY, wxEmptyString);
        g_host.fbsProgress->SetForegroundColour(rgba8(ft.text_secondary));
    }
    g_host.fbsCancel = new wxButton(g_host.findBar, wxID_ANY, tr_label("ui.find.cancel"),
                                    wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
    g_host.fbsCancel->Hide();
    findMetaRow->Add(g_host.fbsProgress, 1, wxALIGN_CENTER | wxLEFT | wxRIGHT, 4);
    findMetaRow->Add(g_host.fbsCancel, 0, wxALIGN_CENTER | wxRIGHT, 4);
    // B6 #3：命中列表自绘面板——作为浮层下拉区，不再是底部大块面板。
    g_host.findHits = new FindHitList(g_host.findBar);
    g_host.findHits->SetMinSize(wxSize(160, 84));
    findOuter->Add(findRow, 0, wxEXPAND);
    findOuter->Add(findMetaRow, 0, wxEXPAND);
    findOuter->Add(g_host.findHits, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 4);
    g_host.findBar->SetSizer(findOuter);
    g_host.findBar->Hide();
    refresh_find_state();

    // 浮层自绘：背景取 token；常态中性描边，输入聚焦时描边点亮 accent。
    g_host.findBar->Bind(wxEVT_PAINT, [](wxPaintEvent&) {
        wxPaintDC dc(g_host.findBar);
        const theme::ThemeTokens& ft = theme::current();
        dc.SetBackground(rgba8(ft.find_popup_bg));
        dc.Clear();
        const bool focus = focus_inside_find();
        dc.SetPen(wxPen(rgba8(focus ? ft.find_popup_focus : ft.find_popup_border), focus ? 2 : 1));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRectangle(g_host.findBar->GetClientRect());
    });

    // 失焦延迟收起：焦点移入命中列表不算离开；150ms 后焦点仍在浮层外才关闭。
    g_host.findFocusTimer = new wxTimer(g_host.findBar);
    g_host.findBar->Bind(wxEVT_TIMER, [](wxTimerEvent&) {
        if (g_host.findKeepOpen) return;  // 测试采帧：不随失焦收起
        if (!focus_inside_find()) close_find_bar_impl();
    }, g_host.findFocusTimer->GetId());

    g_host.fbsMode->Bind(wxEVT_CHOICE, [](wxCommandEvent&) {
        g_host.fbsModeFull = g_host.fbsMode && g_host.fbsMode->GetSelection() == 1;
        if (g_host.fbsModeFull) start_fullbook_impl();
        else run_find_impl();
    });
    g_host.fbsCancel->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { cancel_fullbook_impl(); });
    g_host.findText->Bind(wxEVT_TEXT, [](wxCommandEvent&) { run_find_impl(); });
    g_host.findText->Bind(wxEVT_TEXT_ENTER, [](wxCommandEvent&) {
        find_next_impl(!wxGetKeyState(WXK_SHIFT));   // Enter=下一个；Shift+Enter=上一个
    });
    g_host.findText->Bind(wxEVT_KEY_DOWN, [](wxKeyEvent& e) {
        if (e.GetKeyCode() == WXK_ESCAPE) { close_find_bar_impl(); return; }
        e.Skip();
    });
    g_host.findText->Bind(wxEVT_KILL_FOCUS, [](wxFocusEvent&) {
        if (g_host.findFocusTimer) g_host.findFocusTimer->StartOnce(150);
    });
    g_host.findText->Bind(wxEVT_SET_FOCUS, [](wxFocusEvent&) {
        if (g_host.findBar) g_host.findBar->Refresh(false);
    });
    // 阅读区尺寸变化时跟随重定位浮层。
    g_host.canvasWrap->Bind(wxEVT_SIZE, [](wxSizeEvent& e) {
        e.Skip();
        if (g_host.findBar && g_host.findBar->IsShown()) position_find_float();
    });
    g_host.findHits->OnSelect = [](int sel) {
        if (g_host.fbsModeFull) jump_fullbook_hit_impl(sel);
        else jump_to_hit_impl();
    };

    // A1-2：命令面板浮层——默认隐藏，Ctrl+K 从阅读区顶部居中弹出；输入框 + 结果列表，
    // 样式复用查找浮层 token（亮/暗双套），失焦延迟收起。
    g_host.palettePanel = new wxPanel(g_host.canvasWrap, wxID_ANY);
    g_host.palettePanel->SetBackgroundStyle(wxBG_STYLE_PAINT);
    {
        const theme::ThemeTokens& pt = theme::current();
        g_host.palettePanel->SetBackgroundColour(rgba8(pt.find_popup_bg));
        g_host.palettePanel->SetForegroundColour(rgba8(pt.text_primary));
    }
    auto* palOuter = new wxBoxSizer(wxVERTICAL);
    g_host.paletteText = new wxTextCtrl(g_host.palettePanel, wxID_ANY, wxEmptyString,
                                         wxDefaultPosition, wxSize(-1, -1), wxTE_PROCESS_ENTER);
    g_host.paletteText->SetHint(wxString::FromUTF8(std::string(lang::tr("ui.palette.hint")).c_str()));
    {
        const theme::ThemeTokens& pt = theme::current();
        g_host.paletteText->SetBackgroundColour(rgba8(pt.find_popup_bg));
        g_host.paletteText->SetForegroundColour(rgba8(pt.text_primary));
    }
    g_host.paletteList = new PaletteList(g_host.palettePanel);
    g_host.paletteList->SetMinSize(wxSize(240, 220));
    palOuter->Add(g_host.paletteText, 0, wxEXPAND | wxALL, 6);
    palOuter->Add(g_host.paletteList, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);
    g_host.palettePanel->SetSizer(palOuter);
    g_host.palettePanel->Hide();

    g_host.palettePanel->Bind(wxEVT_PAINT, [](wxPaintEvent&) {
        wxPaintDC dc(g_host.palettePanel);
        const theme::ThemeTokens& pt = theme::current();
        dc.SetBackground(rgba8(pt.find_popup_bg));
        dc.Clear();
        const bool focus = focus_inside_palette();
        dc.SetPen(wxPen(rgba8(focus ? pt.find_popup_focus : pt.find_popup_border), focus ? 2 : 1));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRectangle(g_host.palettePanel->GetClientRect());
    });

    g_host.paletteFocusTimer = new wxTimer(g_host.palettePanel);
    g_host.palettePanel->Bind(wxEVT_TIMER, [](wxTimerEvent&) {
        if (g_host.paletteKeepOpen) return;  // 测试采帧：不随失焦收起
        if (!focus_inside_palette()) close_palette_impl();
    }, g_host.paletteFocusTimer->GetId());

    g_host.paletteText->Bind(wxEVT_TEXT, [](wxCommandEvent&) { refresh_palette_rows(); });
    g_host.paletteText->Bind(wxEVT_TEXT_ENTER, [](wxCommandEvent&) {
        if (g_host.paletteList) activate_palette_row(g_host.paletteList->GetSelection());
    });
    g_host.paletteText->Bind(wxEVT_KEY_DOWN, [](wxKeyEvent& e) {
        if (e.GetKeyCode() == WXK_ESCAPE) { close_palette_impl(); return; }
        if (e.GetKeyCode() == WXK_UP)   { if (g_host.paletteList) g_host.paletteList->MoveSelection(-1); return; }
        if (e.GetKeyCode() == WXK_DOWN) { if (g_host.paletteList) g_host.paletteList->MoveSelection(+1); return; }
        e.Skip();
    });
    g_host.paletteText->Bind(wxEVT_KILL_FOCUS, [](wxFocusEvent&) {
        if (g_host.paletteFocusTimer) g_host.paletteFocusTimer->StartOnce(150);
    });
    g_host.paletteText->Bind(wxEVT_SET_FOCUS, [](wxFocusEvent&) {
        if (g_host.palettePanel) g_host.palettePanel->Refresh(false);
    });
    g_host.canvasWrap->Bind(wxEVT_SIZE, [](wxSizeEvent& e) {
        e.Skip();
        if (g_host.palettePanel && g_host.palettePanel->IsShown()) position_palette_float();
    });
    g_host.paletteList->OnActivate = [](int sel) { activate_palette_row(sel); };

    // B5/#39-4：tooltip 弹层——延迟定时器入 wxTimer；surface 层 token；文本摘要 / 图片缩略双形态。
    // #39-4：无边框顶层 wxFrame 自绘浮层（transient popup 在本宿主分层结构下
    // 底色/定位不可靠）；surface 层 token 底 + 中性描边，不抢焦点、不进任务栏。
    g_host.tooltip = new wxFrame(parent_frame(), wxID_ANY, wxEmptyString,
                                 wxDefaultPosition, wxDefaultSize,
                                 wxFRAME_NO_TASKBAR | wxFRAME_TOOL_WINDOW | wxBORDER_NONE);
    {
        const theme::ThemeTokens& tt = theme::current();
        g_host.tooltip->SetBackgroundColour(rgba8(tt.find_popup_bg));
        g_host.tooltipLabel = new wxStaticText(g_host.tooltip, wxID_ANY, wxEmptyString);
        g_host.tooltipLabel->SetBackgroundColour(rgba8(tt.find_popup_bg));
        g_host.tooltipLabel->SetForegroundColour(rgba8(tt.text_primary));
        g_host.tooltipLabel->Wrap(280);
        g_host.tooltipLabel->SetMaxSize(wxSize(280, -1));
        g_host.tooltipBitmap = new wxStaticBitmap(g_host.tooltip, wxID_ANY, wxNullBitmap);
        g_host.tooltipBitmap->SetBackgroundColour(rgba8(tt.find_popup_bg));
    }
    auto* ttSizer = new wxBoxSizer(wxVERTICAL);
    ttSizer->Add(g_host.tooltipLabel, 0, wxALL, 6);
    ttSizer->Add(g_host.tooltipBitmap, 0, wxALL, 6);
    g_host.tooltip->SetSizer(ttSizer);
    g_host.tooltip->Bind(wxEVT_PAINT, [](wxPaintEvent&) {
        wxPaintDC dc(g_host.tooltip);
        const theme::ThemeTokens& tt = theme::current();
        dc.SetBackground(rgba8(tt.find_popup_bg));
        dc.Clear();
        dc.SetPen(wxPen(rgba8(tt.find_popup_border), 1));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRectangle(g_host.tooltip->GetClientRect());
    });
    g_host.tooltip->Hide();
    g_host.tooltipTimer = new wxTimer(g_host.canvas);
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) { show_tooltip_now(); },
                        g_host.tooltipTimer->GetId());

    // B5：重排防抖 / 记录 tick / 测试钩子轮询定时器。
    // 注意：wxEVT_TIMER 投递给定时器 owner（canvas），事件须 Bind 在 owner 上并按
    // timer id 分派；Bind 在 timer 对象自身不会收到回调（对齐 Win 壳 MainFrame 模式）。
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) {
        // L1-b：窗口尺寸重排后旧选区几何失效，先清空再排版，避免错位残留。
        run_timer_guarded("relayoutTimer", [] {
            clear_selection();
            render_current_chapter();
        });
    }, g_host.relayoutTimer->GetId());
    g_host.recordTimer = new wxTimer(g_host.canvas);
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) { run_timer_guarded("recordTimer", []{ on_record_tick(); }); },
                        g_host.recordTimer->GetId());
    g_host.recordTimer->Start(g_cfg.record_update_interval_ms > 0 ? g_cfg.record_update_interval_ms : 1000);
    // R2：30s 一档周期 drain，消除待写队列无界增长与崩溃丢进度；tick 只更新内存态。
    g_host.flushTimer = new wxTimer(g_host.canvas);
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) { run_timer_guarded("flushTimer", []{ on_flush_tick(); }); },
                        g_host.flushTimer->GetId());
    g_host.flushTimer->Start(g_cfg.record_flush_interval_ms > 0 ? g_cfg.record_flush_interval_ms : 30000);
    g_host.hookTimer = new wxTimer(g_host.canvas);
    g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent&) { run_timer_guarded("hookTimer", []{ poll_test_hooks(); }); },
                        g_host.hookTimer->GetId());
    g_host.hookTimer->Start(500);

    if (g_cfg.displayTOC) {
        g_host.splitter->SplitVertically(g_host.toc, g_host.canvasWrap, 220);
    } else {
        g_host.toc->Hide();
        g_host.splitter->Initialize(g_host.canvasWrap);
    }
    render_current_chapter();
    register_portable_contract();   // B2：中性宿主契约命令面接线
    return root;
}

// A4-5：窗口标题优先书元信息标题；元信息缺失回退文件名（去扩展名）。
static std::string window_book_title(Book* b, const std::string& path)
{
    if (b) {
        const std::string title = b->get_title();
        if (!title.empty()) return title;
    }
    std::string name = path;
    const size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) name = name.substr(0, dot);
    return name.empty() ? path : name;
}

bool open_book(const std::string& path) {
    // 重入抑制：开书进行中忽略再次投递的开书事件（定时器/异常对话框模态泵
    // 重入），防止嵌套开书叠加成递归调用链。
    if (g_host.openBookBusy) return false;
    g_host.openBookBusy = true;
    struct OpenGuard { ~OpenGuard() { g_host.openBookBusy = false; } } open_guard;
    try {
    // 路径为 UTF-8 窄串；wx 边缘调用方已完成转换。
    const std::string& path8 = path;
    {
        const std::string leaf = std::filesystem::path(path8).filename().string();
        obs::crumb("book", "open " + leaf);
    }
    auto b = BookFactory::create(path8);
    if (!b || !b->load(path8)) {
        // B5：失败文案经契约 on_book_load_error 通道落错误页（Payload.message）。
        notify::Payload p;
        p.message = b ? b->get_error() : std::string("unsupported format");
        if (p.message.empty()) p.message = "load failed";
        obs::crumb("book", "load failed: " + p.message);
        host::on_book_load_error(p);
        return false;
    }
    obs::crumb("book", "parsed " + std::to_string(b->get_spine().size()) + " chapters");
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
            // AddPage 首页会把选择从 -1 切到 0 并触发 PAGE_CHANGED；抑制重入，
            // 避免事件回调内再次 open_book 形成递归开书路径。
            g_host.suppressTabEvent = true;
            g_host.tabs->AddPage(new wxPanel(g_host.tabs), leaf, false);
            g_host.suppressTabEvent = false;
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
            if (auto* par = g_host.tabs->GetParent()) par->Layout();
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
    cancel_fullbook_impl();  // A1-1：换书终止旧书在扫的全书扫描，防悬空回调
    // 换书后先清排版缓存身份键（cacheBook 指针比较兜底，此处显式失效防串章）。
    g_host.cacheBook = nullptr;
    g_host.cacheSpine = -1;
    g_host.cacheHtml.clear();
    g_host.cacheFontSize = -1;
    g_host.cacheLineHeight = -1.0f;
    g_host.cacheDocWidth = -1;
    g_host.cacheLayoutW = -1;
    g_host.cacheFontFamily.clear();
    g_host.cacheFamilyOverride = false;
    // 换书清零上一书残留的章节内状态（查找命中 / 图片表下标），防越界引用旧书数据。
    g_host.hitOffsets.clear();
    g_host.findSel = -1;
    g_host.imageKeys.clear();
    g_host.imageIndex = -1;
    // L1-b：换书清空选区与待定位锚点，防旧书坐标残留。
    clear_selection();
    g_host.pendingFragment.clear();
    g_host.cur_spine = 0;
    g_host.scroll_y = 0.0f;
    for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
        if (g_host.tabPaths[i] == path && i < g_host.tabLoaded.size())
            g_host.tabLoaded[i] = true;
    if (g_recorder) {
        g_recorder->openBook(b->get_book_path());
        BookRecord& rec = g_recorder->m_book_record;
        // 新书元信息补缺（标题/作者/字数），供统计与孤儿快照列使用。
        if (rec.title.empty()) rec.title = b->get_title();
        if (rec.author.empty()) rec.author = b->get_author();
        if (rec.totalWords == 0) rec.totalWords = static_cast<int>(b->get_total_words());
        rec.spineCount = static_cast<int>(b->get_spine().size());
        const int max_sp = std::max(0, static_cast<int>(b->get_spine().size()) - 1);
        g_host.cur_spine = std::clamp(rec.lastSpineId, 0, max_sp);
        // R3：登记待应用锚点；像素偏移先作三级兜底，首帧排版后按三级降级定位。
        g_host.pendingAnchor = true;
        g_host.pendingRatio = rec.anchorRatio;
        g_host.pendingSnippet = rec.anchorSnippet;
        g_host.pendingFingerprint = rec.anchorFingerprint;
        g_host.pendingLastOffset = rec.lastOffset;
        g_host.scroll_y = static_cast<float>(std::max(0, rec.lastOffset));
    }
    if (g_host.container) g_host.container->set_book(b);

    if (g_host.toc) {
        g_host.toc->DeleteAllItems();
        g_host.tocIds.clear();
        wxTreeItemId root = g_host.toc->AddRoot(L"TOC");
        const auto& spine = b->get_spine();
        for (size_t i = 0; i < spine.size(); ++i) {
            std::string label = b->get_chapter_name_by_id(static_cast<int>(i));
            if (label.empty()) label = "Chapter " + std::to_string(i + 1);
            wxTreeItemId item = g_host.toc->AppendItem(root, wxString::FromUTF8(label.c_str()),
                                   -1, -1, new TocItemData(static_cast<int>(i)));
            g_host.tocIds.push_back(item);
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
            frame->SetTitle(L"SimpleReader - " +
                wxString::FromUTF8(window_book_title(b.get(), path)));
            break;
        }
    }
    return true;
    } catch (const std::exception&) {
        notify::Payload pe;
        pe.message = std::string("open book failed: ") + path;
        host::on_book_load_error(pe);
        return false;
    } catch (...) {
        // 开书链路任何逃逸异常统一落 B5 错误页通道，不再冒泡到 wx 主循环弹
        // 模态异常框（旧版该模态框消息泵会重入开书/排版，叠加成栈溢出）。
        notify::Payload pe;
        pe.message = std::string("open book failed: ") + path;
        host::on_book_load_error(pe);
        return false;
    }
}

void layout_host() {
    apply_toc_visibility();
    if (g_host.tabs && g_host.tabs->GetParent())
        g_host.tabs->GetParent()->Layout();
    if (g_host.splitter) g_host.splitter->Layout();
    render_current_chapter();
}

void refresh_view() {
    if (g_host.canvas) g_host.canvas->Refresh(false);
}

// v2：状态栏实际渲染字段集（二级对话框勾选子集；info/font_name/format/frame_rate/
// hover_text 等旧键在 v2 路径不再出帧，TOML 键位保留兼容旧配置）。
static const char* const kStatusV2Keys[] = {
    "current", "progress", "time", "font_size", "line_height", "doc_width", "zoom" };

static bool statusbar_any_field_visible()
{
    for (const char* k : kStatusV2Keys)
        if (g_cfg.status_item_visible(k)) return true;
    return false;
}

// 状态栏主题：status_bg 为第三层面板底色；章节/主字段 text_primary，右侧排版元信息
// text_secondary；细分隔取 border。亮暗随 theme::current() 联动。
static void apply_status_theme()
{
    if (!g_host.statusRow) return;
    const theme::ThemeTokens& tk = theme::current();
    g_host.statusRow->SetBackgroundColour(rgba8(tk.status_bg));
    g_host.statusChapter->SetBackgroundColour(rgba8(tk.status_bg));
    g_host.statusChapter->SetForegroundColour(rgba8(tk.text_primary));
    g_host.statusMeta->SetBackgroundColour(rgba8(tk.status_bg));
    g_host.statusMeta->SetForegroundColour(rgba8(tk.text_secondary));
    if (g_host.statusSep) g_host.statusSep->SetBackgroundColour(rgba8(tk.border));
}

void apply_status_visibility()
{
    if (!g_host.statusRow) return;
    const bool show = g_cfg.displayStatusBar && statusbar_any_field_visible();
    g_host.statusRow->Show(show);
    if (auto* par = g_host.statusRow->GetParent()) par->Layout();
}

void apply_theme_and_relayout() {
    obs::crumb("theme", "id=" + std::to_string(g_cfg.theme_id));
    apply_status_theme();
    render_current_chapter();
}

void toggle_toc(bool show) {
    if (!g_host.splitter || !g_host.toc || !g_host.canvasWrap) return;
    if (show && !g_host.splitter->IsSplit()) {
        g_host.toc->Show();
        g_host.splitter->SplitVertically(g_host.toc, g_host.canvasWrap, 220);
    } else if (!show && g_host.splitter->IsSplit()) {
        g_host.splitter->Unsplit(g_host.toc);
    }
}

// v2：面板随页面状态联动——首页/无书为干净伪书页，目录、原生滚动条、可选工具条
// 一律不占位；有书时各按用户开关显隐。开关偏好持久化保留，仅首页态临时压住，回书恢复。
void apply_toc_visibility() {
    const bool inBook = g_host.book != nullptr;
    toggle_toc(inBook && g_cfg.displayTOC);
    if (g_host.vscroll) g_host.vscroll->Show(inBook && g_cfg.displayScrollBar);
}

void refresh_toc_visibility() { apply_toc_visibility(); }

// v2：状态栏只留有信息量的字段——章节名左侧自然伸展；右侧进度/时长/排版参数按勾选
// 拼装，字段间轻分隔；无固定预留空白窗格，元信息为空时分隔一并收起。
static void update_status_context()
{
    if (!g_host.statusRow) return;
    wxString chapter, meta;
    const bool inBook = g_host.book && !g_host.homeActive;
    if (inBook) {
        if (g_cfg.status_item_visible("current")) {
            const int n = static_cast<int>(g_host.book->get_spine().size());
            std::string name = g_host.book->get_chapter_name_by_id(g_host.cur_spine);
            chapter = wxString::Format(wxT("%d/%d"), g_host.cur_spine + 1, n);
            if (!name.empty()) chapter = wxString::FromUTF8(name) + wxT("  ") + chapter;
        }
        std::vector<wxString> segs;
        if (g_cfg.status_item_visible("progress") && g_host.doc_h > 1.0f) {
            const int vh = g_host.canvas ? std::max(1, g_host.canvas->GetClientSize().GetHeight()) : 1;
            const float avail = std::max(1.0f, g_host.doc_h - vh);
            // A4-1：全书进度 =（当前章序号 + 章内比例）/ spine 总数；章内比例沿用
            // 锚点/滚动同一口径。spine 未知（旧记录/非章册）时回落章内比例。
            const float ratio = avail > 1.0f
                ? std::clamp(g_host.scroll_y / avail, 0.0f, 1.0f) : 0.0f;
            const int n = static_cast<int>(g_host.book->get_spine().size());
            float whole = ratio;
            if (n > 0) whole = (g_host.cur_spine + ratio) / static_cast<float>(n);
            const int pct = static_cast<int>(std::clamp(whole, 0.0f, 1.0f) * 100.0f + 0.5f);
            segs.push_back(wxString::Format(wxT("%d%%"), pct));
        }
        if (g_cfg.status_item_visible("time") && g_recorder) {
            const int64_t sec = g_recorder->getBookTotalTime();
            const bool en = (g_cfg.ui_lang == 2);
            segs.push_back(wxString::FromUTF8(std::string(lang::tr("status.reading_time")).c_str()) +
                wxString::FromUTF8(sr_homepage::format_total_time(sec, !en)));
        }
        if (g_cfg.status_item_visible("font_size")) {
            segs.push_back(wxString::FromUTF8(std::string(lang::tr("status.font_size")).c_str()) +
                std::to_string(g_cfg.font_size));
        }
        if (g_cfg.status_item_visible("line_height")) {
            char lh[16]; std::snprintf(lh, sizeof(lh), "%.1f", g_cfg.line_height);
            segs.push_back(wxString::FromUTF8(std::string(lang::tr("status.line_height")).c_str()) +
                wxString::FromUTF8(lh));
        }
        if (g_cfg.status_item_visible("doc_width")) {
            segs.push_back(wxString::FromUTF8(std::string(lang::tr("status.doc_width")).c_str()) +
                std::to_string(g_cfg.document_width));
        }
        if (g_cfg.status_item_visible("zoom")) {
            segs.push_back(wxString::FromUTF8(std::string(lang::tr("status.doc_zoom")).c_str()) +
                wxString::Format(wxT("%.0f%%"), g_host.zoom * 100.0f));
        }
        if (pg_is_paged()) {
            segs.push_back(wxString::FromUTF8(std::string(lang::tr("status.page")).c_str()) +
                wxString::Format(wxT("%d/%d"), pg_current_page() + 1, pg_page_count()));
        }
        for (size_t i = 0; i < segs.size(); ++i) {
            if (!meta.empty()) meta += wxT("  ·  ");
            meta += segs[i];
        }
    }
    g_host.statusChapter->SetLabel(chapter);
    g_host.statusMeta->SetLabel(meta);
    if (g_host.statusSep) g_host.statusSep->Show(!meta.empty());
    apply_status_theme();
    apply_status_visibility();
}

// 原生滚动条位置/范围镜像：文档像素模型 scroll_y ∈ [0, doc_h - vh]。
static void sync_vscroll()
{
    if (!g_host.vscroll || !g_host.canvas) return;
    const int vh = std::max(1, g_host.canvas->GetClientSize().GetHeight());
    const int total = std::max(0, static_cast<int>(g_host.doc_h) - vh);
    const int pos = std::clamp(static_cast<int>(g_host.scroll_y), 0, total);
    g_host.vscroll->SetScrollbar(pos, vh, total, vh);
}

// 视图状态同步：原生滚动条镜像 + TOC 当前章回写 + 状态栏上下文（无书/主页清空）。
void sync_nav()
{
    if (!g_host.book || g_host.homeActive) {
        if (g_host.vscroll) g_host.vscroll->SetScrollbar(0, 1, 0, 1);
        if (g_host.toc) { g_host.suppressTocEvent = true; g_host.toc->UnselectAll(); g_host.suppressTocEvent = false; }
        update_status_context();
        return;
    }
    sync_vscroll();
    // TOC 回写当前章选中 + 滚到可见位置（程序化选择不触发 SEL_CHANGED 回环）。
    if (g_host.toc && g_host.cur_spine >= 0 &&
        g_host.cur_spine < static_cast<int>(g_host.tocIds.size())) {
        g_host.suppressTocEvent = true;
        g_host.toc->SelectItem(g_host.tocIds[g_host.cur_spine]);
        g_host.toc->EnsureVisible(g_host.tocIds[g_host.cur_spine]);
        g_host.suppressTocEvent = false;
    }
    update_status_context();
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
    sync_nav();
}

void page_delta(int delta) {
    if (!g_host.canvas) return;
    if (pg_is_paged()) {
        pg_goto_page(pg_current_page() + delta);
        return;
    }
    const int h = std::max(1, g_host.canvas->GetClientSize().GetHeight());
    scroll_by(delta * std::max(100, h - 40));
}

void zoom_delta(float factor) {
    g_host.zoom = std::clamp(g_host.zoom * factor, 0.25f, 5.0f);
    render_current_chapter();   // 重排以随动版心居中偏移
}

void zoom_reset() {
    g_host.zoom = 1.0f;
    render_current_chapter();
}

void font_size_delta(int delta) {
    g_cfg.font_size = std::clamp(g_cfg.font_size + delta, 8, 72);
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
        f << i << '\t' << g_host.tabPaths[i] << '\t'
          << g_host.tabScroll[i] << '\t' << "0\t0\t"
          << (i < g_host.tabLoaded.size() && g_host.tabLoaded[i] ? 1 : 0) << '\n';
    }
}

} // namespace

void attach_status_bar() { update_status_context(); }
void status_text(const std::string& utf8) { set_status_text(utf8); }
void attach_menu_bar(wxMenuBar* mb) { g_host.menubar = mb; }

bool is_book_loaded() { return static_cast<bool>(g_host.book); }

int tab_count() { return static_cast<int>(g_host.tabPaths.size()); }
int tab_active() { return g_host.activeTab; }

void set_theme_changed_sink(std::function<void()> sink)
{
    g_host.themeChanged = std::move(sink);
}

void notify_foreground(bool active)
{
    g_host.appActive = active;
    if (active) g_host.inactiveSinceUs = 0;
}

void open_file_dialog()
{
    wxFileDialog dlg(parent_frame(), L"打开书籍", wxEmptyString, wxEmptyString,
        L"支持的格式 (*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr)"
        L"|*.epub;*.mobi;*.azw;*.azw3;*.prc;*.djvu;*.txt;*.html;*.htm;*.xhtml;*.md;*.chm;*.cbz;*.cbr"
        L"|所有文件 (*.*)|*.*",
        wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() == wxID_OK) open_book(std::string(dlg.GetPath().utf8_str()));
}

void show_homepage()
{
    cancel_fullbook_impl();  // A1-1：回主页终止在扫的全书扫描
    g_host.book.reset();
    clear_selection();       // L1-b：回主页清空选区
    g_host.pendingFragment.clear();
    g_host.lastError.clear();
    for (wxWindow* w = g_host.canvas; w; w = w->GetParent()) {
        if (auto* frame = dynamic_cast<wxFrame*>(w)) {
            frame->SetTitle(wxString::FromUTF8(g_cfg.appName));
            break;
        }
    }
    render_current_chapter();
}

void open_find_bar()
{
    if (!g_host.findBar) return;
    obs::crumb("ui", "find bar opened");
    g_host.fbsModeFull = false;
    if (g_host.fbsMode) g_host.fbsMode->SetSelection(0);
    g_host.findBar->Show();
    g_host.findBar->Layout();
    position_find_float();
    if (g_host.findText) { g_host.findText->SetFocus(); g_host.findText->SelectAll(); }
}

void open_find_full()
{
    if (!g_host.findBar) return;
    g_host.fbsModeFull = true;
    if (g_host.fbsMode) g_host.fbsMode->SetSelection(1);
    g_host.findBar->Show();
    g_host.findBar->Layout();
    position_find_float();
    if (g_host.findText) { g_host.findText->SetFocus(); g_host.findText->SelectAll(); }
    start_fullbook_impl();
}

void close_find_bar() { close_find_bar_impl(); }
void find_next(bool forward) { find_next_impl(forward); }

// ---- A1-2：命令面板浮层公开入口 ----
void open_palette()
{
    if (!g_host.palettePanel) return;
    obs::crumb("ui", "palette opened");
    if (g_host.paletteText) g_host.paletteText->SetValue(wxEmptyString);
    refresh_palette_rows();
    g_host.palettePanel->Show();
    g_host.palettePanel->Layout();
    position_palette_float();
    if (g_host.paletteText) {
        g_host.paletteText->SetFocus();
        g_host.paletteText->SelectAll();
    }
}

void close_palette() { close_palette_impl(); }

void set_palette_executor(std::function<void(const palette::Entry&)> sink)
{
    g_host.paletteExecutor = std::move(sink);
}

// ---- 偏好设置（#39：Linux 对等接线；持久化与 Win 壳同源 g_cfg TOML） ----
// 状态栏可内联勾选字段（v2 实际出帧的子集）；顺序与设置页内联勾选行一致。
static const char* const kStatusItemKeys[] = {
    "progress", "current", "time", "font_size", "line_height", "doc_width", "zoom" };

void show_preferences_dialog(int initialPage)
{
    // v2 专项修整：页面/分组卡片/控件三层背景统一取 Theme token；标题加粗主文字、
    // 说明文字次要色弱化；标签列固定宽度、控件列统一规格宽度，严格网格对齐。
    const theme::ThemeTokens& pt = theme::current();
    wxDialog dlg(parent_frame(), wxID_ANY, tr_label("dlg.prefs.title"),
                 wxDefaultPosition, wxSize(520, -1));
    dlg.SetBackgroundColour(rgba8(pt.window_bg));
    auto* root = new wxBoxSizer(wxVERTICAL);
    auto* nb = new wxNotebook(&dlg, wxID_ANY);

    const int kLabelW = 150;   // 标签列固定宽（左缘对齐）
    const int kCtrlW  = 230;   // 控件列统一规格宽（不随内容伸缩）

    auto mk_title = [&](wxWindow* parent, const wxString& text) {
        auto* st = new wxStaticText(parent, wxID_ANY, text);
        wxFont f = st->GetFont(); f.SetWeight(wxFONTWEIGHT_BOLD); st->SetFont(f);
        st->SetForegroundColour(rgba8(pt.text_primary));
        return st;
    };
    auto mk_label = [&](wxWindow* parent, const char* key) {
        auto* st = new wxStaticText(parent, wxID_ANY, tr_label(key));
        st->SetForegroundColour(rgba8(pt.text_primary));
        st->SetMinSize(wxSize(kLabelW, -1));
        return st;
    };
    auto mk_hint = [&](wxWindow* parent, const char* key) {
        auto* st = new wxStaticText(parent, wxID_ANY, tr_label(key));
        st->SetForegroundColour(rgba8(pt.text_secondary));
        st->Wrap(460);
        return st;
    };
    // 两行网格行：标签左缘固定列对齐；控件统一宽、垂直居中、列内伸缩对齐。
    auto add_row = [&](wxFlexGridSizer* g, wxWindow* label, wxWindow* ctrl) {
        ctrl->SetMinSize(wxSize(kCtrlW, -1));
        ctrl->SetBackgroundColour(rgba8(pt.window_bg));
        g->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 2);
        g->Add(ctrl, 1, wxALIGN_CENTER_VERTICAL | wxEXPAND, 0);
    };
    // 分组：不垫底、不画框；组间间距 + 加粗 H2 标题表达层级（三层 token，零分类色块）。
    auto mk_card = [&](wxWindow* parent, const char* titleKey, wxFlexGridSizer*& gridOut) {
        auto* card = new wxPanel(parent, wxID_ANY);
        card->SetBackgroundColour(rgba8(pt.window_bg));
        auto* vb = new wxBoxSizer(wxVERTICAL);
        vb->Add(mk_title(card, tr_label(titleKey)), 0, wxLEFT | wxRIGHT | wxTOP, 10);
        auto* grid = new wxFlexGridSizer(2, 12, 12);
        grid->AddGrowableCol(1, 1);
        vb->Add(grid, 0, wxLEFT | wxRIGHT | wxBOTTOM | wxEXPAND, 10);
        card->SetSizer(vb);
        gridOut = grid;
        return card;
    };

    // ============ 页 1：排版阅读 ============
    auto* pageReading = new wxPanel(nb, wxID_ANY);
    pageReading->SetBackgroundColour(rgba8(pt.window_bg));
    auto* readBox = new wxBoxSizer(wxVERTICAL);
    wxFlexGridSizer* gRead = nullptr;

    auto* cardType = mk_card(pageReading, "dlg.prefs.section.type_size", gRead);

    auto* spinFont = new wxSpinCtrl(cardType, wxID_ANY, std::to_string(g_cfg.font_size),
        wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 8, 72, g_cfg.font_size);
    add_row(gRead, mk_label(cardType, "dlg.prefs.font_size"), spinFont);

    auto* spinLine = new wxSpinCtrlDouble(cardType, wxID_ANY, wxEmptyString,
        wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 1.0, 3.0, g_cfg.line_height, 0.1);
    spinLine->SetIncrement(0.1);
    add_row(gRead, mk_label(cardType, "dlg.prefs.line_height"), spinLine);

    auto* spinPara = new wxSpinCtrl(cardType, wxID_ANY,
        std::to_string(g_cfg.paragraph_spacing_px),
        wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 0, 40, g_cfg.paragraph_spacing_px);
    add_row(gRead, mk_label(cardType, "dlg.prefs.para_space"), spinPara);

    auto* spinIndent = new wxSpinCtrlDouble(cardType, wxID_ANY, wxEmptyString,
        wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 0.0, 4.0,
        g_cfg.first_line_indent_em, 0.5);
    spinIndent->SetIncrement(0.5);
    add_row(gRead, mk_label(cardType, "dlg.prefs.indent"), spinIndent);

    const wxString widthModes[2] = {
        tr_label("dlg.prefs.width_mode_follow"),
        tr_label("dlg.prefs.width_mode_fixed") };
    auto* widthMode = new wxChoice(cardType, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                    2, widthModes);
    widthMode->SetSelection(g_cfg.width_mode == 0 ? 0 : 1);
    add_row(gRead, mk_label(cardType, "dlg.prefs.width_mode"), widthMode);
    readBox->Add(cardType, 0, wxALL | wxEXPAND, 8);

    auto* cardFont = new wxPanel(pageReading, wxID_ANY);
    cardFont->SetBackgroundColour(rgba8(pt.window_bg));
    auto* vFont = new wxBoxSizer(wxVERTICAL);
    vFont->Add(mk_title(cardFont, tr_label("dlg.prefs.section.font")), 0, wxLEFT | wxRIGHT | wxTOP, 10);

    auto* chkJustify = new wxCheckBox(cardFont, wxID_ANY, tr_label("dlg.prefs.justify"));
    chkJustify->SetValue(g_cfg.text_align_justify);
    chkJustify->SetForegroundColour(rgba8(pt.text_primary));
    auto* chkSizeOverride = new wxCheckBox(cardFont, wxID_ANY, tr_label("dlg.prefs.override_size"));
    chkSizeOverride->SetValue(g_cfg.body_font_override);
    chkSizeOverride->SetForegroundColour(rgba8(pt.text_primary));
    auto* chkFamilyOverride = new wxCheckBox(cardFont, wxID_ANY, tr_label("dlg.prefs.override_font"));
    chkFamilyOverride->SetValue(g_cfg.body_font_family_override);
    chkFamilyOverride->SetForegroundColour(rgba8(pt.text_primary));

    auto* familyRow = new wxBoxSizer(wxHORIZONTAL);
    auto* btnFamily = new wxButton(cardFont, wxID_ANY, tr_label("dlg.prefs.choose_family"));
    btnFamily->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { show_font_dialog(); });
    familyRow->Add(btnFamily, 0, wxALIGN_CENTER_VERTICAL);

    vFont->Add(chkJustify, 0, wxLEFT | wxRIGHT, 10);
    vFont->Add(chkSizeOverride, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    vFont->Add(chkFamilyOverride, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    vFont->Add(familyRow, 0, wxALL, 10);
    cardFont->SetSizer(vFont);
    readBox->Add(cardFont, 0, wxALL | wxEXPAND, 8);
    pageReading->SetSizer(readBox);

    // ============ 页 2：外观与面板 ============
    auto* pageAppearance = new wxPanel(nb, wxID_ANY);
    pageAppearance->SetBackgroundColour(rgba8(pt.window_bg));
    auto* appBox = new wxBoxSizer(wxVERTICAL);

    // 高频项前置：面板显隐卡片。
    auto* cardPanel = new wxPanel(pageAppearance, wxID_ANY);
    cardPanel->SetBackgroundColour(rgba8(pt.window_bg));
    auto* vPanel = new wxBoxSizer(wxVERTICAL);
    vPanel->Add(mk_title(cardPanel, tr_label("dlg.prefs.section.panel")), 0, wxLEFT | wxRIGHT | wxTOP, 10);

    auto* chkToc = new wxCheckBox(cardPanel, wxID_ANY, tr_label("dlg.prefs.show_toc"));
    chkToc->SetValue(g_cfg.displayTOC);
    chkToc->SetForegroundColour(rgba8(pt.text_primary));
    auto* chkStatus = new wxCheckBox(cardPanel, wxID_ANY, tr_label("dlg.prefs.show_statusbar"));
    chkStatus->SetValue(g_cfg.displayStatusBar);
    chkStatus->SetForegroundColour(rgba8(pt.text_primary));
    auto* chkScroll = new wxCheckBox(cardPanel, wxID_ANY, tr_label("dlg.prefs.show_scrollbar"));
    chkScroll->SetValue(g_cfg.displayScrollBar);
    chkScroll->SetForegroundColour(rgba8(pt.text_primary));
    auto* chkMenu = new wxCheckBox(cardPanel, wxID_ANY, tr_label("menu.view.menubar"));
    chkMenu->SetValue(g_cfg.displayMenuBar);
    chkMenu->SetForegroundColour(rgba8(pt.text_primary));

    auto* panelGrid = new wxFlexGridSizer(2, 8, 12);
    panelGrid->AddGrowableCol(0, 1);
    panelGrid->AddGrowableCol(1, 1);
    panelGrid->Add(chkToc, 0, wxALL, 4);
    panelGrid->Add(chkStatus, 0, wxALL, 4);
    panelGrid->Add(chkScroll, 0, wxALL, 4);
    panelGrid->Add(chkMenu, 0, wxALL, 4);
    vPanel->Add(panelGrid, 0, wxLEFT | wxRIGHT, 10);

    // 状态栏字段内联勾选（二级弹窗已退役）：主开关以下直接列出可出帧字段。
    auto* statusItemsTitle = new wxStaticText(cardPanel, wxID_ANY, tr_label("dlg.prefs.statusbar_items"));
    {
        wxFont f = statusItemsTitle->GetFont(); f.SetWeight(wxFONTWEIGHT_BOLD);
        statusItemsTitle->SetFont(f);
        statusItemsTitle->SetForegroundColour(rgba8(pt.text_primary));
    }
    vPanel->Add(statusItemsTitle, 0, wxLEFT | wxRIGHT | wxTOP, 10);
    auto* itemGrid = new wxFlexGridSizer(2, 8, 12);
    itemGrid->AddGrowableCol(0, 1);
    itemGrid->AddGrowableCol(1, 1);
    std::vector<wxCheckBox*> chkStatusItems;
    for (const char* k : kStatusItemKeys) {
        const std::string item_key = std::string("status.item.") + k;
        auto* cb = new wxCheckBox(cardPanel, wxID_ANY,
            wxString::FromUTF8(std::string(lang::tr(item_key.c_str())).c_str()));
        cb->SetValue(g_cfg.status_item_visible(k));
        cb->SetForegroundColour(rgba8(pt.text_primary));
        chkStatusItems.push_back(cb);
        itemGrid->Add(cb, 0, wxALL, 4);
    }
    vPanel->Add(itemGrid, 0, wxLEFT | wxRIGHT | wxBOTTOM | wxEXPAND, 10);
    cardPanel->SetSizer(vPanel);
    appBox->Add(cardPanel, 0, wxALL | wxEXPAND, 8);

    // 主题卡片。
    wxFlexGridSizer* gTheme = nullptr;
    auto* cardTheme = mk_card(pageAppearance, "dlg.prefs.section.theme", gTheme);
    const wxString themes[5] = { L"白天", L"棕褐", L"夜间", L"豆沙绿", L"高对比" };
    auto* comboTheme = new wxChoice(cardTheme, wxID_ANY, wxDefaultPosition, wxDefaultSize, 5, themes);
    comboTheme->SetSelection(std::clamp(g_cfg.theme_id, 0, 4));
    add_row(gTheme, mk_label(cardTheme, "dlg.prefs.theme"), comboTheme);
    appBox->Add(cardTheme, 0, wxALL | wxEXPAND, 8);

    // 背景图片卡片。
    wxFlexGridSizer* gBg = nullptr;
    auto* cardBg = mk_card(pageAppearance, "dlg.prefs.section.background", gBg);
    auto* bgPicker = new wxFilePickerCtrl(cardBg, wxID_ANY,
        wxString::FromUTF8(g_cfg.bg_image_path),
        tr_label("dlg.prefs.bg_image"),
        "图片文件 (*.png;*.jpg;*.jpeg;*.bmp;*.gif)|*.png;*.jpg;*.jpeg;*.bmp;*.gif|所有文件 (*.*)|*.*",
        wxDefaultPosition, wxDefaultSize,
        wxFLP_DEFAULT_STYLE | wxFLP_USE_TEXTCTRL);
    add_row(gBg, mk_label(cardBg, "dlg.prefs.bg_image"), bgPicker);

    const wxString bgModes[3] = {
        tr_label("dlg.prefs.bg_mode_tile"), tr_label("dlg.prefs.bg_mode_stretch"),
        tr_label("dlg.prefs.bg_mode_center") };
    auto* bgMode = new wxChoice(cardBg, wxID_ANY, wxDefaultPosition, wxDefaultSize, 3, bgModes);
    bgMode->SetSelection(std::clamp(g_cfg.bg_image_mode, 0, 2));
    add_row(gBg, mk_label(cardBg, "dlg.prefs.bg_mode"), bgMode);

    auto* sliderDim = new wxSlider(cardBg, wxID_ANY,
        static_cast<int>(std::clamp(g_cfg.bg_image_dim, 0.0f, 1.0f) * 100.0f + 0.5f),
        0, 100, wxDefaultPosition, wxDefaultSize, wxSL_HORIZONTAL | wxSL_LABELS);
    add_row(gBg, mk_label(cardBg, "dlg.prefs.bg_dim"), sliderDim);
    static_cast<wxBoxSizer*>(cardBg->GetSizer())->Add(
        mk_hint(cardBg, "dlg.prefs.bg_hint"), 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    appBox->Add(cardBg, 0, wxALL | wxEXPAND, 8);

    // 数学公式渲染卡片：live=quickjs+KaTeX 实时（遗留占位，当前未通）；static=MathML
    // 子集自有栅格位图（默认可用路径）。切换后随保存重排当前页。
    wxFlexGridSizer* gMath = nullptr;
    auto* cardMath = mk_card(pageAppearance, "dlg.prefs.section.math", gMath);
    const wxString mathModes[2] = {
        tr_label("dlg.prefs.math_render_live"),
        tr_label("dlg.prefs.math_render_static") };
    auto* mathRender = new wxChoice(cardMath, wxID_ANY, wxDefaultPosition, wxDefaultSize, 2, mathModes);
    mathRender->SetSelection(g_cfg.math_render == "live" ? 0 : 1);
    add_row(gMath, mk_label(cardMath, "dlg.prefs.math_render"), mathRender);
    appBox->Add(cardMath, 0, wxALL | wxEXPAND, 8);

    pageAppearance->SetSizer(appBox);

    // ============ 页 3：数据与会话 ============
    auto* pageData = new wxPanel(nb, wxID_ANY);
    pageData->SetBackgroundColour(rgba8(pt.window_bg));
    auto* dataBox = new wxBoxSizer(wxVERTICAL);
    wxFlexGridSizer* gData = nullptr;
    auto* cardData = mk_card(pageData, "dlg.prefs.section.storage", gData);
    auto* dirPicker = new wxDirPickerCtrl(cardData, wxID_ANY,
        wxString::FromUTF8(g_cfg.data_dir),
        tr_label("dlg.prefs.data_dir"),
        wxDefaultPosition, wxDefaultSize,
        wxDIRP_DEFAULT_STYLE | wxDIRP_USE_TEXTCTRL);
    add_row(gData, mk_label(cardData, "dlg.prefs.data_dir"), dirPicker);
    auto* chkRestore = new wxCheckBox(cardData, wxID_ANY, tr_label("dlg.prefs.restore_tabs"));
    chkRestore->SetValue(g_cfg.restore_last_tabs);
    chkRestore->SetForegroundColour(rgba8(pt.text_primary));
    static_cast<wxBoxSizer*>(cardData->GetSizer())->Add(chkRestore, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    static_cast<wxBoxSizer*>(cardData->GetSizer())->Add(
        mk_hint(cardData, "dlg.prefs.data_dir_hint"), 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    dataBox->Add(cardData, 0, wxALL | wxEXPAND, 8);
    pageData->SetSizer(dataBox);

    // ============ 页 4：快捷键（A4-9：默认表 + g_cfg.keys 覆盖） ============
    auto* pageKeys = new wxPanel(nb, wxID_ANY);
    pageKeys->SetBackgroundColour(rgba8(pt.window_bg));
    auto* keysBox = new wxBoxSizer(wxVERTICAL);
    wxFlexGridSizer* gKeysGrid = nullptr;
    auto* cardKeys = mk_card(pageKeys, "dlg.prefs.section.keys", gKeysGrid);
    std::vector<wxTextCtrl*> keyCtrls;
    keyCtrls.resize(accel::count());
    for (std::size_t i = 0; i < accel::count(); ++i) {
        const auto& d = accel::table()[i];
        const auto it = g_cfg.keys.find(d.key);
        const std::string gesture = (it != g_cfg.keys.end()) ? it->second : std::string(d.def);
        auto* tc = new wxTextCtrl(cardKeys, wxID_ANY, wxString::FromUTF8(gesture));
        tc->SetHint(L"Ctrl+Shift+...");
        keyCtrls[i] = tc;
        add_row(gKeysGrid, mk_label(cardKeys, d.labelKey), tc);
    }
    auto* keysConflict = new wxStaticText(cardKeys, wxID_ANY, wxEmptyString);
    keysConflict->SetForegroundColour(wxColour(196, 60, 60));
    static_cast<wxBoxSizer*>(cardKeys->GetSizer())->Add(
        mk_hint(cardKeys, "dlg.prefs.keys_hint"), 0, wxLEFT | wxRIGHT | wxTOP, 10);
    auto* btnResetKeys = new wxButton(cardKeys, wxID_ANY, tr_label("dlg.prefs.keys_reset"));
    btnResetKeys->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        for (std::size_t i = 0; i < accel::count(); ++i)
            keyCtrls[i]->SetValue(wxString::FromUTF8(accel::table()[i].def));
        keysConflict->SetLabel(wxEmptyString);
    });
    static_cast<wxBoxSizer*>(cardKeys->GetSizer())->Add(
        btnResetKeys, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    static_cast<wxBoxSizer*>(cardKeys->GetSizer())->Add(
        keysConflict, 0, wxLEFT | wxRIGHT | wxTOP, 6);
    keysBox->Add(cardKeys, 0, wxALL | wxEXPAND, 8);
    pageKeys->SetSizer(keysBox);

    nb->AddPage(pageReading, tr_label("dlg.prefs.tab.reading"));
    nb->AddPage(pageAppearance, tr_label("dlg.prefs.tab.appearance"));
    nb->AddPage(pageData, tr_label("dlg.prefs.tab.data"));
    nb->AddPage(pageKeys, tr_label("dlg.prefs.tab.keys"));
    nb->SetSelection(std::clamp(initialPage, 0, 3));

    root->Add(nb, 1, wxALL | wxEXPAND, 10);
    auto* btns = dlg.CreateButtonSizer(wxOK | wxCANCEL);
    root->Add(btns, 0, wxALL | wxEXPAND, 10);
    dlg.SetSizer(root);
    dlg.Fit();

    // A4-9：OK 前校验——手势可解析 + 归一化签名（修饰键 + 键码）不重复；
    // 失败则阻止关闭并在页内标红提示。
    if (auto* okBtn = dynamic_cast<wxButton*>(dlg.FindWindowById(wxID_OK))) {
        okBtn->Bind(wxEVT_BUTTON, [&](wxCommandEvent& e) {
            std::map<std::string, bool> seen;
            bool bad = false;
            for (std::size_t i = 0; i < accel::count() && !bad; ++i) {
                const std::string raw(keyCtrls[i]->GetValue().utf8_str());
                if (raw.empty()) continue;
                std::vector<cmds::KeyGesture> gs;
                if (!cmds::parse_gestures(raw, gs)) { bad = true; break; }
                for (const auto& g : gs) {
                    std::string sig;
                    sig += g.ctrl ? "C" : "-";
                    sig += g.shift ? "S" : "-";
                    sig += g.alt ? "A" : "-";
                    sig += ":" + std::to_string(g.key);
                    if (seen.count(sig)) { bad = true; break; }
                    seen[sig] = true;
                }
            }
            if (bad) {
                keysConflict->SetLabel(tr_label("dlg.prefs.keys_conflict"));
                e.Skip(false);
                return;
            }
            e.Skip(true);
        });
    }

    if (dlg.ShowModal() != wxID_OK) return;

    g_cfg.font_size = spinFont->GetValue();
    g_cfg.line_height = static_cast<float>(spinLine->GetValue());
    g_cfg.paragraph_spacing_px = spinPara->GetValue();
    g_cfg.first_line_indent_em = static_cast<float>(spinIndent->GetValue());
    g_cfg.text_align_justify = chkJustify->GetValue();
    g_cfg.body_font_override = chkSizeOverride->GetValue();
    g_cfg.body_font_family_override = chkFamilyOverride->GetValue();
    theme::apply(comboTheme->GetSelection());
    g_cfg.displayTOC = chkToc->GetValue();
    g_cfg.displayStatusBar = chkStatus->GetValue();
    g_cfg.displayScrollBar = chkScroll->GetValue();
    g_cfg.displayMenuBar = chkMenu->GetValue();
    for (size_t i = 0; i < chkStatusItems.size(); ++i)
        g_cfg.statusbar_items[kStatusItemKeys[i]] = chkStatusItems[i]->GetValue() ? 1 : 0;
    g_cfg.restore_last_tabs = chkRestore->GetValue();

    // N3：背景图设置（空路径 = 清除背景图；模式 0/1/2；压暗系数 0..1）。
    g_cfg.bg_image_path = std::string(bgPicker->GetPath().utf8_str());
    g_cfg.bg_image_mode = bgMode->GetSelection();
    g_cfg.bg_image_dim = sliderDim->GetValue() / 100.0f;
    g_cfg.math_render = mathRender->GetSelection() == 0 ? "live" : "static";
    g_cfg.width_mode = widthMode->GetSelection() == 0 ? 0 : 1;

    // P5：数据目录变更——先探测可写性；无效/不可写则回退旧值并状态栏提示，不持久化坏路径。
    // A4-2：有效切换时把旧目录记录文件安全复制到新目录（不移动、不覆盖；下次启动生效）。
    const std::string prevDir = g_cfg.data_dir;
    const std::string prevEffective = resolve_data_dir();
    const std::string chosen(dirPicker->GetPath().utf8_str());
    bool fellBack = false;
    g_cfg.data_dir = chosen;
    const std::string newEffective = resolve_data_dir(&fellBack);
    if (fellBack) {
        g_cfg.data_dir = prevDir;
        set_status_text(std::string(lang::tr("dlg.prefs.data_dir_invalid")));
    } else {
        copy_record_files(prevEffective, newEffective);
    }

    // A4-9：快捷键回写——等于默认则清除覆盖项；空串 = 禁用该项。
    for (std::size_t i = 0; i < accel::count(); ++i) {
        const auto& d = accel::table()[i];
        const std::string val(keyCtrls[i]->GetValue().utf8_str());
        if (val == d.def) g_cfg.keys.erase(d.key);
        else g_cfg.keys[d.key] = val;
    }

    g_cfg.save_global();

    apply_toc_visibility();
    if (g_host.menubar) g_host.menubar->Show(g_cfg.displayMenuBar);
    apply_status_visibility();
    if (g_host.canvasWrap) g_host.canvasWrap->Layout();
    render_current_chapter();

    // N1：通知壳层按新主题同步 wx 应用外观（标题栏/菜单栏/对话框等 wx 自带控件）。
    if (g_host.themeChanged) g_host.themeChanged();
}

// ---- B8：字体族选择对话框（wx 中性枚举 + 实时预览；选中族落 g_cfg.font_name 持久化） ----
void show_font_dialog()
{
    // wx 中性枚举 API：MSW 走 EnumFontFamilies，GTK 走 fontconfig/pango；两平台同源。
    wxFontEnumerator enumerator;
    wxArrayString faces = enumerator.GetFacenames();
    {
        // 去重 + 排序：两平台枚举顺序不一致，排序后列表稳定，便于目检与对照。
        std::set<wxString> uniq(faces.begin(), faces.end());
        faces.assign(uniq.begin(), uniq.end());
        faces.Sort();
    }

    // 当前族预选：先精确匹配 g_cfg.font_name，再大小写不敏感匹配；落空再试默认族。
    auto find_face = [&faces](const wxString& want) -> int {
        if (want.IsEmpty()) return wxNOT_FOUND;
        int exact = faces.Index(want, true);
        if (exact != wxNOT_FOUND) return exact;
        const wxString wantLow = want.Lower();
        for (size_t i = 0; i < faces.size(); ++i)
            if (faces[i].Lower() == wantLow) return static_cast<int>(i);
        return wxNOT_FOUND;
    };
    int sel = find_face(wxString::FromUTF8(g_cfg.font_name));
    if (sel == wxNOT_FOUND) sel = find_face(wxString::FromUTF8(g_cfg.default_font_name));
    const wxArrayString allFaces = faces;

    wxDialog dlg(parent_frame(), wxID_ANY,
        wxString::FromUTF8(std::string(lang::tr("dlg.font.caption")).c_str()),
        wxDefaultPosition, wxSize(440, 480));
    dlg.SetBackgroundColour(rgba8(theme::current().window_bg));
    auto* root = new wxBoxSizer(wxVERTICAL);

    auto* filter = new wxTextCtrl(&dlg, wxID_ANY, wxEmptyString,
                                  wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
    filter->SetHint(tr_label("dlg.font.search"));
    root->Add(filter, 0, wxALL | wxEXPAND, 10);

    root->Add(new wxStaticText(&dlg, wxID_ANY,
        wxString::FromUTF8(std::string(lang::tr("dlg.font.available")).c_str())),
        0, wxLEFT | wxRIGHT, 10);

    auto* list = new wxListBox(&dlg, wxID_ANY, wxDefaultPosition, wxSize(400, 240), faces);
    if (sel >= 0) list->SetSelection(sel);
    root->Add(list, 1, wxLEFT | wxRIGHT | wxEXPAND, 10);

    // v2：按输入子串过滤（大小写不敏感）；过滤后保留当前选中族（若仍在结果集）。
    auto refresh_filter = [list, allFaces, filter]() {
        const wxString q = filter->GetValue().Lower();
        wxArrayString filtered;
        for (const auto& f : allFaces)
            if (q.IsEmpty() || f.Lower().Contains(q)) filtered.push_back(f);
        const wxString keep = list->GetSelection() >= 0 ? list->GetString(list->GetSelection()) : wxString();
        list->Set(filtered);
        if (!keep.IsEmpty()) {
            const int k = filtered.Index(keep, true);
            if (k != wxNOT_FOUND) list->SetSelection(k);
        }
    };
    filter->Bind(wxEVT_TEXT, [refresh_filter](wxCommandEvent&) { refresh_filter(); });

    auto* preview = new wxStaticText(&dlg, wxID_ANY,
        wxString::FromUTF8(std::string(lang::tr("dlg.font.preview_text")).c_str()),
        wxDefaultPosition, wxSize(400, 64), wxALIGN_CENTER);
    preview->SetMinSize(wxSize(400, 64));
    root->Add(preview, 0, wxALL | wxEXPAND, 10);

    // 覆盖开关沿用 legacy 语义：勾选后忽略书内字体族，强制使用所选系统族。
    auto* chkOverride = new wxCheckBox(&dlg, wxID_ANY,
        wxString::FromUTF8(std::string(lang::tr("dlg.prefs.override_font")).c_str()));
    chkOverride->SetValue(g_cfg.body_font_family_override);
    root->Add(chkOverride, 0, wxLEFT | wxRIGHT, 10);

    auto apply_preview = [list, preview]() {
        const int i = list->GetSelection();
        if (i < 0) return;
        wxFont f(14, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL,
                 false, list->GetString(i));
        if (f.IsOk()) preview->SetFont(f);
        preview->Refresh(false);
    };
    list->Bind(wxEVT_LISTBOX, [apply_preview](wxCommandEvent&) { apply_preview(); });
    apply_preview();

    auto* btns = dlg.CreateButtonSizer(wxOK | wxCANCEL);
    root->Add(btns, 0, wxALL | wxEXPAND, 10);
    dlg.SetSizer(root);
    dlg.Fit();

    if (dlg.ShowModal() != wxID_OK) return;
    const int i = list->GetSelection();
    if (i < 0) return;

    g_cfg.font_name = std::string(list->GetString(i).utf8_str());
    g_cfg.body_font_family_override = chkOverride->GetValue();
    g_cfg.save_global();
    // 走既有重排链路：render_current_chapter 重建文档（缓存身份键含族名/覆盖位），
    // 字体度量经既有 on_font_face/@font-face 别名通道与 DPI 栅格化管线生效。
    render_current_chapter();
}

// ---- 阅读统计（#6/#7：汇总 + 近 7 日柱状图 + Top10 占比条，wxDC 双平台同源自绘） ----

// P5：微秒时间戳 → "YYYY-MM-DD"（本地时区）；未知/非法返回空串。
static std::string stats_date_ymd(int64_t us)
{
    if (us <= 0) return {};
    const time_t secs = static_cast<time_t>(us / 1000000);
    struct tm ltm {};
    if (!localtime_port(secs, ltm)) return {};
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  ltm.tm_year + 1900, ltm.tm_mon + 1, ltm.tm_mday);
    return buf;
}

// P5：把统计数据面映射为中性 CSV 报表（导出按钮与测试钩子共用同一拼装路径）。
static stats_csv::Report build_csv_report(const StatsData& data)
{
    stats_csv::Report rep;
    const time_t now = static_cast<time_t>(stats_now_us() / 1000000);
    struct tm nowLt {};
    char gen[48]{};
    if (localtime_port(now, nowLt))
        std::snprintf(gen, sizeof(gen), "%04d-%02d-%02d %02d:%02d:%02d",
            nowLt.tm_year + 1900, nowLt.tm_mon + 1, nowLt.tm_mday,
            nowLt.tm_hour, nowLt.tm_min, nowLt.tm_sec);
    rep.generatedAt = gen;
    rep.totalSec     = data.totalSec;
    rep.todaySec     = data.todaySec;
    rep.weekTotalSec = data.weekTotalSec;
    rep.monthSec     = data.monthSec;
    rep.streak       = data.streak;
    rep.bookCount    = data.bookCount;
    rep.activeDays   = data.weekActiveDays;
    rep.dayAvgSec    = data.dayAvgSec;
    rep.longestSessionSec = data.longestSessionSec;

    for (const auto& b : data.books) {
        stats_csv::BookRow br;
        br.title      = b.title;
        br.author     = b.author;
        br.path       = b.path;
        br.totalSec   = b.totalSec;
        br.openCount  = b.openCount;
        br.totalWords = b.totalWords;
        br.sessions   = b.sessionCount;
        br.avgSessionSec = b.avgSessionSec;
        br.lastRead   = stats_date_ymd(b.lastOpenUs);
        rep.books.push_back(std::move(br));
    }
    for (int i = 0; i < 7; ++i) {
        stats_csv::DayRow dr;
        // day7Num 为本地日序号（epoch day），还原为微秒时间戳再格式化日期。
        dr.date = stats_date_ymd(static_cast<int64_t>(data.day7Num[i]) * 86400LL * 1000000LL);
        dr.sec  = static_cast<int64_t>(data.day7Sec[i] + 0.5);
        rep.days.push_back(std::move(dr));
    }
    return rep;
}

// P5：导出阅读统计 CSV（UTF-8 BOM + CRLF + RFC4180 转义；空数据仍落表头不崩）。
static void export_stats_csv(const StatsData& data)
{
    const stats_csv::Report rep = build_csv_report(data);
    const time_t now = static_cast<time_t>(stats_now_us() / 1000000);
    struct tm nowLt {};
    if (!localtime_port(now, nowLt)) { /* gen 时间失败沿用空串 */ }

    char name[64]{};
    std::snprintf(name, sizeof(name), "reading-stats-%04d%02d%02d_%02d%02d%02d.csv",
        nowLt.tm_year + 1900, nowLt.tm_mon + 1, nowLt.tm_mday,
        nowLt.tm_hour, nowLt.tm_min, nowLt.tm_sec);

    wxFileDialog dlg(parent_frame(),
        wxString::FromUTF8(std::string(lang::tr("stats.export.csv.title")).c_str()),
        wxEmptyString, wxString::FromUTF8(name),
        wxString::FromUTF8(std::string(lang::tr("stats.export.csv.filter")).c_str()),
        wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dlg.ShowModal() != wxID_OK) return;

    const std::string path8(dlg.GetPath().utf8_str());
    FILE* f = plat::fopen_utf8(path8, "wb");
    if (!f) { set_status_text(std::string(lang::tr("stats.export.csv.fail"))); return; }
    const std::string csv = stats_csv::build_report(rep);
    const bool ok = std::fwrite(csv.data(), 1, csv.size(), f) == csv.size();
    std::fclose(f);
    if (ok) {
        char msg[640]{};
        std::snprintf(msg, sizeof(msg), lang::tr("stats.export.csv.ok"), path8.c_str());
        set_status_text(msg);
    } else {
        set_status_text(std::string(lang::tr("stats.export.csv.fail")));
    }
}

void show_stats_dialog(int initialPage)
{
    StatsData data;
    stats_load(data);

    const theme::ThemeTokens& tt = theme::current();
    wxDialog dlg(parent_frame(), wxID_ANY,
                 wxString::FromUTF8(std::string(lang::tr("stats.title")).c_str()),
                 wxDefaultPosition, wxSize(800, 600));
    dlg.SetBackgroundColour(rgba8(tt.window_bg));
    auto* root = new wxBoxSizer(wxVERTICAL);

    // 数据摘要：值主文字加粗 / 标签次要文字，裸块 + 间距分组，不垫底（三层 token）。
    auto make_card = [&](wxWindow* parent, const char* labelKey, const wxString& value) {
        auto* p = new wxPanel(parent, wxID_ANY);
        p->SetBackgroundColour(rgba8(tt.window_bg));
        auto* vb = new wxBoxSizer(wxVERTICAL);
        auto* v = new wxStaticText(p, wxID_ANY, value);
        v->SetFont(v->GetFont().Bold());
        v->SetForegroundColour(rgba8(tt.text_primary));
        auto* l = new wxStaticText(p, wxID_ANY, tr_label(labelKey));
        l->SetForegroundColour(rgba8(tt.text_secondary));
        vb->Add(v, 0, wxALL, 4);
        vb->Add(l, 0, wxLEFT | wxRIGHT | wxBOTTOM, 4);
        p->SetSizer(vb);
        return p;
    };

    auto* nb = new wxNotebook(&dlg, wxID_ANY);
    nb->SetBackgroundColour(rgba8(tt.window_bg));

    // ============ 页 1：概览（汇总卡片 + 近 7 日柱图 + 近 30 天趋势） ============
    auto* p1 = new wxPanel(nb, wxID_ANY);
    p1->SetBackgroundColour(rgba8(tt.window_bg));
    auto* v1 = new wxBoxSizer(wxVERTICAL);

    auto* cardGrid = new wxFlexGridSizer(4, 10, 10);
    for (int c = 0; c < 4; ++c) cardGrid->AddGrowableCol(c, 1);
    cardGrid->Add(make_card(p1, "stats.summary.total",
        wxString::FromUTF8(stats_fmt_duration(data.totalSec).c_str())));
    cardGrid->Add(make_card(p1, "stats.summary.today",
        wxString::FromUTF8(stats_fmt_duration(data.todaySec).c_str())));
    cardGrid->Add(make_card(p1, "stats.summary.week_total",
        wxString::FromUTF8(stats_fmt_duration(data.weekTotalSec).c_str())));
    cardGrid->Add(make_card(p1, "stats.summary.month",
        wxString::FromUTF8(stats_fmt_duration(data.monthSec).c_str())));
    cardGrid->Add(make_card(p1, "stats.summary.streak",
        wxString::Format(wxT("%d"), data.streak) + tr_label("stats.summary.streak_unit")));
    cardGrid->Add(make_card(p1, "stats.summary.daily_avg",
        wxString::FromUTF8(stats_fmt_duration(data.dayAvgSec).c_str())));
    cardGrid->Add(make_card(p1, "stats.summary.books_count",
        wxString::Format(wxT("%d"), data.bookCount)));
    cardGrid->Add(make_card(p1, "stats.summary.longest",
        wxString::FromUTF8(stats_fmt_duration(data.longestSessionSec).c_str())));
    v1->Add(cardGrid, 0, wxALL | wxEXPAND, 10);

    auto* chart = new StatsChartPanel(p1);
    chart->SetData(&data);
    chart->SetMinSize(wxSize(680, 180));
    auto* chartBox = new wxStaticBoxSizer(wxVERTICAL, p1, tr_label("stats.chart.title"));
    chartBox->Add(chart, 1, wxEXPAND | wxALL, 6);
    v1->Add(chartBox, 0, wxLEFT | wxRIGHT | wxTOP | wxEXPAND, 10);

    auto* trend = new StatsTrendPanel(p1);
    trend->SetData(&data);
    trend->SetMinSize(wxSize(680, 160));
    auto* trendBox = new wxStaticBoxSizer(wxVERTICAL, p1, tr_label("stats.trend.title"));
    trendBox->Add(trend, 1, wxEXPAND | wxALL, 6);
    v1->Add(trendBox, 0, wxLEFT | wxRIGHT | wxBOTTOM | wxEXPAND, 10);
    p1->SetSizer(v1);
    nb->AddPage(p1, tr_label("stats.tab.overview"));

    // ============ 页 2：书目排行（时长 / 占比 / 开书次数 / 均单次 / 最后阅读） ============
    auto* p2 = new wxPanel(nb, wxID_ANY);
    p2->SetBackgroundColour(rgba8(tt.window_bg));
    auto* v2 = new wxBoxSizer(wxVERTICAL);
    auto* books = new StatsBookList(p2);
    books->SetData(&data);
    books->SetMinSize(wxSize(680, 360));
    auto* booksBox = new wxStaticBoxSizer(wxVERTICAL, p2, tr_label("stats.books.title"));
    booksBox->Add(books, 1, wxEXPAND | wxALL, 6);
    v2->Add(booksBox, 1, wxALL | wxEXPAND, 10);
    p2->SetSizer(v2);
    nb->AddPage(p2, tr_label("stats.tab.books"));

    // ============ 页 3：日历 / 行为（阅读日历热力图 + 24h 时段分布） ============
    auto* p3 = new wxPanel(nb, wxID_ANY);
    p3->SetBackgroundColour(rgba8(tt.window_bg));
    auto* v3 = new wxBoxSizer(wxVERTICAL);
    auto* heat = new StatsHeatPanel(p3);
    heat->SetData(&data);
    heat->SetMinSize(wxSize(680, 170));
    auto* heatBox = new wxStaticBoxSizer(wxVERTICAL, p3, tr_label("stats.heat.title"));
    heatBox->Add(heat, 1, wxEXPAND | wxALL, 6);
    v3->Add(heatBox, 0, wxALL | wxEXPAND, 10);
    auto* hour = new StatsHourPanel(p3);
    hour->SetData(&data);
    hour->SetMinSize(wxSize(680, 150));
    auto* hourBox = new wxStaticBoxSizer(wxVERTICAL, p3, tr_label("stats.hour.title"));
    hourBox->Add(hour, 1, wxEXPAND | wxALL, 6);
    v3->Add(hourBox, 0, wxLEFT | wxRIGHT | wxBOTTOM | wxEXPAND, 10);
    p3->SetSizer(v3);
    nb->AddPage(p3, tr_label("stats.tab.calendar"));
    nb->SetSelection(std::clamp(initialPage, 0, 2));

    root->Add(nb, 1, wxALL | wxEXPAND, 10);

    // CSV 导出按钮与 OK 并列。
    auto* btnCsv = new wxButton(&dlg, wxID_ANY,
        wxString::FromUTF8(std::string(lang::tr("stats.export.csv")).c_str()));
    btnCsv->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { export_stats_csv(data); });

    auto* btns = dlg.CreateButtonSizer(wxOK);
    auto* btnRow = new wxBoxSizer(wxHORIZONTAL);
    btnRow->Add(btnCsv, 0, wxALIGN_LEFT | wxALIGN_CENTER_VERTICAL);
    btnRow->AddStretchSpacer(1);
    btnRow->Add(btns, 0, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL);
    root->Add(btnRow, 0, wxALL | wxEXPAND, 10);

    dlg.SetSizer(root);
    dlg.SetMinSize(wxSize(680, -1));
    dlg.Fit();
    dlg.ShowModal();
}

// ---- 图片窗（#10：章节已解码图片；wxDialog + wxBitmap 缩放拖拽；v2 工具条/多图切换） ----
void show_image_dialog()
{
    if (!g_host.container) { wxMessageBox(tr_label("image.empty"), tr_label("image.title")); return; }
    const auto& imgs = g_host.container->images();
    if (imgs.empty()) { set_status_text(std::string(lang::tr("image.empty"))); return; }

    std::vector<std::string> keys;
    for (const auto& kv : imgs) keys.push_back(kv.first);
    g_host.imageKeys = std::move(keys);
    g_host.imageIndex = -1;

    g_host.imageDlg = new wxDialog(parent_frame(), wxID_ANY, tr_label("image.title"),
        wxDefaultPosition, wxSize(640, 480));
    g_host.imageDlg->SetBackgroundColour(rgba8(theme::current().window_bg));
    auto* root = new wxBoxSizer(wxVERTICAL);

    auto* tbRow = new wxBoxSizer(wxHORIZONTAL);
    g_host.imgPrev = new wxButton(g_host.imageDlg, wxID_ANY, tr_label("image.prev"),
                                  wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
    g_host.imgNext = new wxButton(g_host.imageDlg, wxID_ANY, tr_label("image.next"),
                                  wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
    auto* btnFit = new wxButton(g_host.imageDlg, wxID_ANY, tr_label("image.zoom_fit"),
                                wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
    auto* btnActual = new wxButton(g_host.imageDlg, wxID_ANY, tr_label("image.zoom_actual"),
                                   wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
    g_host.imgZoomLabel = new wxStaticText(g_host.imageDlg, wxID_ANY, wxEmptyString);
    tbRow->Add(g_host.imgPrev, 0, wxALIGN_CENTER | wxALL, 3);
    tbRow->Add(g_host.imgNext, 0, wxALIGN_CENTER | wxALL, 3);
    tbRow->Add(btnFit, 0, wxALIGN_CENTER | wxALL, 3);
    tbRow->Add(btnActual, 0, wxALIGN_CENTER | wxALL, 3);
    tbRow->AddStretchSpacer(1);
    tbRow->Add(g_host.imgZoomLabel, 0, wxALIGN_CENTER | wxALL, 6);
    root->Add(tbRow, 0, wxEXPAND | wxTOP | wxLEFT | wxRIGHT, 4);

    g_host.imageBmp = new wxStaticBitmap(g_host.imageDlg, wxID_ANY, wxNullBitmap);
    root->Add(g_host.imageBmp, 1, wxEXPAND);
    root->Add(new wxStaticText(g_host.imageDlg, wxID_ANY, tr_label("image.hint")),
        0, wxALL, 4);
    g_host.imageDlg->SetSizer(root);

    auto decode_at = [&](int idx) -> bool {
        if (idx < 0 || idx >= static_cast<int>(g_host.imageKeys.size())) return false;
        const auto it = imgs.find(g_host.imageKeys[idx]);
        if (it == imgs.end()) return false;
        const auto& src = it->second;
        if (src.w <= 0 || src.h <= 0 || src.rgba.empty()) return false;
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
        g_host.imageIndex = idx;
        return true;
    };

    auto repaint_image = [&]() {
        if (!g_host.imageBmp || !g_host.image.IsOk()) return;
        const int w = std::max(1, static_cast<int>(g_host.image.GetWidth() * g_host.imageZoom));
        const int h = std::max(1, static_cast<int>(g_host.image.GetHeight() * g_host.imageZoom));
        wxImage scaled = g_host.image.Scale(w, h, wxIMAGE_QUALITY_HIGH);
        g_host.imageBmp->SetBitmap(wxBitmap(scaled));
        g_host.imageBmp->Refresh(false);
        if (g_host.imgZoomLabel) {
            char pct[16];
            std::snprintf(pct, sizeof(pct), lang::tr("image.zoom_pct"),
                          static_cast<int>(g_host.imageZoom * 100.0f + 0.5f));
            g_host.imgZoomLabel->SetLabel(wxString::FromUTF8(pct));
        }
        if (g_host.imgPrev) g_host.imgPrev->Enable(g_host.imageIndex > 0);
        if (g_host.imgNext)
            g_host.imgNext->Enable(g_host.imageIndex < static_cast<int>(g_host.imageKeys.size()) - 1);
    };

    auto load_at = [&](int idx) {
        if (!decode_at(idx)) return;
        g_host.imageZoom = 1.0;
        g_host.imageDrag = wxPoint(0, 0);
        g_host.imageDragging = false;
        repaint_image();
    };

    g_host.imgPrev->Bind(wxEVT_BUTTON, [load_at](wxCommandEvent&) { load_at(g_host.imageIndex - 1); });
    g_host.imgNext->Bind(wxEVT_BUTTON, [load_at](wxCommandEvent&) { load_at(g_host.imageIndex + 1); });
    btnActual->Bind(wxEVT_BUTTON, [repaint_image](wxCommandEvent&) {
        g_host.imageZoom = 1.0; repaint_image();
    });
    btnFit->Bind(wxEVT_BUTTON, [repaint_image](wxCommandEvent&) {
        if (!g_host.image.IsOk()) return;
        const wxSize cw = g_host.imageBmp->GetClientSize();
        const float zx = static_cast<float>(cw.x) / std::max(1, g_host.image.GetWidth());
        const float zy = static_cast<float>(cw.y) / std::max(1, g_host.image.GetHeight());
        g_host.imageZoom = std::clamp(std::min(zx, zy), 0.25f, 5.0f);
        repaint_image();
    });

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

    load_at(0);
    g_host.imageDlg->ShowModal();
    g_host.imageDlg->Destroy();
    g_host.imageDlg = nullptr;
    g_host.imageBmp = nullptr;
    g_host.imgPrev = g_host.imgNext = nullptr;
    g_host.imgZoomLabel = nullptr;
    g_host.imageKeys.clear();
    g_host.imageIndex = -1;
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
std::string effective_data_dir() { return resolve_data_dir(); }

std::string current_book_format()
{
    if (!g_host.book) return "none";
    const std::string p = g_host.book->get_book_path();
    const std::string ext = std::filesystem::path(p).extension().string();
    return ext.empty() ? "none" : ext.substr(1);
}

void poll_test_hooks()
{
    const std::string dir = settings_dir();
    if (dir.empty()) return;
    // 钩子文件清理一律走 error_code 重载：Windows 下流未关/句柄占用时删除会触发
    // 共享违例，抛 filesystem_error；本回调在 wx 定时器线程，逃逸异常会冒泡到主循环
    // 弹模态异常框（模态泵重入定时器叠加成栈溢出）。清理失败静默忽略即可。
    std::error_code hookEc;

    {
        std::ifstream f(dir + "sr_test_open.txt");
        if (f) {
            std::string path;
            std::getline(f, path);
            while (!path.empty() && (path.back() == '\r' || path.back() == '\n')) path.pop_back();
            if (!path.empty()) open_book(path);
        }
        f.close();
        std::filesystem::remove(dir + "sr_test_open.txt", hookEc);
    }
    {
        std::ifstream f(dir + "sr_test_switch.txt");
        if (f) {
            int target = -1;
            f >> target;
            if (target >= 0 && target < static_cast<int>(g_host.tabPaths.size()))
                host::tabs_switch(target);
        }
        f.close();
        std::filesystem::remove(dir + "sr_test_switch.txt", hookEc);
    }
    {
        if (std::filesystem::exists(dir + "sr_test_snapshot.txt")) {
            write_test_snapshot();
            std::filesystem::remove(dir + "sr_test_snapshot.txt", hookEc);
        }
    }
    // P5 冒烟钩子：统计对话框 / 偏好对话框 / 无头 CSV 落盘（独立 SR_SETTINGS_DIR 隔离）。
    {
        if (std::filesystem::exists(dir + "sr_test_stats.txt")) {
            int statsPage = 0;
            { std::ifstream f(dir + "sr_test_stats.txt"); if (f) f >> statsPage; }
            std::filesystem::remove(dir + "sr_test_stats.txt", hookEc);
            show_stats_dialog(statsPage);
        }
    }
    {
        if (std::filesystem::exists(dir + "sr_test_prefs.txt")) {
            int prefsPage = 0;
            { std::ifstream f(dir + "sr_test_prefs.txt"); if (f) f >> prefsPage; }
            std::filesystem::remove(dir + "sr_test_prefs.txt", hookEc);
            show_preferences_dialog(prefsPage);
        }
    }
    {
        // B8 冒烟钩子：字体族对话框（独立 SR_SETTINGS_DIR 隔离，不触达真实设置库）。
        if (std::filesystem::exists(dir + "sr_test_font.txt")) {
            std::filesystem::remove(dir + "sr_test_font.txt", hookEc);
            show_font_dialog();
        }
    }
    {
        // v2 冒烟钩子：查找条 / 图片窗（独立 SR_SETTINGS_DIR 隔离）。
        // 文件首行可选为查询词：预填并立即执行，便于无头/采帧验证浮层命中列表。
        if (std::filesystem::exists(dir + "sr_test_find.txt")) {
            std::string findQuery;
            { std::ifstream f(dir + "sr_test_find.txt"); std::getline(f, findQuery); }
            std::filesystem::remove(dir + "sr_test_find.txt", hookEc);
            g_host.findKeepOpen = true;  // 采帧通道：浮层保持可见，不随失焦收起
            open_find_bar();
            if (!findQuery.empty() && g_host.findText) {
                g_host.findText->SetValue(wxString::FromUTF8(findQuery));
                run_find_impl();
            }
        }
    }
    {
        // A1-1 冒烟钩子：全书搜索浮层（独立 SR_SETTINGS_DIR 隔离）。
        // 文件首行可选查询词：预填并立即跨章扫描，供无头/采帧验证结果列表。
        if (std::filesystem::exists(dir + "sr_test_find_full.txt")) {
            std::ifstream f(dir + "sr_test_find_full.txt");
            std::string findQuery, second;
            std::getline(f, findQuery);
            std::getline(f, second);
            f.close();  // Windows：先关流再删，避免共享违例导致钩子残留重复触发
            std::filesystem::remove(dir + "sr_test_find_full.txt", hookEc);
            g_host.findKeepOpen = true;
            g_host.fbsAutoJump = second.find("jump") != std::string::npos;
            open_find_full();
            if (!findQuery.empty() && g_host.findText) {
                g_host.findText->SetValue(wxString::FromUTF8(findQuery));
                run_find_impl();  // 显式触发：SetValue 在控件未 realize 时可能不发 TEXT
            }
        }
    }
    {
        if (std::filesystem::exists(dir + "sr_test_image.txt")) {
            std::filesystem::remove(dir + "sr_test_image.txt", hookEc);
            show_image_dialog();
        }
    }
    {
        if (std::filesystem::exists(dir + "sr_test_csv.txt")) {
            std::filesystem::remove(dir + "sr_test_csv.txt", hookEc);
            StatsData sd;
            stats_load(sd);
            const stats_csv::Report rep = build_csv_report(sd);
            const std::string csv = stats_csv::build_report(rep);
            FILE* fp = plat::fopen_utf8(dir + "smoke_export.csv", "wb");
            if (fp) {
                std::fwrite(csv.data(), 1, csv.size(), fp);
                std::fclose(fp);
            }
        }
    }
    {
        // L1-b 冒烟钩子：触发书内链接导航（href 单行），供无头采帧验证锚跳转后帧。
        if (std::filesystem::exists(dir + "sr_test_nav.txt")) {
            std::string href;
            { std::ifstream f(dir + "sr_test_nav.txt"); std::getline(f, href); }
            std::filesystem::remove(dir + "sr_test_nav.txt", hookEc);
            if (!href.empty()) navigate_link(href);
        }
    }
    {
        // L1-b 冒烟钩子：合成选区（四个客户区逻辑坐标 x1 y1 x2 y2），供无头采帧验证高亮叠加。
        if (std::filesystem::exists(dir + "sr_test_select.txt")) {
            float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            { std::ifstream f(dir + "sr_test_select.txt"); if (f) f >> x1 >> y1 >> x2 >> y2; }
            std::filesystem::remove(dir + "sr_test_select.txt", hookEc);
            sel::ViewMapping vm{ g_host.zoom, g_host.offset_x_doc, g_host.scroll_y };
            g_host.selection.begin(sel::client_to_doc(x1, y1, vm));
            g_host.selection.update(sel::client_to_doc(x2, y2, vm));
            g_host.selection.end();
            if (g_host.canvas) g_host.canvas->Refresh(false);
        }
    }
    {
        // 取证钩子：在画布中心投递右键事件，弹起上下文菜单（与用户右键同一绑定链路）。
        if (std::filesystem::exists(dir + "sr_test_rightclick.txt")) {
            std::filesystem::remove(dir + "sr_test_rightclick.txt", hookEc);
            if (g_host.canvas) {
                wxMouseEvent ev(wxEVT_RIGHT_DOWN);
                const int cw = g_host.canvas->GetClientSize().x;
                const int ch = g_host.canvas->GetClientSize().y;
                ev.SetPosition(wxPoint(std::max(20, cw / 2), std::max(20, ch / 2)));
                g_host.canvas->GetEventHandler()->ProcessEvent(ev);
            }
        }
    }
    {
        // L1-b 冒烟钩子：触发复制并把选区文本落盘，供逐字一致断言。
        if (std::filesystem::exists(dir + "sr_test_copy.txt")) {
            std::filesystem::remove(dir + "sr_test_copy.txt", hookEc);
            copy_selection_impl();
            FILE* fp = plat::fopen_utf8(dir + "sr_test_copied.txt", "wb");
            if (fp) {
                std::fwrite(g_host.copiedText.data(), 1, g_host.copiedText.size(), fp);
                std::fclose(fp);
            }
        }
    }
    {
        // 取证钩子：滚动指定像素 dy（与滚轮/方向键同一 scroll_by 链路）。
        if (std::filesystem::exists(dir + "sr_test_scroll.txt")) {
            int dy = 0;
            { std::ifstream f(dir + "sr_test_scroll.txt"); if (f) f >> dy; }
            std::filesystem::remove(dir + "sr_test_scroll.txt", hookEc);
            scroll_by(dy);
        }
    }
    {
        // 取证钩子：翻页 delta（与 PgUp/PgDn/分页滚轮同一 page_delta 链路）。
        if (std::filesystem::exists(dir + "sr_test_page.txt")) {
            int delta = 0;
            { std::ifstream f(dir + "sr_test_page.txt"); if (f) f >> delta; }
            std::filesystem::remove(dir + "sr_test_page.txt", hookEc);
            page_delta(delta);
        }
    }
    {
        // 取证钩子：转储状态栏显隐判定与标签内容（诊断状态栏/页码不可见）。
        if (std::filesystem::exists(dir + "sr_test_status.txt")) {
            std::filesystem::remove(dir + "sr_test_status.txt", hookEc);
            std::ofstream f(dir + "sr_test_status_dump.txt");
            if (f) {
                f << "displayStatusBar=" << g_cfg.displayStatusBar
                  << " anyField=" << statusbar_any_field_visible()
                  << " rowShown=" << (g_host.statusRow ? g_host.statusRow->IsShown() : -1)
                  << " chapter=[" << (g_host.statusChapter ? std::string(g_host.statusChapter->GetLabel().utf8_str()) : "") << "]"
                  << " meta=[" << (g_host.statusMeta ? std::string(g_host.statusMeta->GetLabel().utf8_str()) : "") << "]"
                  << " doc_h=" << g_host.doc_h
                  << " pageMode=" << g_cfg.page_mode;
            }
        }
    }
    {
        // L1-b 补丁冒烟钩子：走与 Esc 键相同的清除路径（清空选区 + 重绘）。
        if (std::filesystem::exists(dir + "sr_test_esc.txt")) {
            std::filesystem::remove(dir + "sr_test_esc.txt", hookEc);
            esc_clear_selection();
        }
    }
    {
        // A1-2 冒烟钩子：命令面板浮层（独立 SR_SETTINGS_DIR 隔离）。
        // 文件首行可选为过滤词：预填并刷新结果列表；采帧期间禁用失焦自动收起。
        if (std::filesystem::exists(dir + "sr_test_palette.txt")) {
            std::string query;
            { std::ifstream f(dir + "sr_test_palette.txt"); std::getline(f, query); }
            std::filesystem::remove(dir + "sr_test_palette.txt", hookEc);
            g_host.paletteKeepOpen = true;
            open_palette();
            if (!query.empty() && g_host.paletteText) {
                g_host.paletteText->SetValue(wxString::FromUTF8(query));
                refresh_palette_rows();
            }
        }
    }
    {
        // 可观测性批取证钩子：主动触发一次访问违例，走崩溃保全过滤器落 dmp + meta。
        // 仅测试钩子通道使用；release 下 volatile 阻止空指针写被优化消除。
        if (std::filesystem::exists(dir + "sr_test_crash.txt")) {
            std::filesystem::remove(dir + "sr_test_crash.txt", hookEc);
            obs::crumb("test", "forced crash via sr_test_crash.txt");
            volatile int* bad = nullptr;
            *bad = 0x29;
        }
    }
}

} // namespace ui_portable
