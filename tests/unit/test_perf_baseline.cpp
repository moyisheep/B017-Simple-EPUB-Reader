// ============================================================
// test_perf_baseline.cpp —— P2 五格式性能基线 + 滚动帧时序离线探针（已注册 CTest，LABELS perf）
//
// 口径（与 GUI 宿主 wx_portable_host.cpp 同一渲染链，无头离屏执行）：
//   1. 打开耗时：BookFactory::create → Book::load 完成回调（load_ms）。
//   2. 首屏耗时：文档 createFromString → render(layout_w) 排版（layout_ms），
//      随后首帧 begin/clear/draw/end/rgba 读回（first_paint_ms）。
//   3. 滚动帧时间：在文档可滚范围内均匀取 N 帧，逐帧复现宿主 on_paint 全链路
//      （begin → clear_background → doc->draw → end → rgba() 读回），
//      记录全帧 mean/p50/p95/max；另记 draw-only 均值隔离光栅本体成本。
//   4. 内存：进程工作集峰值（peak）与预热后稳态（steady，kB）。
//   5. 翻章成本：后续若干章 createFromString+render 均值（switch_mean）。
//
// 用法：test_perf_baseline [testdata_dir] [out_dir]
//       test_perf_baseline --open-trace <sr_open_trace.txt>
// 环境：SR_PERF_FRAMES=N（默认 30）；SR_PERF_FILTER=格式名（可选，单格式复测）。
//       --open-trace 模式：SR_BUDGET_FIRST_FRAME_MS / SR_BUDGET_TOTAL_MS 超限退出码 1。
// 本目标不注册进 CTest（不占用回归用例计数，不拖慢常规 CTest）。
// ============================================================
#include "../Render/HeadlessRenderer.h"
#include "../Render/SkiaBackend.h"
#include "../Book/BookFactory.h"
#include "../Book/Book.h"
#include "../App/AppSettings.h"
#include "../Core/Theme.h"
#include "../Book/TextUtil.h"

#include <stb_image.h>
#include <lunasvg.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <cstdio>
#endif

AppSettings g_cfg;

namespace fs = std::filesystem;
using steady_clock_t = std::chrono::steady_clock;

// ---------------- 进程工作集（peak / steady，kB） ----------------
static long rss_kb(bool peak) {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        const SIZE_T bytes = peak ? pmc.PeakWorkingSetSize : pmc.WorkingSetSize;
        return static_cast<long>(bytes / 1024);
    }
    return -1;
#else
    std::FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return -1;
    char key[64];
    long val = -1;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        if (std::sscanf(line, "%63[^:]: %ld kB", key, &val) == 2) {
            if ((peak && std::strcmp(key, "VmHWM") == 0) ||
                (!peak && std::strcmp(key, "VmRSS") == 0)) {
                break;
            }
        }
    }
    std::fclose(f);
    return val;
#endif
}

// ---------------- 容器：镜像宿主 PortableContainer 的图片解码/缓存链 ----------------
namespace {
struct DecodedImg {
    int w = 0;
    int h = 0;
    std::vector<std::uint8_t> rgba;
};

class PerfContainer final : public litehtml::document_container {
public:
    PerfContainer(render::IMetrics* m, render::IRenderTarget* rt, int w, int h)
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
                   litehtml::web_color color, const litehtml::position& pos,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_text(hFont, text, color, pos);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return m_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override {
        return static_cast<litehtml::pixel_t>(g_cfg.font_size);
    }
    const char* get_default_font_name() const override { return g_cfg.default_font_name.c_str(); }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& marker,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_list_marker(marker);
    }

    void load_image(const char* src, const char* baseurl, bool) override {
        if (!src || !*src || !book_) return;
        const std::string base = (baseurl && *baseurl) ? baseurl : book_->get_current_dir();
        const std::string key = base + "|" + src;
        if ((img_cache_.find(key) != img_cache_.end())) return;

        auto bin = book_->get_binary(base, src);
        DecodedImg img;
        if (!bin.empty()) {
            std::string low = src;
            for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (low.size() >= 4 && low.compare(low.size() - 4, 4, ".svg") == 0) {
                if (auto doc = lunasvg::Document::loadFromData(reinterpret_cast<const char*>(bin.data()), bin.size())) {
                    auto bmp = doc->renderToBitmap();
                    if (bmp.valid() && bmp.width() > 0 && bmp.height() > 0) {
                        img.w = bmp.width();
                        img.h = bmp.height();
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
                    const std::string& url, const std::string& base_url,
                          const litehtml::clipping* /*clip*/) override {
        if (url.empty() || !book_) return;
        const std::string base = !base_url.empty() ? base_url : book_->get_current_dir();
        const std::string key = base + "|" + url;
        auto it = img_cache_.find(key);
        if (it == img_cache_.end() || it->second.w <= 0 || it->second.h <= 0 || it->second.rgba.empty())
            return;
        rt_->draw_image(layer, url, it->second.rgba.data(),
                        static_cast<std::size_t>(it->second.w) * 4,
                        it->second.w, it->second.h);
    }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& layer,
                         const litehtml::web_color& color,
                          const litehtml::clipping* /*clip*/) override {
        rt_->fill_rect(static_cast<float>(layer.border_box.x),
                       static_cast<float>(layer.border_box.y),
                       static_cast<float>(layer.border_box.width),
                       static_cast<float>(layer.border_box.height), color);
    }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::linear_gradient& g,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_linear_gradient(g, layer);
    }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::radial_gradient& g,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_radial_gradient(g, layer);
    }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                             const litehtml::background_layer::conic_gradient& g,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_conic_gradient(g, layer);
    }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders& borders,
                      const litehtml::position& draw_pos, bool root,
                          const litehtml::clipping* /*clip*/) override {
        rt_->draw_borders(borders, draw_pos, root);
    }
        void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position&,
                                  const litehtml::web_color&, const litehtml::clipping*) override {}
        void draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position&,
                                  const litehtml::web_color&, const litehtml::clipping*) override {}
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

struct PerfRow {
    std::string fmt;
    std::string book;
    int spine = 0;
    std::size_t html_bytes = 0;
    float doc_h = 0.0f;
    double load_ms = 0.0;
    double layout_ms = 0.0;
    double layout2_ms = 0.0;   // 同章二次重复排版（host 排版缓存命中后可省去的成本）
    double first_paint_ms = 0.0;
    double frame_mean = 0.0;
    double frame_p50 = 0.0;
    double frame_p95 = 0.0;
    double frame_max = 0.0;
    // 拖拽帧代理：缓存基帧 memcpy + 高亮矩形 alpha 混合（与宿主快速路径同操作集）。
    double drag_frame_mean = 0.0;
    double draw_mean = 0.0;
    // 帧内分段均值（profile 定位热点：begin/clear/draw/end/readback）
    double split_begin = 0.0;
    double split_clear = 0.0;
    double split_draw = 0.0;
    double split_end = 0.0;
    double split_readback = 0.0;
    double switch_mean = 0.0;
    long rss_peak_kb = -1;
    long rss_steady_kb = -1;
    bool ok = false;
    std::string note;
};

constexpr int kViewW = 900;
constexpr int kViewH = 680;

static double ms_since(const steady_clock_t::time_point& t0) {
    return std::chrono::duration<double, std::milli>(steady_clock_t::now() - t0).count();
}

static double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const double idx = p * (static_cast<double>(v.size()) - 1);
    const int lo = static_cast<int>(std::floor(idx));
    const int hi = static_cast<int>(std::ceil(idx));
    if (lo == hi) return v[lo];
    return v[lo] + (v[hi] - v[lo]) * static_cast<double>(idx - lo);
}

// P1 拖拽快速路径代理计时：与 HostContract::on_paint 快速路径同操作集——
// 缓存基帧一次 memcpy（w*h*3）+ N 条行矩形 alpha 混合（a=96，伪主题色）。
// 不含 wx DC blit / 事件派发（平台相关），仅量化 host 侧可优化部分的成本。
static double measure_drag_frame(int frames)
{
    const size_t bytes = static_cast<size_t>(kViewW) * kViewH * 3;
    std::vector<unsigned char> base(bytes, 0x40), frame(bytes);
    struct R { int x0, y0, x1, y1; };
    const R rects[8] = {
        { 24, 96, 640, 112 }, { 24, 140, 610, 156 }, { 24, 184, 660, 200 },
        { 24, 228, 560, 244 }, { 24, 272, 640, 288 }, { 24, 316, 590, 332 },
        { 24, 360, 650, 376 }, { 24, 404, 600, 420 },
    };
    const auto t0 = steady_clock_t::now();
    for (int i = 0; i < frames; ++i) {
        std::memcpy(frame.data(), base.data(), bytes);
        for (const R& r : rects) {
            for (int y = r.y0; y < r.y1; ++y) {
                unsigned char* p = frame.data() + (static_cast<size_t>(y) * kViewW + r.x0) * 3;
                for (int x = r.x0; x < r.x1; ++x, p += 3) {
                    p[0] = static_cast<unsigned char>((p[0] * 159 + 96 * 96) / 255);
                    p[1] = static_cast<unsigned char>((p[1] * 159 + 144 * 96) / 255);
                    p[2] = static_cast<unsigned char>((p[2] * 159 + 192 * 96) / 255);
                }
            }
        }
    }
    const double mean = ms_since(t0) / std::max(1, frames);
    volatile unsigned char sink = frame[0]; (void)sink;   // 防优化掉结果
    return mean;
}

struct FrameSplits {
    double begin = 0.0, clear = 0.0, draw = 0.0, end = 0.0, readback = 0.0;
};

// 复现宿主一帧 on_paint：begin → clear → draw → end → rgba 读回，分段计时。
// 注：rgba() 是具体后端类型面（不在冻结 IRenderTarget 接口上），故按具体目标类型传参；
// SoftwareBackend 退役后固定 SkiaRenderTarget。
static FrameSplits paint_frame(render::SkiaRenderTarget* rt,
                               const litehtml::document::ptr& doc, float scroll_y,
                               double& out_full_ms, double& out_draw_ms) {
    FrameSplits s;
    const auto t0 = steady_clock_t::now();
    rt->begin(kViewW, kViewH);
    const auto t1 = steady_clock_t::now();
    const auto& tok = theme::current();
    rt->clear_background({
        static_cast<std::uint8_t>(tok.content_bg.r * 255.0f),
        static_cast<std::uint8_t>(tok.content_bg.g * 255.0f),
        static_cast<std::uint8_t>(tok.content_bg.b * 255.0f),
        255
    });
    rt->set_transform_scale(1.0f, 1.0f, 0.0f, 0.0f);
    const auto t2 = steady_clock_t::now();
    litehtml::position clip{ 0, 0, static_cast<float>(kViewW), static_cast<float>(kViewH) };
    doc->draw(0, 0, -scroll_y, &clip);
    const auto t3 = steady_clock_t::now();
    rt->end();
    const auto t4 = steady_clock_t::now();
    (void)rt->rgba();   // 宿主 on_paint 读回像素上屏
    const auto t5 = steady_clock_t::now();

    s.begin = std::chrono::duration<double, std::milli>(t1 - t0).count();
    s.clear = std::chrono::duration<double, std::milli>(t2 - t1).count();
    s.draw  = std::chrono::duration<double, std::milli>(t3 - t2).count();
    s.end   = std::chrono::duration<double, std::milli>(t4 - t3).count();
    s.readback = std::chrono::duration<double, std::milli>(t5 - t4).count();
    out_full_ms = ms_since(t0);
    out_draw_ms = s.draw;
    return s;
}

static std::string base_name(const std::string& utf8_path) {
    const size_t slash = utf8_path.find_last_of("/\\");
    return slash == std::string::npos ? utf8_path : utf8_path.substr(slash + 1);
}

static PerfRow run_one(const std::string& fmt, const std::string& utf8_path, int frames) {
    PerfRow row;
    row.fmt = fmt;
    row.book = base_name(utf8_path);

    // 存在性探针（UTF-8 路径边界，避免窄串按 ACP 解释中文文件名）
    {
        std::ifstream probe(bookutil::os_path(utf8_path), std::ios::binary);
        if (!probe) { row.note = "missing"; return row; }
    }

    // 1. 打开耗时（路径为 UTF-8 窄串）
    const auto t_load0 = steady_clock_t::now();
    auto b = BookFactory::create(utf8_path);
    if (!b) { row.note = "factory null"; return row; }
    if (!b->load(utf8_path)) {
        row.note = "load err: " + b->get_error();
        return row;
    }
    row.load_ms = ms_since(t_load0);

    const auto& spine = b->get_spine();
    if (spine.empty()) { row.note = "spine empty"; return row; }

    // 选内容章：前 8 章取 HTML 最大者（对齐 test_linux_book_smoke 口径）
    const int scan = std::min<int>(8, static_cast<int>(spine.size()));
    int best = 0;
    std::size_t best_sz = 0;
    for (int i = 0; i < scan; ++i) {
        const std::string s = b->get_string(spine[static_cast<size_t>(i)].href);
        if (s.size() > best_sz) { best_sz = s.size(); best = i; }
    }
    row.spine = best;
    row.html_bytes = best_sz;
    std::string html = b->get_string(spine[static_cast<size_t>(best)].href);
    if (html.empty()) { row.note = "html empty"; return row; }

    auto metrics = render::create_skia_metrics();
    auto target = render::create_skia_target(kViewW, kViewH);
    PerfContainer container(metrics.get(), target.get(), kViewW, kViewH);
    container.set_book(b);

    const std::string user_css =
        "body{font-size:" + std::to_string(g_cfg.font_size) + "px;line-height:" +
        std::to_string(g_cfg.line_height) + ";margin:16px;}";

    // 2. 首屏：排版 + 首帧
    const auto t_layout0 = steady_clock_t::now();
    auto doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 },
        &container, litehtml::master_css, user_css);
    if (!doc) { row.note = "createFromString null"; return row; }
    const int layout_w = std::max(200, std::min(kViewW, g_cfg.document_width));
    doc->render(static_cast<litehtml::pixel_t>(layout_w));
    row.layout_ms = ms_since(t_layout0);
    row.doc_h = static_cast<float>(doc->height());

    // 同章二次重复排版：宿主排版缓存命中后，这类重复重建可被跳过（避免成本基线）。
    {
        const auto t2 = steady_clock_t::now();
        auto d2 = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 },
            &container, litehtml::master_css, user_css);
        if (d2) d2->render(static_cast<litehtml::pixel_t>(layout_w));
        row.layout2_ms = ms_since(t2);
    }

    double full = 0.0, draw = 0.0;
    paint_frame(target.get(), doc,0.0f, full, draw);
    row.first_paint_ms = full;

    // 预热 3 帧（字体/图片解码缓存热身后再计时）
    const float max_scroll = std::max(0.0f, row.doc_h - static_cast<float>(kViewH));
    for (int i = 0; i < 3; ++i) {
        paint_frame(target.get(), doc,max_scroll * static_cast<float>(i) / 3.0f, full, draw);
    }

    // 3. 滚动帧采样
    std::vector<double> full_frames, draw_frames;
    std::vector<double> sp_begin, sp_clear, sp_draw, sp_end, sp_readback;
    full_frames.reserve(frames);
    draw_frames.reserve(frames);
    for (int i = 0; i < frames; ++i) {
        const float y = max_scroll * static_cast<float>(i) / std::max(1, frames - 1);
        double f = 0.0, d = 0.0;
        const FrameSplits s = paint_frame(target.get(), doc,y, f, d);
        full_frames.push_back(f);
        draw_frames.push_back(d);
        sp_begin.push_back(s.begin);
        sp_clear.push_back(s.clear);
        sp_draw.push_back(s.draw);
        sp_end.push_back(s.end);
        sp_readback.push_back(s.readback);
    }
    row.frame_mean = std::accumulate(full_frames.begin(), full_frames.end(), 0.0) / full_frames.size();
    row.frame_p50 = percentile(full_frames, 0.50);
    row.frame_p95 = percentile(full_frames, 0.95);
    row.frame_max = *std::max_element(full_frames.begin(), full_frames.end());
    row.draw_mean = std::accumulate(draw_frames.begin(), draw_frames.end(), 0.0) / draw_frames.size();
    const auto mean_of = [](const std::vector<double>& v) {
        return v.empty() ? 0.0 : std::accumulate(v.begin(), v.end(), 0.0) / v.size();
    };
    row.split_begin = mean_of(sp_begin);
    row.split_clear = mean_of(sp_clear);
    row.split_draw = mean_of(sp_draw);
    row.split_end = mean_of(sp_end);
    row.split_readback = mean_of(sp_readback);

    // 5. 翻章成本（后续章排版，不绘帧）
    std::vector<double> switches;
    const int next = std::min<int>(static_cast<int>(spine.size()) - 1, best + 4);
    for (int i = best + 1; i <= next; ++i) {
        const std::string ch = b->get_string(spine[static_cast<size_t>(i)].href);
        if (ch.empty()) continue;
        const auto t0 = steady_clock_t::now();
        auto d2 = litehtml::document::createFromString(
            { ch.c_str(), litehtml::encoding::utf_8 },
            &container, litehtml::master_css, user_css);
        if (d2) d2->render(static_cast<litehtml::pixel_t>(layout_w));
        switches.push_back(ms_since(t0));
    }
    if (!switches.empty())
        row.switch_mean = std::accumulate(switches.begin(), switches.end(), 0.0) / switches.size();

    // P1：拖拽快速路径成本代理（基帧 memcpy + 高亮混合），与整帧渲染同单位可比。
    row.drag_frame_mean = measure_drag_frame(frames);

    row.rss_peak_kb = rss_kb(true);
    row.rss_steady_kb = rss_kb(false);
    row.ok = true;
    return row;
}

static void print_row(const PerfRow& r) {
    std::cout << "PERF | fmt=" << r.fmt
              << " | book=" << r.book
              << " | spine=" << r.spine
              << " | html_bytes=" << r.html_bytes
              << " | doc_h=" << static_cast<int>(r.doc_h)
              << " | load_ms=" << r.load_ms
              << " | layout_ms=" << r.layout_ms
              << " | layout2_ms=" << r.layout2_ms
              << " | first_paint_ms=" << r.first_paint_ms
              << " | frame_mean=" << r.frame_mean
              << " | frame_p50=" << r.frame_p50
              << " | frame_p95=" << r.frame_p95
              << " | frame_max=" << r.frame_max
              << " | drag_frame_mean=" << r.drag_frame_mean
              << " | draw_mean=" << r.draw_mean
              << " | split_begin=" << r.split_begin
              << " | split_clear=" << r.split_clear
              << " | split_draw=" << r.split_draw
              << " | split_end=" << r.split_end
              << " | split_readback=" << r.split_readback
              << " | switch_mean=" << r.switch_mean
              << " | rss_peak_kb=" << r.rss_peak_kb
              << " | rss_steady_kb=" << r.rss_steady_kb
              << " | ok=" << (r.ok ? 1 : 0);
    if (!r.note.empty()) std::cout << " | note=" << r.note;
    std::cout << "\n";
}

} // namespace

// ---------------- C4：GUI 开书 trace 阈值检查（--open-trace <file>） ----------------
// 解析 `SR_TRACE=open` 产出的 sr_open_trace.txt（[open#N] stage Xms ...），
// 校验 first_frame / total 阶段预算；超限返回 1，供 nightly/手动回归。
static int check_open_trace(const fs::path& file, double budgetFirstFrameMs,
                            double budgetTotalMs) {
    std::ifstream f(file);
    if (!f) {
        std::cerr << "open-trace: cannot open " << file.u8string() << "\n";
        return 2;
    }
    std::unordered_map<std::string, double> stageMs;
    std::string line;
    int recs = 0;
    while (std::getline(f, line)) {
        const size_t rb = line.find(']');
        if (rb == std::string::npos) continue;
        const size_t sp = line.find(' ', rb + 2);
        if (sp == std::string::npos) continue;
        const std::string stage = line.substr(rb + 2, sp - (rb + 2));
        const size_t msPos = line.find("ms", sp + 1);
        if (msPos == std::string::npos) continue;
        const double ms = std::atof(line.substr(sp + 1, msPos - sp - 1).c_str());
        stageMs[stage] = std::max(stageMs[stage], ms);   // 多本取最差
        ++recs;
    }
    std::cout << "open-trace: " << file.u8string() << " records=" << recs << "\n";
    for (const char* k : { "load", "stats", "toc_build", "apply", "first_frame", "words" }) {
        auto it = stageMs.find(k);
        if (it != stageMs.end())
            std::cout << "  " << k << "=" << it->second << "ms\n";
    }
    int bad = 0;
    const auto fail = [&](const char* k, double budget) {
        if (budget <= 0.0) return;
        auto it = stageMs.find(k);
        if (it == stageMs.end()) return;
        if (it->second > budget) {
            std::cerr << "open-trace: BUDGET EXCEEDED " << k << "=" << it->second
                      << "ms > " << budget << "ms\n";
            ++bad;
        }
    };
    fail("first_frame", budgetFirstFrameMs);
    fail("first_frame", budgetTotalMs);
    return bad == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc > 2 && std::strcmp(argv[1], "--open-trace") == 0) {
        const double bFirst = std::getenv("SR_BUDGET_FIRST_FRAME_MS")
            ? std::atof(std::getenv("SR_BUDGET_FIRST_FRAME_MS")) : 0.0;
        const double bTotal = std::getenv("SR_BUDGET_TOTAL_MS")
            ? std::atof(std::getenv("SR_BUDGET_TOTAL_MS")) : 0.0;
        return check_open_trace(fs::path(argv[2]), bFirst, bTotal);
    }
    const std::string td = argc > 1 ? argv[1] : "data";
    const fs::path out = argc > 2 ? fs::path(argv[2]) : fs::path("test-output");
    int frames = 30;
    if (const char* e = std::getenv("SR_PERF_FRAMES")) frames = std::max(5, std::atoi(e));
    const std::string filter = std::getenv("SR_PERF_FILTER") ? std::getenv("SR_PERF_FILTER") : "";

    struct Corpus { const char* fmt; const char* file; };
    const std::vector<Corpus> corpus = {
        { "PDF",   "Robin Williams Design Workshop, - Robin Williams.pdf" },
        { "PDF",   "sample2.pdf" },
        { "EPUB",  "PRINCIPLES OF GEOLOGY - Charles Lyell.epub" },
        { "EPUB",  "The Science of Good Cooking - Cook's Illustrated.epub" },
        { "DJVU",  "All the Mathematics You Missed - Garrity T.A., Pedersen L. -.djvu" },
        { "DJVU",  "test.djvu" },
        { "MOBI",  "Li Xiang Guo  (Shang Wu Yi Yi S - Bai La Tu  (Plato).mobi" },
        { "MOBI",  "Perspective Without Pain (North - Phil Metzger.azw3" },
        { "TXT",   "斗罗大陆.txt" },
        { "TXT",   "big_test.txt" },
    };

    std::cout << "perf harness | testdata=" << td << " | frames=" << frames << "\n";
    theme::apply(theme::LIGHT);

    std::vector<PerfRow> rows;
    for (const auto& c : corpus) {
        if (!filter.empty() && filter != c.fmt) continue;
        const std::string book_path = td + "/" + c.file;
        PerfRow r = run_one(c.fmt, book_path, frames);
        rows.push_back(r);
        print_row(r);
    }

    // 汇总表（人类可读）
    std::cout << "\n== SUMMARY (ms; RSS kB) ==\n";
    std::cout.precision(2);
    for (const auto& r : rows) {
        if (!r.ok) {
            std::cout << r.fmt << "  " << r.book << "  [SKIP/FAIL] " << r.note << "\n";
            continue;
        }
        std::cout << r.fmt << "  " << r.book << "\n"
                  << "    load=" << r.load_ms << "  layout=" << r.layout_ms
                  << "  first_paint=" << r.first_paint_ms << "\n"
                  << "    frame mean/p50/p95/max=" << r.frame_mean << "/" << r.frame_p50
                  << "/" << r.frame_p95 << "/" << r.frame_max
                  << "  draw_only=" << r.draw_mean
                  << "  switch=" << r.switch_mean << "\n"
                  << "    RSS peak/steady=" << r.rss_peak_kb << "/" << r.rss_steady_kb << "\n";
    }

    // 机器可读快照落盘（报告取数依据）
    std::error_code ec;
    fs::create_directories(out, ec);
    std::ofstream snap(out / "perf-baseline-rows.txt", std::ios::binary);
    if (snap) {
        snap << "frames=" << frames << " view=" << kViewW << "x" << kViewH << "\n";
        for (const auto& r : rows) {
            snap << "PERF | fmt=" << r.fmt << " | book=" << r.book
                 << " | spine=" << r.spine << " | html_bytes=" << r.html_bytes
                 << " | doc_h=" << static_cast<int>(r.doc_h)
                 << " | load_ms=" << r.load_ms << " | layout_ms=" << r.layout_ms
                 << " | layout2_ms=" << r.layout2_ms
                 << " | first_paint_ms=" << r.first_paint_ms
                 << " | frame_mean=" << r.frame_mean << " | frame_p50=" << r.frame_p50
                 << " | frame_p95=" << r.frame_p95 << " | frame_max=" << r.frame_max
                 << " | drag_frame_mean=" << r.drag_frame_mean
                 << " | draw_mean=" << r.draw_mean
                 << " | split_begin=" << r.split_begin << " | split_clear=" << r.split_clear
                 << " | split_draw=" << r.split_draw << " | split_end=" << r.split_end
                 << " | split_readback=" << r.split_readback
                 << " | switch_mean=" << r.switch_mean
                 << " | rss_peak_kb=" << r.rss_peak_kb << " | rss_steady_kb=" << r.rss_steady_kb
                 << " | ok=" << (r.ok ? 1 : 0);
            if (!r.note.empty()) snap << " | note=" << r.note;
            snap << "\n";
        }
    }
    return 0;
}
