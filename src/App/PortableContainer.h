#pragma once
// Split from HostInternal.h — PortableContainer class definition (~900 lines).
// Most translation units only need the forward declaration; include this header
// only when the full class body is required.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../Platform/CachePolicy.h"

#include <litehtml/render_item.h>
#include <litehtml/el_text.h>
#include <stb_image.h>
#include <lunasvg.h>

#include "../App/AppSettings.h"
#include "FontDedup.h"          // fontdedup::same_font：包内字面去重判定（纯函数）
#include "../Book/Book.h"
#include "../Book/CssCompat.h"
#include "../Core/NightColor.h"
#include "../Platform/DebugLog.h"
#include "../Platform/MemoryBudget.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Engine/MathLayout.h"
#include "../Engine/FontDecode.h"
#include "../Render/RenderInterfaces.h"
#include "../Render/LitehtmlContainerBase.h"
#include "../Render/LitehtmlClip.h"
#include "../Render/SdlBackend.h"
#include "../Render/SvgCache.h"
#include "MathElement.h"

// SegScope/SegStat are used in ensure_image_full inline body.
#include "PrelayoutTypes.h"

// Forward-declare globals referenced by inline methods (defined in host_state TU).
extern AppSettings g_cfg;

namespace ui_portable {

// Forward-declare helpers from HostInternal.h free-function block.
bool looks_like_font(const std::string& href);
void cleanup_legacy_font_cache();
bool night_remap_on();

class PortableContainer final : public render::LitehtmlContainerBase {
public:
    PortableContainer(render::IMetrics* m, render::IRenderTarget* rt, int w, int h)
        : m_(m), rt_(rt), w_(w), h_(h) {
        mem::MemoryBudget::instance().add_client(&img_budget_);
        ++global_container_count();
    }
    ~PortableContainer() override {
        mem::MemoryBudget::instance().remove_client(&img_budget_);
        if (pf_) pf_->alive.store(false, std::memory_order_relaxed);
    }

    void set_viewport(int w, int h) { w_ = w; h_ = h; }
    // 版心宽（排版实际使用的 layout_w）；viewport/media_features 与 doc->render 同口径。
    void set_layout_w(int w) { layout_w_ = w; }
    int layout_width() const { return layout_w_; }

    // ---- 阶段 3：worker 预排版支持 ----
    // 绘制目标切换：worker 建好的文档在 UI 绘制前把容器 rt_ 指回主 target。
    void set_target(render::IRenderTarget* rt) {
        rt_ = rt;
        // 换文档（换章）与清空「本章引用过的图片键」必须在同一处，否则会留下只在
        // 某些路径清的空档。表里只有键，没有像素（解码仍按需）。
        doc_img_keys_.clear();
        doc_img_seen_.clear();
    }
    // 保留 metrics/target 所有权（容器只持裸指针，见成员声明处说明）。
    void retain_owners(std::shared_ptr<render::IMetrics> m, std::shared_ptr<render::IRenderTarget> rt) {
        own_metrics_ = std::move(m);
        own_target_ = std::move(rt);
    }
    // 显式资源基址：worker 不读 book_->get_current_dir()（与 UI 线程竞争），
    // 由 job 携带章节目录；空则回落 Book 当前目录（UI 旧行为）。
    void set_resource_base(std::string base) { resource_base_ = std::move(base); }
    std::string resource_base() const {
        return !resource_base_.empty() ? resource_base_
             : (book_ ? book_->get_current_dir() : std::string());
    }
    // 布局配置快照：worker 容器在后台只读快照，不碰 UI 线程的 g_cfg。
    void set_config_snapshot(int font_size, std::string font_name,
                             std::string default_family, bool enable_css) {
        snap_font_size_ = font_size;
        snap_font_name_ = std::move(font_name);
        snap_default_family_ = std::move(default_family);
        snap_enable_css_ = enable_css;
        cfg_snapshot_ = true;
    }
    // 克隆字体表/交互 sinks/宿主页态到 worker 容器（只在 UI 线程创建容器时调用）。
    void mirror_context_from(const PortableContainer& src) {
        pending_fonts_ = src.pending_fonts_;
        pending_alias_ = src.pending_alias_;
        pending_local_ = src.pending_local_;
        seen_font_urls_ = src.seen_font_urls_;
        // 新容器有自己的后端私有字面表：`memory_ok` 是「**本容器**已登记」的标记，
        // 原样继承会让 worker 跳过后端登记、族名解析落到系统回退字面上（版式会变）。
        for (auto& pf : pending_fonts_) pf.memory_ok = false;
        // 去重表必须跟着 pending_fonts_ 一起继承：只清空会让本容器后续的 @font-face
        // 把已经拷进来的同一批字面再登记一遍（实测 11 → 22 条、字面字节多收一份）。
        font_seen_ = src.font_seen_;
        privateFontsDirty_ = true;   // 本容器后端还没有这些字面
        syncedAliasEntries_ = 0;
        syncedLocalEntries_ = 0;
        host_page_ = src.host_page_;
        anchor_sink_ = src.anchor_sink_;
        cursor_sink_ = src.cursor_sink_;
        hover_anchor_sink_ = src.hover_anchor_sink_;
        hover_image_sink_ = src.hover_image_sink_;
        hover_leave_sink_ = src.hover_leave_sink_;
        sync_private_fonts();
    }
    // 采纳 worker 文档后补交互 sinks（字体/资源已在工作线程完成）。
    void adopt_interaction_from(const PortableContainer& src) {
        anchor_sink_ = src.anchor_sink_;
        cursor_sink_ = src.cursor_sink_;
        hover_anchor_sink_ = src.hover_anchor_sink_;
        hover_image_sink_ = src.hover_image_sink_;
        hover_leave_sink_ = src.hover_leave_sink_;
        host_page_ = src.host_page_;
    }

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
        // N2：夜间文字色经亮度反转（色相保持）；图片不走此通道。
        rt_->draw_text(opt.font, text, map_color(opt.color), opt.pos);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return m_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override {
        return static_cast<litehtml::pixel_t>(cfg_snapshot_ ? snap_font_size_ : g_cfg.font_size);
    }
    const char* get_default_font_name() const override {
        // B8：正文默认族 = 用户选定族（g_cfg.font_name，TOML 持久化）；空值回退系统默认族。
        if (cfg_snapshot_)
            return !snap_font_name_.empty() ? snap_font_name_.c_str()
                                            : snap_default_family_.c_str();
        return !g_cfg.font_name.empty() ? g_cfg.font_name.c_str() : g_cfg.default_font_name.c_str();
    }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker,
                          const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        // N2：列表标记色随文字同一通道反转（复制一份，不改 litehtml 入参）。
        litehtml::list_marker m = marker;
        m.color = map_color(marker.color);
        // 项目符号的纵向对位：litehtml 把圆点/方块的行盒中线当作标记中线，而视觉基准是
        // 该行 x-height 的中线（大写字高在基线之上，行盒中线比它高约 0.2em，CJK 字体更明显）。
        // 这里按字面度量把标记中线移到 x-height 中线；有序编号由 litehtml 按基线定位，不动。
        const bool bullet = marker.marker_type < litehtml::list_style_type_armenian;
        if (bullet && !marker.image_id.has_value()) {
            render::FontMetrics fm;
            if (render::query_font_metrics(marker.font, fm)) {
                const float x_height = fm.x_height > 0.0f ? fm.x_height : fm.size * 0.52f;
                // 行盒取「正常行高」近似（ascent+descent）：与浏览器一致到 ~1px 以内。
                const float shift = fm.ascent - (fm.ascent + fm.descent) * 0.5f - x_height * 0.5f;
                m.pos.y += shift;   // pixel_float_t 支持 float 累加，保留小数
                if (std::getenv("SR_TRACE") && std::strstr(std::getenv("SR_TRACE"), "marker")) {
                    std::fprintf(stderr, "[marker] type=%d pos=(%.1f,%.1f,%.1f,%.1f) size=%.1f asc=%.1f desc=%.1f xh=%.1f shift=%.2f\n",
                                 static_cast<int>(marker.marker_type), static_cast<float>(marker.pos.x),
                                 static_cast<float>(marker.pos.y), static_cast<float>(marker.pos.width),
                                 static_cast<float>(marker.pos.height), fm.size, fm.ascent, fm.descent,
                                 x_height, shift);
                }
            }
        }
        // A2-6：image marker——经 img_cache_ 取解码位图，按 marker.pos 直绘；
        // 未命中/无图时回落圆点/序号符号通道。
        if (marker.image_id.has_value() && book_) {
            // 上游 97a0c1ba 起 list_marker 带的是 image_id，键仍是 "base|src"。
            const std::string key = image_key(*marker.image_id);
            if (key.empty()) { rt_->draw_list_marker(m); return; }
            auto it = img_cache_.find(key);
            if (it == img_cache_.end()) {
                load_image_impl(key_src(key).c_str(), key_base(key).c_str());
                it = img_cache_.find(key);
            }
            if (it != img_cache_.end() && it->second.w > 0 && it->second.h > 0 &&
                it->second.rgba.empty()) {
                (void)ensure_image_full(key);
            }
            if (it != img_cache_.end() && it->second.w > 0 && it->second.h > 0 &&
                !it->second.rgba.empty()) {
                // 保持宽高比：litehtml 在贴底/贴左时会把盒缩到图幅，若盒与图幅比例不一致
                // （书里给了 list-style-image 的尺寸），按 contain 方式居中，避免拉伸变形。
                const float box_w = static_cast<float>(marker.pos.width);
                const float box_h = static_cast<float>(marker.pos.height);
                const float natural_w = static_cast<float>(it->second.w);
                const float natural_h = static_cast<float>(it->second.h);
                const float scale = std::min(box_w / natural_w, box_h / natural_h);
                const float draw_w = natural_w * scale;
                const float draw_h = natural_h * scale;
                rt_->draw_image_rgba(static_cast<float>(marker.pos.x) + (box_w - draw_w) * 0.5f,
                                     static_cast<float>(marker.pos.y) + (box_h - draw_h) * 0.5f,
                                     draw_w, draw_h,
                                     it->second.rgba.data(),
                                     static_cast<std::size_t>(it->second.w) * 4,
                                     it->second.h, render::ScaleContext::Marker);
                return;
            }
        }
        rt_->draw_list_marker(m);
    }
    struct DecodedImg {
        int w = 0;
        int h = 0;
        std::vector<std::uint8_t> rgba;   // 空 = 仅头信息（像素在首次绘制时解码）
        // 像素面的来源尺寸：>0 = 按该目标长边向 Book 直接取的像素（页族按需解码）；
        // 0 = 通用解码（字节流解码出的源分辨率，无法再取更大的版本）。
        int decoded_target = 0;
        std::list<std::string>::iterator lru_it{};   // img_order_ 中的位置（O(1) touch）
    };

    // 当前绘制倍率（zoom × 光栅缩放，CSS px → 设备像素），取自正在绘制的后端：
    // 用于把「图片在屏幕上实际占多长」换算成页族解码目标（按需读，不做 2400 一刀切）。
    float paint_scale() const { return rt_ ? rt_->paint_scale() : 1.0f; }
    // 最近一次绘制请求过的目标长边：预取 worker 没有盒子上下文，沿用它保持同尺寸。
    int last_page_target_ = 0;
    // 绘制盒长边（CSS px）→ 解码目标长边（设备像素，钳在 [512, 2400]）。
    static int page_target_for_box(const litehtml::position& box, float scale) {
        const double longest = static_cast<double>((std::max)(box.width, box.height));
        if (longest <= 0.0) return 0;
        constexpr int kMinSide = 512;
        constexpr int kMaxSide = 2400;
        int t = static_cast<int>(longest * static_cast<double>(scale) + 0.5);
        if (t < kMinSide) t = kMinSide;
        if (t > kMaxSide) t = kMaxSide;
        return t;
    }

    // 缓存双重上限：条目数（头信息条目很便宜，可多留）+ RGBA 总字节（防大图常驻）。
    // 字节上限随全局内存预算缩放：预算开启取额度 8%，关闭时回到改前 192MB。
    // 一律按**字节**计——按条目数计，一张 4K 图就能顶掉几十张小图。
    static constexpr std::size_t IMG_CACHE_MAX = 256;
    static constexpr std::size_t IMG_CACHE_LEGACY_BYTES =
        mem::policy::kPortableImage.legacy_bytes;   // 关闭预算时 192MB（改前行为）
    // 额度 20%：这是漫画/画册的**实际绘制路径**，一倍扫描页 22.9MB，20% 的 256MB
    // 额度（51MB）留得住两页 + ±1 预取；降到 64MB 降级额度时只剩 12.8MB，
    // 行为退化为"每翻一页重解一次"，慢但不崩（见报告 §降级）。
    static constexpr double IMG_CAP_SHARE = mem::policy::kPortableImage.cap_share;
    static constexpr double IMG_FLOOR_SHARE = mem::policy::kPortableImage.floor_share;
    std::size_t img_cap_bytes() const {
        const mem::MemoryBudget& b = mem::MemoryBudget::instance();
        if (!b.enabled()) return IMG_CACHE_LEGACY_BYTES;
        return static_cast<std::size_t>(double(b.limit()) * IMG_CAP_SHARE);
    }
    static constexpr int IMG_RETRY_MAX = 2;   // 取图失败重试预算（防每帧重试打 zip）
    std::vector<std::string> doc_img_keys_;
    std::unordered_set<std::string> doc_img_seen_;
    void note_doc_image(const std::string& key) {
        if (key.empty()) return;
        if (doc_img_seen_.insert(key).second) doc_img_keys_.push_back(key);
    }
    std::size_t img_bytes_ = 0;
    std::unordered_map<std::string, int> img_fail_;
    void img_touch(const std::string& key) {
        auto it = img_cache_.find(key);
        if (it == img_cache_.end()) return;
        img_last_use_ = mem::MemoryBudget::instance().tick();
        ++img_hits_;
        img_order_.splice(img_order_.end(), img_order_, it->second.lru_it);
    }
    // 写入/覆盖一条并置为最近使用；img_bytes_ 记账统一在此做。
    void img_put(const std::string& key, DecodedImg img) {
        auto it = img_cache_.find(key);
        if (it != img_cache_.end()) {
            img_bytes_ -= it->second.rgba.size();
            img.lru_it = it->second.lru_it;
            img_order_.splice(img_order_.end(), img_order_, img.lru_it);
            it->second = std::move(img);
        } else {
            img_order_.push_back(key);
            img.lru_it = std::prev(img_order_.end());
            img_cache_.emplace(key, std::move(img));
            ++img_misses_;
        }
        img_bytes_ += img_cache_.find(key)->second.rgba.size();
    }
    void img_evict() {
        const std::size_t cap = img_cap_bytes();
        while (!img_order_.empty() &&
               (img_order_.size() > IMG_CACHE_MAX || img_bytes_ > cap)) {
            auto it = img_cache_.find(img_order_.front());
            img_order_.pop_front();
            if (it != img_cache_.end()) {
                img_bytes_ -= it->second.rgba.size();
                img_cache_.erase(it);
                ++img_evicts_;
            }
        }
        // 自限之后再主动申报一次：本容器不接受跨线程淘汰（cache_trim 恒返回 0），
        // 若只在别人插入时才被预算看见，纯绘制路径（连翻漫画/画册）就能绕过全局额度。
        // 此处不持任何缓存锁，note_insert 也不会回调本容器以外的淘汰 → 无锁嵌套。
        mem::MemoryBudget::instance().note_insert();
    }

    // 图片缓存向全局内存预算**申报占用**，但不接受跨线程淘汰：
    // 本容器只在 UI 线程使用，绘制路径直接持有 map 元素里的 RGBA 地址，
    // 别的线程替它淘汰会造成悬垂指针。收缩由自有上限（随预算缩放）负责，
    // 因此 cache_trim 恒返回 0 —— 预算会转而淘汰其他缓存。
    class ImageBudgetBridge final : public mem::BudgetClient {
    public:
        explicit ImageBudgetBridge(PortableContainer* owner) : owner_(owner) {}
        const char* cache_name() const override { return "portable-img"; }
        std::size_t cache_bytes() const override { return owner_->img_bytes_; }
        std::size_t cache_cap() const override { return owner_->img_cap_bytes(); }
        std::size_t cache_floor() const override {
            const mem::MemoryBudget& b = mem::MemoryBudget::instance();
            return b.enabled()
                       ? static_cast<std::size_t>(double(b.limit()) * IMG_FLOOR_SHARE) : 0;
        }
        std::uint64_t cache_last_use() const override { return owner_->img_last_use_; }
        std::size_t cache_trim(std::size_t) override { return 0; }
        mem::CacheSnapshot cache_stats() const override {
            mem::CacheSnapshot s;
            s.name = cache_name();
            s.bytes = cache_bytes();
            s.cap = cache_cap();
            s.floor = cache_floor();
            s.hits = owner_->img_hits_;
            s.misses = owner_->img_misses_;
            s.evicts = owner_->img_evicts_;
            return s;
        }
    private:
        PortableContainer* owner_;
    };
    bool fetch_image_bytes(const std::string& src, const char* baseurl,
                           std::vector<std::uint8_t>& bin) {
        const std::string base = (baseurl && *baseurl) ? baseurl : resource_base();
        std::vector<std::uint8_t> du;
        if (srmath::decode_data_uri(src, du)) { bin = std::move(du); return !bin.empty(); }
        if (!book_) return false;
        bin = book_->get_binary(base, src);
        return !bin.empty();
    }
    static bool is_data_uri(const char* src) {
        return src && std::strncmp(src, "data:", 5) == 0;
    }
    // 字体面在第一次栅格化前注册（lunasvg 的 <text> 没有字体面会**静默空白**）。
    static void ensure_svg_fonts() {
        static const bool once = [] {
            render::init_fonts();
            return true;
        }();
        (void)once;
    }

    // 嗅探 SVG：跳过 UTF-8 BOM 与前导空白后，在头部若干字节里找 `<svg`。
    // 位图格式不可能以 `<` 开头，所以这条判据不会与 stb 的路径打架。
    static bool looks_like_svg(const std::vector<std::uint8_t>& bin) {
        std::size_t i = 0;
        if (bin.size() >= 3 && bin[0] == 0xEF && bin[1] == 0xBB && bin[2] == 0xBF) i = 3;
        while (i < bin.size() && std::isspace(static_cast<unsigned char>(bin[i]))) ++i;
        const std::size_t n = (bin.size() > i) ? std::min<std::size_t>(bin.size() - i, 512) : 0;
        if (n == 0) return false;
        std::string head(reinterpret_cast<const char*>(bin.data()) + i, n);
        for (char& c : head) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return head.find("<svg") != std::string::npos;
    }

    // 整图解码次数（取证用：渲染浪费审计的 decode 分母；零行为影响）。
    static std::atomic<long long>& img_decode_count() {
        static std::atomic<long long> c{0};
        return c;
    }

    // 渲染不出来时的明确占位：灰底 + 深灰边框 + 对角线。
    // 不许留 0×0 —— 0×0 会让 load_image/draw_image 永久短路，表现为"静默空白"，
    // 用户与排查者都无法区分"这图有问题"和"这图不存在"。
    static void make_svg_placeholder(int& w, int& h, std::vector<std::uint8_t>& rgba) {
        constexpr int kBox = 64;
        w = kBox;
        h = kBox;
        rgba.assign(static_cast<std::size_t>(kBox) * kBox * 4u, 0);
        for (int y = 0; y < kBox; ++y) {
            for (int x = 0; x < kBox; ++x) {
                const std::size_t o = (static_cast<std::size_t>(y) * kBox + x) * 4u;
                const bool border = (x == 0 || y == 0 || x == kBox - 1 || y == kBox - 1);
                const int  d      = x > y ? x - y : y - x;
                const std::uint8_t v = border ? 0x88 : (d <= 1 ? 0x99 : 0xE6);
                rgba[o + 0] = v;
                rgba[o + 1] = v;
                rgba[o + 2] = v;
                rgba[o + 3] = 255;
            }
        }
    }

    // SVG 源码 → 像素（lunasvg）。失败返回 false，调用方决定是否改成占位。
    static bool rasterize_svg(const std::string& code, int& w, int& h, std::vector<std::uint8_t>& rgba) {
        ensure_svg_fonts();
        auto doc = lunasvg::Document::loadFromData(code.data(), code.size());
        if (!doc) return false;
        int tw = static_cast<int>(doc->width() + 0.5f);
        int th = static_cast<int>(doc->height() + 0.5f);
        if (tw <= 0 || th <= 0) { tw = 300; th = 150; }   // 无固有尺寸：按 CSS 默认 300×150
        constexpr int kMaxDim = 4096;                      // 单边上限，防超大 SVG 拖垮首屏
        if (tw > kMaxDim || th > kMaxDim) {
            const float s = std::min(static_cast<float>(kMaxDim) / static_cast<float>(tw),
                                     static_cast<float>(kMaxDim) / static_cast<float>(th));
            tw = std::max(1, static_cast<int>(static_cast<float>(tw) * s));
            th = std::max(1, static_cast<int>(static_cast<float>(th) * s));
        }
        auto bmp = doc->renderToBitmap(tw, th);
        if (!bmp.valid() || bmp.width() <= 0 || bmp.height() <= 0) return false;
        w = static_cast<int>(bmp.width());
        h = static_cast<int>(bmp.height());
        const std::size_t pixels = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
        rgba.resize(pixels * 4u);
        render::argb_premul_to_rgba(bmp.data(), pixels, rgba.data());
        return true;
    }

    // SVG 里 `<image xlink:href="相对路径">` 需要先内联成 data URI：lunasvg 没有 base-URI，
    // 不内联则整图空白（fixed-layout 日文书整章就是一个包图 SVG）。data URI 来自本身时无相对路径可解析。
    std::string inline_svg_hrefs(std::string svg, const char* baseurl, const std::string& src) {
        if (!book_ || is_data_uri(src.c_str())) return svg;
        if (svg.find("href") == std::string::npos) return svg;
        const std::string base    = (baseurl && *baseurl) ? baseurl : resource_base();
        const std::string svg_abs = book_->resolve_path(base, src);
        const size_t      sl      = svg_abs.find_last_of("/\\");
        const std::string svg_dir = (sl == std::string::npos) ? std::string() : svg_abs.substr(0, sl);
        return srmath::inline_svg_external_images(
            svg, [&](const std::string& href, std::vector<std::uint8_t>& bytes) {
                if (href.empty() || !book_) return false;
                bytes = book_->get_binary(svg_dir, href);
                return !bytes.empty();
            });
    }

    // 按需整图解码（布局阶段只取了头信息）：成功后缓存像素并计入字节预算。

    bool decode_full(DecodedImg& img, const char* baseurl, const std::string& src,
                     int want_long_side = 0) {

        img_decode_count().fetch_add(1, std::memory_order_relaxed);
        // 页族格式：按目标显示长边直接取像素面，省掉「编码成字节再解回」的往返。
        if (book_ && want_long_side > 0) {
            std::vector<std::uint8_t> rgba;
            int pw = 0, ph = 0;
            if (book_->page_rgba(src, want_long_side, rgba, pw, ph) && pw > 0 && ph > 0 &&
                !rgba.empty()) {
                img_bytes_ -= img.rgba.size();
                img.w = pw;
                img.h = ph;
                img.decoded_target = (std::max)(pw, ph);
                img.rgba = std::move(rgba);
                img_bytes_ += img.rgba.size();
                return true;
            }
        }
        std::vector<std::uint8_t> bin;
        if (!fetch_image_bytes(src, baseurl, bin)) return false;
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgba;
        bool ok = false;
        std::string low = src;
        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const bool ext_svg = (low.size() >= 4 && low.compare(low.size() - 4, 4, ".svg") == 0);
        if (ext_svg || looks_like_svg(bin)) {
            // SVG 不能交给 stb_image（它不支持 SVG，返回 null → 有字节、无位图）。
            const std::string code = inline_svg_hrefs(std::string(bin.begin(), bin.end()), baseurl, src);
            ok = rasterize_svg(code, w, h, rgba);
            if (!ok) {
                std::fprintf(stderr, "[img] svg 渲染失败，置占位: len=%zu head=%.80s\n", code.size(),
                             code.c_str());
                make_svg_placeholder(w, h, rgba);
                ok = true;
            }
        } else {
            int comp = 0;
            unsigned char* data = stbi_load_from_memory(bin.data(), static_cast<int>(bin.size()),
                                                        &w, &h, &comp, 4);
            if (data && w > 0 && h > 0) {
                rgba.assign(data, data + static_cast<std::size_t>(w) * h * 4);
                ok = true;
            }
            if (data) stbi_image_free(data);
        }
        if (!ok) return false;
        img_bytes_ -= img.rgba.size();
        img.w    = w;
        img.h    = h;
        img.decoded_target = 0;
        img.rgba = std::move(rgba);
        img_bytes_ += img.rgba.size();
        return true;
    }
    // 已缓存的像素面是否够本次绘制用：页族按目标长边取过像素的，目标再大就需要重取
    // （放大变清晰）；通用解码的源分辨率已是上限，不去反复重试。
    static bool image_is_enough(const DecodedImg& img, int want_long_side) {
        if (want_long_side <= 0) return true;
        if (img.decoded_target <= 0) return true;
        if (img.decoded_target >= want_long_side) return true;
        return want_long_side <= img.decoded_target + img.decoded_target / 4;
    }
    // key = "base|src"（与 load_image/draw_image 同源）。
    bool ensure_image_full(const std::string& key, int want_long_side = 0) {
        SegScope seg(g_segDecode);
        auto it = img_cache_.find(key);
        if (it == img_cache_.end()) return false;
        if (!it->second.rgba.empty() && image_is_enough(it->second, want_long_side))
            return true;
        const size_t bar = key.rfind('|');
        if (bar == std::string::npos) return false;
        return decode_full(it->second, key.substr(0, bar).c_str(), key.substr(bar + 1),
                           want_long_side);
    }

    // ---- 下一页图片预解码（后台线程 → 暂存 → 绘制时取走）----
    // 状态挂在 shared_ptr 上：容器析构/换书后线程只碰状态对象，不碰容器成员。
    struct PrefetchState {
        std::mutex mtx;
        std::atomic<int> inflight{0};
        std::atomic<uint64_t> gen{0};
        std::atomic<bool> alive{true};
        std::unordered_map<std::string, std::vector<std::uint8_t>> ready;
        std::unordered_map<std::string, std::pair<int, int>> dims;
        std::unordered_map<std::string, int> targets;   // 该图取像素时的目标长边（0=通用解码）
        std::deque<std::string> ready_order;   // FIFO：暂存满时淘汰最旧一张
        std::unordered_set<std::string> queued;
    };
    std::shared_ptr<PrefetchState> pf_ = std::make_shared<PrefetchState>();

    // UI 线程调用：后台解码 src 像素放入暂存（并发上限 2、暂存上限 4 张）。
    void prefetch_image(const char* src) {
        if (!src || !*src || !book_ || !pf_) return;
        const std::string base = resource_base();
        const std::string key = base + "|" + src;
        {
            std::lock_guard<std::mutex> lk(pf_->mtx);
            auto cit = img_cache_.find(key);
            if (cit != img_cache_.end() && !cit->second.rgba.empty() &&
                image_is_enough(cit->second, last_page_target_))
                return;
            if (pf_->inflight.load(std::memory_order_relaxed) >= 2) return;
            if (pf_->queued.count(key) || pf_->ready.count(key)) return;
            pf_->queued.insert(key);
            pf_->inflight.fetch_add(1, std::memory_order_relaxed);
        }
        plat::debug_log("[pf] queue " + key);
        auto state = pf_;
        auto book = book_;
        const uint64_t gen = state->gen.load();
        // 预取与绘制同一目标尺寸：预取到的若是 2400 而当前只能画 900，等于白解 7 倍像素；
        // 反之若预取尺寸过小，绘制时还得同步重解一次，预取也就白做。
        // 开书期第一批预取可能早于第一次绘制（last_page_target_ 还是 0）：页族书的页
        // 基本铺满视口，用视口长边兜底，别让第一批预取退回 2400。
        int want_long_side = last_page_target_;
        if (want_long_side <= 0 && book_ && book_->is_paged()) {
            litehtml::position vp{ 0.0f, 0.0f, static_cast<litehtml::pixel_t>(w_),
                                   static_cast<litehtml::pixel_t>(h_) };
            want_long_side = page_target_for_box(vp, paint_scale());
        }
        try {
            std::thread([state, book, base, src = std::string(src), key, gen, want_long_side] {
                int decoded_target = 0;
                int w = 0, h = 0;
                std::vector<std::uint8_t> rgba;
                if (book && want_long_side > 0) {
                    if (book->page_rgba(src, want_long_side, rgba, w, h) && w > 0 && h > 0 &&
                        !rgba.empty())
                        decoded_target = (std::max)(w, h);
                    else
                        rgba.clear();
                }
                if (rgba.empty()) {
                    std::vector<std::uint8_t> bin;
                    if (book) {
                        std::vector<std::uint8_t> du;
                        if (srmath::decode_data_uri(src, du)) bin = std::move(du);
                        else bin = book->get_binary(base, src);
                    }
                    int comp = 0;
                    w = 0;
                    h = 0;
                    if (!bin.empty()) {
                        std::string low = src;
                        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        const bool ext_svg = (low.size() >= 4 && low.compare(low.size() - 4, 4, ".svg") == 0);
                        if (ext_svg || looks_like_svg(bin)) {
                            // 预取线程里只做栅格化：<image xlink:href> 的相对路径内联需要 book_，
                            // 而线程刻意不持有容器指针（容器可能已被销毁），data URI 本身也没有相对路径。
                            int sw = 0, sh = 0;
                            std::vector<std::uint8_t> srgb;
                            if (rasterize_svg(std::string(bin.begin(), bin.end()), sw, sh, srgb)) {
                                w    = sw;
                                h    = sh;
                                rgba = std::move(srgb);
                            } else {
                                make_svg_placeholder(w, h, rgba);
                            }
                        } else {
                            unsigned char* data = stbi_load_from_memory(
                                bin.data(), static_cast<int>(bin.size()), &w, &h, &comp, 4);
                            if (data && w > 0 && h > 0)
                                rgba.assign(data, data + static_cast<std::size_t>(w) * h * 4);
                            if (data) stbi_image_free(data);
                        }
                    }
                    decoded_target = 0;
                }
                std::lock_guard<std::mutex> lk(state->mtx);
                state->inflight.fetch_sub(1, std::memory_order_relaxed);
                state->queued.erase(key);
                if (!state->alive.load() || gen != state->gen.load() || rgba.empty()) return;
                // 暂存满：只淘汰最旧一张。整体 clear 会把已解码好的图全丢掉，
                // 下一帧被迫回落到 UI 线程同步解码——正是预取要避免的开销。
                while (state->ready.size() >= 4 && !state->ready_order.empty()) {
                    const std::string old = state->ready_order.front();
                    state->ready_order.pop_front();
                    state->ready.erase(old);
                    state->dims.erase(old);
                    state->targets.erase(old);
                }
                state->dims[key] = { w, h };
                state->targets[key] = decoded_target;
                state->ready[key] = std::move(rgba);
                state->ready_order.push_back(key);
                plat::debug_log("[pf] ready " + key);
            }).detach();
        } catch (const std::system_error&) {
            // 线程建不出来（资源耗尽）：归还并发配额，否则该容器预取永久停摆。
            std::lock_guard<std::mutex> lk(pf_->mtx);
            pf_->queued.erase(key);
            pf_->inflight.fetch_sub(1, std::memory_order_relaxed);
        }
    }

    // UI 线程绘制前取走预解码结果（写入像素缓存）。
    bool take_prefetched(const std::string& key) {
        if (!pf_) return false;
        std::vector<std::uint8_t> rgba;
        int w = 0, h = 0;
        int target = 0;
        {
            std::lock_guard<std::mutex> lk(pf_->mtx);
            auto r = pf_->ready.find(key);
            if (r == pf_->ready.end()) return false;
            auto d = pf_->dims.find(key);
            if (d != pf_->dims.end()) { w = d->second.first; h = d->second.second; }
            auto t = pf_->targets.find(key);
            if (t != pf_->targets.end()) { target = t->second; pf_->targets.erase(t); }
            rgba = std::move(r->second);
            pf_->ready.erase(r);
            if (d != pf_->dims.end()) pf_->dims.erase(d);
            pf_->ready_order.erase(std::remove(pf_->ready_order.begin(),
                                               pf_->ready_order.end(), key),
                                   pf_->ready_order.end());
        }
        if (rgba.empty() || w <= 0 || h <= 0) return false;
        DecodedImg img;
        img.w = w;
        img.h = h;
        img.decoded_target = target;
        img.rgba = std::move(rgba);
        img_put(key, std::move(img));
        img_evict();
        plat::debug_log("[pf] take " + key);
        return true;
    }

    void load_image_impl(const char* src, const char* baseurl) {
        if (!src || !*src) return;
        if (!book_ && !is_data_uri(src)) return;
        const std::string base = (baseurl && *baseurl) ? baseurl : resource_base();
        const std::string key = base + "|" + src;
        note_doc_image(key);
        if ((img_cache_.find(key) != img_cache_.end())) {
            img_touch(key);
            return;
        }
        {   // 取图失败预算用尽：不再每帧重打 zip。
            auto f = img_fail_.find(key);
            if (f != img_fail_.end() && f->second >= IMG_RETRY_MAX) return;
        }
        if (book_) {
            int hw = 0, hh = 0;
            if (book_->image_size_hint(src, hw, hh) && hw > 0 && hh > 0) {
                DecodedImg img;
                img.w = hw;
                img.h = hh;
                img_put(key, std::move(img));
                img_evict();
                return;
            }
        }

        // data: URI（数学栅格内联位图）先在本地解码，不走包内资源解析。
        std::vector<std::uint8_t> bin;
        fetch_image_bytes(src, baseurl, bin);
        DecodedImg img;
        if (!bin.empty()) {
            std::string low = src;
            for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            // SVG（外部 .svg 文件，或 data:image/svg+xml 的任一种写法）不能进 stb_image：
            // 它不支持 SVG，返回 null →「有字节、无位图」→ 用户看到空白框。统一走 lunasvg。
            if ((low.size() >= 4 && low.compare(low.size() - 4, 4, ".svg") == 0) || looks_like_svg(bin)) {
                std::string code = inline_svg_hrefs(std::string(bin.begin(), bin.end()), baseurl, src);
                int sw = 0, sh = 0;
                std::vector<std::uint8_t> srgb;
                if (rasterize_svg(code, sw, sh, srgb)) {
                    img.w    = sw;
                    img.h    = sh;
                    img.rgba = std::move(srgb);
                } else {
                    // 解析失败也要有可见占位：若留 0×0，下面会判成失败条目而不入缓存，
                    // 结果就是「静默空白」，用户与排查者都无法区分缺图与坏图。
                    std::fprintf(stderr, "[img] svg 渲染失败，置占位: len=%zu head=%.80s\n",
                                 code.size(), code.c_str());
                    make_svg_placeholder(img.w, img.h, img.rgba);
                }
            } else {
                // 布局阶段仅读头信息取固有尺寸（扫描版图册 181 张大图全解码 ≈10s+）；
                // 像素延迟到首次绘制（ensure_image_full）。头不可识别的格式退回整图。
                int w = 0, h = 0, comp = 0;
                if (stbi_info_from_memory(bin.data(), static_cast<int>(bin.size()), &w, &h, &comp) &&
                    w > 0 && h > 0) {
                    img.w = w;
                    img.h = h;
                } else {
                    unsigned char* data = stbi_load_from_memory(bin.data(), static_cast<int>(bin.size()),
                                                                &w, &h, &comp, 4);
                    if (data && w > 0 && h > 0) {
                        img.w = w;
                        img.h = h;
                        img.rgba.assign(data, data + static_cast<std::size_t>(w) * h * 4);
                    }
                    if (data) stbi_image_free(data);
                }
            }
        }
        if (img.w <= 0 || img.h <= 0) {
            // 失败条目不入缓存：0×0 条目会让 load_image/draw_image 永久短路，
            // 一次瞬时失败（base 未就绪、zip 读错）就让该图整本空白。
            ++img_fail_[key];
            return;
        }
        img_fail_.erase(key);
        img_put(key, std::move(img));
        img_evict();
    }

    void get_image_size_impl(const char* src, const char* baseurl, litehtml::size& sz) {
        sz = { 0, 0 };
        if (!src || !*src) return;
        if (!book_ && !is_data_uri(src)) return;
        const std::string base = (baseurl && *baseurl) ? baseurl : resource_base();
        const std::string key = base + "|" + src;
        auto it = img_cache_.find(key);
        if (book_) {
            // 尺寸提示（如 DjVu #page=N）是**版式口径**：页的固有尺寸。
            // 缓存里的 w/h 是「按显示尺寸解出来的像素面大小」，随缩放变化；用它做版式会让
            // 放大后整页重新排版。所以只要格式给得出提示，就一律以提示为准。
            int hw = 0, hh = 0;
            if (book_->image_size_hint(src, hw, hh) && hw > 0 && hh > 0) {
                if (it == img_cache_.end()) {
                    // 不需要同步解码整页；先落一条“仅尺寸”缓存，首次绘制再取像素。
                    DecodedImg img;
                    img.w = hw;
                    img.h = hh;
                    img_put(key, std::move(img));
                    img_evict();
                    it = img_cache_.find(key);
                }
                img_touch(key);
                sz.width = static_cast<litehtml::pixel_t>(hw);
                sz.height = static_cast<litehtml::pixel_t>(hh);
                return;
            }
        }
        if (it == img_cache_.end()) {
            load_image_impl(src, baseurl);
            it = img_cache_.find(key);
        }
        if (it != img_cache_.end()) {
            img_touch(key);
            sz.width = static_cast<litehtml::pixel_t>(it->second.w);
            sz.height = static_cast<litehtml::pixel_t>(it->second.h);
        }
    }

    // 图片采样上下文：页族书整幅就是页面位图；<=64px 的小图按线稿处理（放大保锐）；
    // 其余按照片。采样器阈值本身在 render::pick_sampler，这里只负责选对上下文。
    render::ScaleContext image_scale_context(const DecodedImg& img) const {
        if (book_ && book_->is_paged()) return render::ScaleContext::PageBitmap;
        if (img.w > 0 && img.h > 0 && img.w <= 64 && img.h <= 64)
            return render::ScaleContext::InlineLineArt;
        return render::ScaleContext::InlinePhoto;
    }

    void draw_image_impl(const litehtml::background_layer& layer, const std::string& url,
                         const std::string& base_url, const litehtml::clipping* clip) {
        render::ScopedClip clip_scope(rt_, clip);
        if (url.empty()) return;
        if (!book_ && !is_data_uri(url.c_str())) return;
        const std::string base = !base_url.empty() ? base_url : resource_base();
        const std::string key = base + "|" + url;
        auto it = img_cache_.find(key);
        if (it == img_cache_.end() || it->second.w <= 0 || it->second.h <= 0) {
            load_image_impl(url.c_str(), base_url.c_str());
            it = img_cache_.find(key);
        }
        if (it == img_cache_.end() || it->second.w <= 0 || it->second.h <= 0)
            return;
        // 页族书按「这一张在屏幕上实际画多长」决定解码尺寸：放大时才会重解更大的一版，
        // 缩小/常规视口不再白解 2400px。
        const int want_long_side = page_target_for_box(layer.border_box, paint_scale());
        if (want_long_side > 0) last_page_target_ = want_long_side;
        // 头信息命中但像素未解码：先取后台预解码结果，未命中再同步解。
        if (it->second.rgba.empty()) {
            if (take_prefetched(key)) {
                it = img_cache_.find(key);
            }
            if (it != img_cache_.end() &&
                (it->second.rgba.empty() ||
                 !image_is_enough(it->second, want_long_side))) {
                if (!ensure_image_full(key, want_long_side)) {
                    it = img_cache_.find(key);
                    if (it == img_cache_.end() || it->second.rgba.empty()) return;
                }
            }
            if (it == img_cache_.end() || it->second.rgba.empty()) return;
        } else if (!image_is_enough(it->second, want_long_side)) {
            if (!ensure_image_full(key, want_long_side)) return;
            it = img_cache_.find(key);
            if (it == img_cache_.end() || it->second.rgba.empty()) return;
        }
        img_touch(key);
        // 必须走带源像素尺寸的 draw_image 通道：draw_image_rgba 原语仅有目标盒 w/h，
        // 按目标网格假定源尺寸；图片被 CSS 缩放（如 DjVu 整页扫描 max-width:100%）时
        // 源缓冲与盒尺寸不一致，会误采样为左上裁剪块（GUI 整幅暗块根因）。
        rt_->draw_image(layer, key, it->second.rgba.data(),
                        static_cast<std::size_t>(it->second.w) * 4,
                        it->second.w, it->second.h, image_scale_context(it->second));
    }
    // 上游 97a0c1ba 起图片走 id：load_image 返回 id，尺寸/绘制收 id。
    // id ↔ "base|src" 的映射在 LitehtmlContainerBase（锁内取值），真实解码/缓存在 impl 里不变。
    litehtml::uint_ptr load_image(const std::string& src, const std::string& baseurl,
                                  bool /*redraw*/) override {
        if (src.empty()) return 0;
        load_image_impl(src.c_str(), baseurl.c_str());
        return register_image(make_image_key(src, baseurl));
    }

    void get_image_size(litehtml::uint_ptr id, litehtml::size& sz) override {
        sz = { 0, 0 };
        const std::string key = image_key(id);
        if (key.empty()) return;
        get_image_size_impl(key_src(key).c_str(), key_base(key).c_str(), sz);
    }

    void draw_image(litehtml::uint_ptr, const litehtml::background_layer& layer, litehtml::uint_ptr id,
                    const litehtml::clipping* clip) override {
        const std::string key = image_key(id);
        if (key.empty()) return;
        draw_image_impl(layer, key_src(key), key_base(key), clip);
    }

    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color,
                         const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        // N2：书内纯色卡片/段落底色随夜间反转（浅底 → 深底）；透明色原样透传。
        const litehtml::web_color c = map_color(color);
        // 圆角：必须走 draw_solid_fill（按 layer.border_radius 裁圆角）。旧实现用
        // fill_rect 的纯矩形，书籍内 CSS 的 border-radius 底色一律渲染成方角，
        // 与同一页里走圆角路径的渐变/图片不一致。
        rt_->draw_solid_fill(layer, c);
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
        // N2：四周边框色随夜间反转（复制一份，逐边 remap，不改 litehtml 入参）。
        litehtml::borders bd = borders;

        bd.left.color   = map_color(bd.left.color);
        bd.top.color    = map_color(bd.top.color);
        bd.right.color  = map_color(bd.right.color);
        bd.bottom.color = map_color(bd.bottom.color);
        rt_->draw_borders(bd, draw_pos, root);
    }
    // CSS opacity：litehtml 在 <1 且建立层叠上下文时成对调用。
    void push_opacity(litehtml::uint_ptr, float opacity) override {
        if (rt_) rt_->push_opacity(opacity);
    }
    void pop_opacity(litehtml::uint_ptr) override {
        if (rt_) rt_->pop_opacity();
    }
    // CSS mask：url 图源在此经图片缓存解码为 RGBA，渐变源交后端解释。
    void push_mask(litehtml::uint_ptr,
                   const std::vector<litehtml::mask_layer>& layers) override {
        if (!rt_) return;
        std::vector<render::MaskLayerPaint> paints;
        paints.reserve(layers.size());
        for (const auto& L : layers) {
            render::MaskLayerPaint p;
            p.border_box = L.border_box;
            p.origin_box = L.origin_box;
            p.clip_box = L.clip_box;
            p.no_clip = L.no_clip;
            p.repeat = L.repeat;
            p.mode = L.mode;
            p.composite = L.composite;
            p.source = &L.source;
            if (L.source.type == litehtml::image::type_url && L.source.image_id.has_value()) {
                // 上游 97a0c1ba 起遮罩图给的是 image_id（与 background 同一条 load_image 注册表）。
                const std::string key = image_key(*L.source.image_id);
                if (key.empty()) { return; }
                auto it = img_cache_.find(key);
                if (it == img_cache_.end()) {
                    load_image_impl(key_src(key).c_str(), key_base(key).c_str());
                    it = img_cache_.find(key);
                }
                if (it != img_cache_.end() && it->second.w > 0 && it->second.h > 0) {
                    // 布局期只取了头信息，这里必须把像素解出来，否则 rgba 为空、
                    // 后端 make_mask_image_shader 拿到 nullptr 整个遮罩层被丢弃。
                    if (it->second.rgba.empty()) {
                        if (!take_prefetched(key)) (void)ensure_image_full(key);
                        it = img_cache_.find(key);   // 取图可能触发淘汰，迭代器需重取
                    }
                    if (it != img_cache_.end() && !it->second.rgba.empty()) {
                        img_touch(key);
                        p.rgba = it->second.rgba.data();
                        p.img_w = it->second.w;
                        p.img_h = it->second.h;
                        p.stride = static_cast<std::size_t>(it->second.w) * 4;
                    }
                }
            }
            paints.push_back(std::move(p));
        }
        rt_->push_mask(paints);
    }
    void pop_mask(litehtml::uint_ptr) override {
        if (rt_) rt_->pop_mask();
    }
    // CSS box-shadow：颜色随夜间反转，几何由后端按圆角盒外/盒内绘制。
    void draw_box_shadow(litehtml::uint_ptr, const litehtml::position& box,
                         const litehtml::border_radiuses& radius,
                         const litehtml::shadow_paint& shadow,
                         const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        litehtml::shadow_paint sp = shadow;
        sp.color = map_color(sp.color);
        rt_->draw_box_shadow(box, radius, sp);
    }
    // 新版 litehtml：表单控件的两个标记由容器绘制（最简几何，避免控件空白）。
    void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position& pos,
                              const litehtml::web_color& color,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        const litehtml::web_color c = map_color(color);
        const float w = static_cast<float>(pos.width);
        const float h = static_cast<float>(pos.height);
        const float s = std::max(2.0f, std::min(w, h) * 0.22f);
        rt_->fill_rect(static_cast<float>(pos.x) + (w - s * 2.0f) * 0.5f,
                       static_cast<float>(pos.y) + (h - s) * 0.5f,
                       s * 2.0f, s, c);
    }
    void draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position& pos,
                              const litehtml::web_color& color,
                              const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        const litehtml::web_color c = map_color(color);
        const float inset = std::max(2.0f, static_cast<float>(pos.width) * 0.22f);
        rt_->fill_rect(static_cast<float>(pos.x) + inset,
                       static_cast<float>(pos.y) + inset,
                       static_cast<float>(pos.width) - inset * 2.0f,
                       static_cast<float>(pos.height) - inset * 2.0f, c);
    }
    // ---- 原生内联 SVG（新版 litehtml 的 svg_* 三钩子）----
    litehtml::uint_ptr svg_load(const char* code) override {
        if (!code || !*code) return 0;
        // 内联 <svg><image xlink:href=相对路径>：lunasvg 无 base-URI，先把包内
        // 位图内联为 data URI（与外部 .svg 文件同口径）。fixed-layout 日文书
        // 整章就是一个包图 SVG，不内联则整章空白。
        std::string svg(code);
        if (book_ && svg.find("href") != std::string::npos) {
            const std::string base = resource_base();
            svg = srmath::inline_svg_external_images(
                svg, [&](const std::string& href, std::vector<std::uint8_t>& bytes) {
                    if (href.empty()) return false;
                    bytes = book_->get_binary(base, href);
                    return !bytes.empty();
                });
        }
        const std::uint64_t id = svg_cache_.load(svg);
        if (id == 0) {
            // 只在内联 SVG 加载失败时打一条：零墨迹的三种可能（源头截断 / 解析失败 /
            // 图元不可见）用这一行就能区分，不必反复改代码试。
            std::fprintf(stderr, "[svg] inline load failed: len=%zu head=%.120s\n",
                         svg.size(), svg.c_str());
        }
        return static_cast<litehtml::uint_ptr>(id);
    }
    // 原生内联 SVG：共享 LitehtmlContainerBase 的缓存/尺寸/绘制；此处仅覆盖
    // 夜间亮度重映射（黑图标在深底上需反色）。
    render::IRenderTarget* svg_target() override { return rt_; }
    void svg_draw(litehtml::uint_ptr, litehtml::uint_ptr id, const litehtml::position& pos,
                  const litehtml::web_color& color, const litehtml::svg_paint& /*fill*/,
                  const litehtml::clipping* clip) override {
        render::ScopedClip clip_scope(rt_, clip);
        // 夜间模式与其它文本/图形一致做亮度重映射（否则黑图标在深底上不可见）。
        const litehtml::web_color c = map_color(color);
        const render::SvgCache::Raster* r = svg_cache_.render(
            static_cast<std::uint64_t>(id),
            static_cast<int>(pos.width), static_cast<int>(pos.height), c.to_string());
        // 诊断（SR_SVG_TRACE=1）：零墨迹时区分「盒为 0」「裁剪为空」「栅格为空」三种。
        static bool traced_draw = false;
        if (!traced_draw && std::getenv("SR_SVG_TRACE")) {
            traced_draw = true;
            std::fprintf(stderr,
                         "[svg] svg_draw id=%llu pos=%.1f,%.1f %.1fx%.1f color=%s "
                         "clip=%s raster=%dx%d\n",
                         static_cast<unsigned long long>(id),
                         static_cast<double>(pos.x), static_cast<double>(pos.y),
                         static_cast<double>(pos.width), static_cast<double>(pos.height),
                         c.to_string().c_str(),
                         clip ? "yes" : "null",
                         r ? r->width : 0, r ? r->height : 0);
        }
        if (!r) return;
        const float ox = static_cast<float>(pos.x) + (static_cast<float>(pos.width) - r->width) * 0.5f;
        const float oy = static_cast<float>(pos.y) + (static_cast<float>(pos.height) - r->height) * 0.5f;
        // 诊断（SR_SVG_TRACE=1）：把「栅格是否有内容」与「往哪画」分开记录。
        // alpha_sum==0 说明墨迹从未存在（颜色/图元问题）；alpha_sum>0 但画布无墨迹
        // 说明合成/变换丢图（图像类图元整层问题）。
        static bool traced_blit = false;
        if (!traced_blit && std::getenv("SR_SVG_TRACE")) {
            traced_blit = true;
            long long alpha_sum = 0;
            std::size_t nonzero = 0;
            for (std::size_t i = 3; i < r->rgba.size(); i += 4) {
                if (r->rgba[i]) { ++nonzero; alpha_sum += r->rgba[i]; }
            }
            std::fprintf(stderr,
                         "[svg] blit %zux%zu at %.1f,%.1f (pos %.1f,%.1f %.1fx%.1f) "
                         "alpha_sum=%lld nonzero=%zu\n",
                         r->rgba.size() / 4u / static_cast<std::size_t>(r->height ? r->height : 1),
                         r->height, static_cast<double>(ox), static_cast<double>(oy),
                         static_cast<double>(pos.x), static_cast<double>(pos.y),
                         static_cast<double>(pos.width), static_cast<double>(pos.height),
                         alpha_sum, nonzero);
        }
        rt_->draw_image_rgba(ox, oy, static_cast<float>(r->width), static_cast<float>(r->height),
                             r->rgba.data(), static_cast<std::size_t>(r->width) * 4u,
                             static_cast<int>(r->height));
    }
    void clear_svg_cache() { svg_cache_.clear(); }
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
                // 逐个保留原始空白字符：换行/制表符是 white-space:pre 换行与缩进的前提，
                // 统一压成空格会让 pre 段落塌成一行。
                on_space(litehtml::utf32_to_utf8(std::u32string(1, c)).c_str());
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
        const bool cssOn = cfg_snapshot_ ? snap_enable_css_ : g_cfg.enableCSS;
        if (!book_ || !cssOn) return;
        const std::string base = baseurl.empty() ? resource_base() : baseurl;
        auto bin = book_->get_binary(base, url);
        if (!bin.empty()) {
            text.assign(bin.begin(), bin.end());
            // 书源 CSS 归一化：厂商前缀属性改名到引擎认识的无前缀名、overflow-x/y 折叠成
            // overflow。不在表里的属性名会被 litehtml 静默丢弃（语料实测 32.4% 的书带
            // letter-spacing、7.6% 带 -webkit-/-moz- 前缀的可修复属性），详见 CssCompat.h。
            text = bookcss::normalize(text);
            // 回填解析后的 CSS 文件路径：后续 @import/@font-face/url() 须相对
            // CSS 所在目录解析（litehtml 契约：baseurl 为 in/out）。不回填则
            // 嵌套资源按调用方基址（常为章节目录）解析，跨目录字体/子表全部丢失。
            baseurl = book_->resolve_path(base, url);
        }
    }
    void get_viewport(litehtml::position& client) const override {
        const float vw = layout_w_ > 0 ? static_cast<float>(layout_w_) : static_cast<float>(w_);
        client = { 0, 0, vw, static_cast<float>(h_) };
    }
    litehtml::element::ptr create_element(const char* tag, const litehtml::string_map&,
                                          const std::shared_ptr<litehtml::document>& doc) override {
        // 原生 MathML：<math> 交给 el_math（其余标签仍走内置元素）。
        // 命名空间前缀（EPUB 常见的 <mml:math>）按本地名匹配，否则整段数学会
        // 退化成普通 inline HTML 文本（间距全丢、用正文字体）。
        if (tag && *tag) {
            const char* colon = std::strchr(tag, ':');
            const char* local = colon ? colon + 1 : tag;
            if (std::strcmp(local, "math") == 0) return std::make_shared<srmath::el_math>(doc);
        }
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
        set_book_at(std::move(b), std::string());
    }
    // worker 用：绑定书同时显式给出资源基址，manifest 字体枚举不读 Book 当前目录。
    void set_book_at(std::shared_ptr<Book> b, std::string base) {
        book_ = std::move(b);
        resource_base_ = std::move(base);
        img_cache_.clear();
        img_order_.clear();
        img_bytes_ = 0;
        if (pf_) {
            std::lock_guard<std::mutex> lk(pf_->mtx);
            pf_->gen.fetch_add(1);   // 在途预解码结果作废
            pf_->ready.clear();
            pf_->dims.clear();
            pf_->queued.clear();
        }
        reset_fonts();
        register_manifest_fonts();
    }

    // N2：宿主合成页（主页/错误页，颜色已按 Theme token 适配）不参与夜间重映射；
    // 仅书内文档走颜色反转。由 render_current_chapter 按 g_host.active->book 是否在位设置。
    void set_host_page(bool host_page) { host_page_ = host_page; }

    // ---- P3b：内嵌字体注册链路（manifest 枚举 + @font-face 钩子）----
    void reset_fonts() {
        cleanup_legacy_font_cache();
        pending_fonts_.clear();
        pending_alias_.clear();
        pending_local_.clear();
        seen_font_urls_.clear();
        // 去重表与「后端里还留着上一本私有字面」的标记必须一起重置：换书后同名同大小的
        // 字面属于**新书**，不能因为键相同就被跳过（那会把上一本的字面当成本书的）。
        font_seen_.clear();
        privateFontsDirty_ = true;
    }

    // 开书后遍历 manifest 字体资源（EPUB/MOBI 通吃），字节留内存待登记；
    // 仅内存解析失败时才落临时目录回退。
    void register_manifest_fonts() {
        if (!book_) return;
        const auto& items = book_->get_ocf_package().manifest;
        const std::string base = resource_base();
        const auto t0 = std::chrono::steady_clock::now();
        for (const auto& it : items) {
            if (!looks_like_font(it.href)) continue;
            // EPUB 的 manifest href 已是包内绝对路径（OPF 解析期拼好），须按绝对路径
            // 取；仍按当前基址相对取一次作兜底（MOBI 等相对 href 形态）。
            auto bin = book_->get_binary("", it.href);
            if (bin.empty()) bin = book_->get_binary(base, it.href);
            if (bin.empty()) continue;
            append_unique_font(std::move(bin), it.href);
        }
        global_font_register_us() += static_cast<long long>(
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
    }


    // @font-face 钩子（litehtml 解析 CSS 时回调）：包内 url() 源登记待加载，
    // 并把 CSS 族名 → 待加载字体索引写入别名表；local() 为系统族名，跳过由系统回退。
    void on_font_face(const litehtml::font_face_descriptor& face,
                      const std::string& baseurl) override {
        if (!book_ || face.family.empty()) return;
        const std::string base = baseurl.empty() ? resource_base() : baseurl;
        for (const auto& src : face.sources) {
            if (!src.local.empty()) {
                pending_local_[face.family].push_back(src.local);
                continue;
            }
            if (src.url.empty()) continue;
            if (seen_font_urls_.count(src.url) != 0) continue;
            auto bin = book_->get_binary(base, src.url);
            if (bin.empty()) continue;
            // manifest 已登记过同一个字面（同名同大小）时不再重复登记，只补别名：
            // 这一条正是「4505 次 → 十几次」的来源。
            const std::size_t size = bin.size();
            const std::size_t before = pending_fonts_.size();
            append_unique_font(std::move(bin), src.url);
            const std::size_t idx = pending_fonts_.size() != before
                                        ? pending_fonts_.size() - 1
                                        : find_pending_by_key(src.url, size);
            if (idx != static_cast<std::size_t>(-1))
                pending_alias_[face.family].push_back(idx);
        }
        // 解析期即刻同步：createFromString 内部会在下方显式 sync 之前就触发
        // create_font，@font-face 别名若此时未进度量，会被系统回退字面抢先命中。
        sync_private_fonts();
    }

    // 把待登记私有字体/别名表同步进后端度量（换书先 clear，避免上一书字面串入）。
    void sync_private_fonts() {
        if (!m_) return;
        ++global_font_sync_calls();
        // 本函数在开书窗口里会被调用上百次（CSS 每命中一处 @font-face 一次）。旧实现每次
        // 都 clear_private_fonts() 再把全部待登记字面重解析一遍——实测
        // add_private_font_memory 被调用 4505 次、合计约 1.65 s，真正首次解析只有 21 次。
        // 现在：只有「有新字面 / 别名表变了 / local() 表变了 / 换过书」才动手，
        // 且只登记还没登记过的字面（pf.memory_ok 即登记成功的标记）。
        const std::size_t aliasEntries = count_alias_entries(pending_alias_);
        const std::size_t localEntries = count_alias_entries(pending_local_);
        if (dedup_enabled() && !privateFontsDirty_ && !any_font_pending() &&
            aliasEntries == syncedAliasEntries_ && localEntries == syncedLocalEntries_)
            return;
        const auto tSync = std::chrono::steady_clock::now();
        // 书的 @font-face / 别名表一变，公式宽度口径就变了：公式排版缓存整体作废。
        srmath::clear_layout_cache();
        // 验收 A/B 口径：SR_NO_PRIVATE_FONTS=1 时跳过包内 @font-face/清单字体登记，
        // 仅留系统回退字面，用于同一二进制下"私有字体生效前后"对照。
        const bool skipPrivate = std::getenv("SR_NO_PRIVATE_FONTS") != nullptr;
        // 只有换书（或关掉去重做旧口径对照）才需要清空后端私有字面。
        const bool reloadAll = privateFontsDirty_ || !dedup_enabled();
        if (reloadAll) {
            ++global_font_reset_calls();   // 「一份后端字面表被清空」的次数，进不等式的右因子
            m_->clear_private_fonts();
            privateFontsDirty_ = false;
            if (!dedup_enabled())
                for (auto& pf : pending_fonts_) pf.memory_ok = false;   // 旧口径：全部重解析
        }
        int registeredNow = 0;
        if (!skipPrivate) {
            // A5-6：先走内存通道（字节不落盘直解析）；woff/woff2 先在内存解码为
            // sfnt（FreeType 表重建）再登记；解析失败给出明确提示。
            for (auto& pf : pending_fonts_) {
                if (pf.memory_ok) continue;   // 已登记过：不重复解析
                std::shared_ptr<const std::vector<std::uint8_t>> bytes = pf.bin;
                if (bytes && srfont::is_container_font(bytes->data(), bytes->size())) {
                    std::vector<std::uint8_t> sfnt;
                    std::string derr;
                    if (srfont::decode_container_font(*bytes, sfnt, &derr)) {
                        plat::debug_log("woff decoded: " + pf.href + " -> sfnt " +
                               std::to_string(sfnt.size()) + " bytes");
                        bytes = std::make_shared<const std::vector<std::uint8_t>>(
                            std::move(sfnt));
                    } else {
                        plat::debug_log("woff decode failed: " + pf.href + " (" + derr + ")");
                    }
                }
                pf.memory_ok = bytes && !bytes->empty() &&
                    (++global_font_add_calls(),
                     m_->add_private_font_memory(bytes->data(), bytes->size()));
                if (pf.memory_ok) {
                    pf.bin = std::move(bytes);   // 别名表按登记字节匹配
                    ++registeredNow;
                    continue;
                }
                const bool woff2 = pf.href.size() >= 5 &&
                    pf.href.compare(pf.href.size() - 5, 5, ".woff2") == 0;
                plat::debug_log("private font load failed: " + pf.href +
                       (woff2 ? " (woff2 解码/解析失败)" : " (woff/ttf/otf 解析失败)"));
            }
            render::FontMemoryAliasMap aliasMem;
            for (const auto& entry : pending_alias_) {
                for (std::size_t idx : entry.second) {
                    if (idx >= pending_fonts_.size()) continue;
                    const PendingFont& pf = pending_fonts_[idx];
                    if (pf.memory_ok && pf.bin) aliasMem[entry.first].push_back(pf.bin);
                }
            }
            m_->set_font_memory_alias_map(&aliasMem);
        }
        // local() 系统族名表：不受 SR_NO_PRIVATE_FONTS 影响（不涉及包内资源）。
        m_->set_font_local_alias_map(&pending_local_);
        m_->reset_font_cache();
        syncedAliasEntries_ = aliasEntries;
        syncedLocalEntries_ = localEntries;
        if (fontTraceEnabled()) {
            plat::debug_log("[fonts] add_calls=" + std::to_string(global_font_add_calls().load()) +
                            " registered_now=" + std::to_string(registeredNow) +
                            " sync_calls=" + std::to_string(global_font_sync_calls().load()) +
                            " pending=" + std::to_string(pending_fonts_.size()) +
                            " unique=" + std::to_string(font_seen_.size()) +
                            " containers=" + std::to_string(global_container_count().load()) +
                            " resets=" + std::to_string(global_font_reset_calls().load()) +
                            " dedup=" + (dedup_enabled() ? "1" : "0"));
        }
        global_font_sync_us() += static_cast<long long>(
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - tSync).count());
    }

    // 登记一个待加载字面；「同一个字面」只登记一次（判定口径见 FontDedup.h）。
    // 返回 true 表示确实是新加的。
    bool append_unique_font(std::vector<std::uint8_t>&& bin, const std::string& href) {
        if (!book_ || bin.empty()) return false;
        const std::size_t size = bin.size();
        if (dedup_enabled()) {
            for (const auto& e : font_seen_) {
                if (fontdedup::same_font(e.href, e.size, href, size)) {
                    seen_font_urls_.insert(href);
                    return false;
                }
            }
            font_seen_.push_back(FontSeen{ href, size });
        }
        seen_font_urls_.insert(href);
        auto bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(bin));
        pending_fonts_.push_back(PendingFont{ std::move(bytes), href, false });
        return true;
    }

    // 已登记的同一个字面下标（@font-face 引用 manifest 里已登记的字面时用）。
    std::size_t find_pending_by_key(const std::string& href, std::size_t size) const {
        for (std::size_t i = 0; i < pending_fonts_.size(); ++i)
            if (fontdedup::same_font(pending_fonts_[i].href, size, href, size)) return i;
        return static_cast<std::size_t>(-1);
    }

    // 进程级计数（UI 容器 + 各 worker 容器合计；验收断言读这个）。
    static std::atomic<int>& global_font_add_calls() {
        static std::atomic<int> v{ 0 };
        return v;
    }
    static std::atomic<int>& global_font_sync_calls() {
        static std::atomic<int> v{ 0 };
        return v;
    }
    static std::atomic<long long>& global_font_register_us() {
        static std::atomic<long long> v{ 0 };
        return v;
    }
    static std::atomic<long long>& global_font_sync_us() {
        static std::atomic<long long> v{ 0 };
        return v;
    }
    // 进程内构造过的容器个数。字面登记是**每个容器一遍**（每份后端字体表各自需要），
    // 所以「累计登记次数」的结构性下限 = 唯一字面数 × 容器个数，这个数用来核对它。
    static std::atomic<int>& global_container_count() {
        static std::atomic<int> v{ 0 };
        return v;
    }
    // 后端私有字面表被清空（重建）的次数。每清一次，那个容器就要把自己那份字面
    // 重新登记一遍，所以「每容器每字面一次」这条不变量的右因子是容器数 + 清空次数。
    static std::atomic<int>& global_font_reset_calls() {
        static std::atomic<int> v{ 0 };
        return v;
    }

    // ---- 去重开关与观测（A/B 同源对照 + 验收断言用）----
    // SR_FONT_DEDUP=0 → 回到旧口径：不去重 + 每次 sync 全量重登记。
    static bool dedup_enabled() {
        static const bool on = [] {
            const char* v = std::getenv("SR_FONT_DEDUP");
            return !(v && *v && std::string(v) == "0");
        }();
        return on;
    }
    static bool fontTraceEnabled() {
        static const bool on = [] {
            const char* v = std::getenv("SR_FONT_TRACE");
            return v && *v && std::string(v) != "0";
        }();
        return on;
    }
    template <typename Map>
    static std::size_t count_alias_entries(const Map& m) {
        std::size_t n = 0;
        for (const auto& e : m) n += e.second.size();
        return n;
    }
    bool any_font_pending() const {
        for (const auto& pf : pending_fonts_) if (!pf.memory_ok) return true;
        return false;
    }

public:
    // 验收口径：add_private_font_memory 的累计调用次数 / sync 累计次数 / 待登记字面数。
    // 计数是**进程级**的：开书路径上 UI 容器与排版 worker 容器各有一份实例，
    // 只数当前实例会把 worker 那边几百次重登记漏掉（实测 UI 容器 font_sync=0 而
    // 真正干活的 worker 容器才是热路径），所以这里数全局。
    int font_add_calls() const { return global_font_add_calls().load(); }
    int font_sync_calls() const { return global_font_sync_calls().load(); }
    std::size_t font_pending_count() const { return pending_fonts_.size(); }
    int container_count() const { return global_container_count().load(); }
    // 本容器去重表里的「唯一字面」个数。验收不变量：每个容器每张字面只登记一次，
    // 即 add_calls <= 唯一字面数 × 容器数；这个数是那条不等式的右因子。
    std::size_t font_unique_count() const { return font_seen_.size(); }
    // 开书分段「注册」口径（进程级累计）：manifest 字面读入 / 后端登记实际工作量。
    // UI 容器与各 worker 容器各登记一部分，只数当前实例会漏掉 worker 那侧。
    double font_register_ms() const { return global_font_register_us().load() / 1000.0; }
    double font_sync_ms() const { return global_font_sync_us().load() / 1000.0; }

    // B5：图片窗枚举章节已解码图片（只读视图；key = base|src）。
    const std::unordered_map<std::string, DecodedImg>& images() const { return img_cache_; }
    // 文档里**引用过**的图片键，按 <img> 在文档中的出现顺序（去重）。与 img_cache_
    // （解码缓存，绘制到才建条目）是两件事：图片查看器该按「文档有没有这张图」
    // 列举，而不是按「用户滚没滚到」。只存键，不解码。
    const std::vector<std::string>& image_keys() const { return doc_img_keys_; }

private:
    // N2：重映射门控 = 夜间开关打开 且 当前不是宿主合成页。
    bool remap_enabled() const { return night_remap_on() && !host_page_; }

    // 阶段 F：主题内容色统一映射入口。替代散落的 nightcolor::remap(color, remap_enabled())
    // 调用——门控与映射策略集中于此（token 管底色、本入口管内容色，均由 is_dark() 驱动）。
    // 反相为纯函数（仅依赖输入色），故按 RGBA 缓存结果，避免逐 draw-call 重复 HSL 计算。
    litehtml::web_color map_color(const litehtml::web_color& c)
    {
        if (!remap_enabled()) return c;
        if (c.alpha == 0 || c.is_current_color) return c;   // 同 invert_lightness passthrough
        const std::uint32_t key = (static_cast<std::uint32_t>(c.alpha) << 24) |
                                  (static_cast<std::uint32_t>(c.red) << 16) |
                                  (static_cast<std::uint32_t>(c.green) << 8) |
                                  static_cast<std::uint32_t>(c.blue);
        auto it = color_map_cache_.find(key);
        if (it != color_map_cache_.end()) return it->second;
        const litehtml::web_color out = nightcolor::invert_lightness(c);
        color_map_cache_.emplace(key, out);
        return out;
    }
    // 颜色反相缓存（RGBA→web_color 值）。反相为纯函数，缓存永久有效；规模受文档颜色种类限制。
    std::unordered_map<std::uint32_t, litehtml::web_color> color_map_cache_;

    render::IMetrics* m_;
    render::IRenderTarget* rt_;
    // 由 shared 所有者创建的容器（预排版 worker 文档）自己保留 metrics/target 所有权：
    // 容器会随文档被搬进宿主持久保活，而 owner 可能先于它释放（退出阶段
    // prelayout_clear_all 清掉 worker 池后再析构宿主文档），裸指针随即悬垂，
    // delete_font/draw 命中已释放对象 → 0xC0000005。
    std::shared_ptr<render::IMetrics> own_metrics_;
    std::shared_ptr<render::IRenderTarget> own_target_;
    std::shared_ptr<Book> book_;
    bool host_page_ = false;
    std::string base_url_;
    std::string resource_base_;   // worker job 显式章节目录（空 = Book 当前目录）
    bool cfg_snapshot_ = false;
    int snap_font_size_ = 16;
    std::string snap_font_name_;
    std::string snap_default_family_;
    bool snap_enable_css_ = true;
    std::function<void(const std::string&, const litehtml::element::ptr&)> anchor_sink_;
    std::function<void(const std::string&)> cursor_sink_;
    std::function<void(const litehtml::element::ptr&)> hover_anchor_sink_;
    std::function<void(const litehtml::element::ptr&)> hover_image_sink_;
    std::function<void()> hover_leave_sink_;
    std::unordered_map<std::string, DecodedImg> img_cache_;
    std::list<std::string> img_order_;   // LRU 顺序：front 最久未用
    // 预算申报与统计（命中/未命中计数供 SR_MEM_TRACE 展示）
    ImageBudgetBridge img_budget_{this};
    std::uint64_t img_last_use_ = 0;
    std::uint64_t img_hits_ = 0;
    std::uint64_t img_misses_ = 0;
    std::uint64_t img_evicts_ = 0;
    int w_, h_;
    int layout_w_ = 0;
    // A5-6：待登记内嵌字体——字节保留走内存通道（add_private_font_memory），
    // temp_path 仅作内存解析失败时的文件回退（临时文件仍由 write_font_temp 落盘）。
    // 字体字节常驻内存；解析失败不落盘（文件回退与内存通道等价）。
    struct PendingFont {
        std::shared_ptr<const std::vector<std::uint8_t>> bin;
        std::string href;
        bool memory_ok = false;
    };
    // 「这个来源已经见过」：名字键 + 字节数（同一本书内有效，换书时清空）。
    struct FontSeen { std::string href; std::size_t size = 0; };
    std::vector<FontSeen> font_seen_;
    bool privateFontsDirty_ = true;        // 后端私有字面需要清空后重建（换书/首次）
    std::size_t syncedAliasEntries_ = 0;   // 上次同步时的别名表条目数（变更判据）
    std::size_t syncedLocalEntries_ = 0;   // 上次同步时的 local() 族名条目数
    std::vector<PendingFont> pending_fonts_;
    std::unordered_map<std::string, std::vector<std::size_t>> pending_alias_;   // family → 待加载字体索引
    std::unordered_map<std::string, std::vector<std::string>> pending_local_;   // family → local() 系统族名
    std::unordered_set<std::string> seen_font_urls_;
};

} // namespace ui_portable
