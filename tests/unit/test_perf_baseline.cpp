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
//      6. 基线回归（2026-12-19）：测量结果与 tests/perf/perf-baseline.json 比对，
//         超阈值的指标落 FAIL 并让 ctest 变红（细节见下方 compare_baseline 注释）。
//
// 用法：test_perf_baseline [testdata_dir] [out_dir] [--update-baseline]
//       test_perf_baseline --open-trace <open_trace.txt>
// 环境：SR_PERF_FRAMES=N（默认 30）；SR_PERF_PASSES=N 每本跑几次取最小（默认 2）；
//       SR_PERF_FILTER=格式名（可选，单格式复测）；SR_PERF_STRICT=1 启用判红。
//       SR_PERF_BASELINE=<path> 换基线文件；SR_PERF_UPDATE=1 等价 --update-baseline；
//       SR_PERF_SCALE=2.5 覆写阈值倍数；SR_PERF_FORCE_ENFORCE=1 机器被抢时仍判红。
//       --open-trace 模式：SR_BUDGET_FIRST_FRAME_MS / SR_BUDGET_TOTAL_MS 超限退出码 1。
// 退出码：默认 advisory —— 0 = 通过/仅警告（超阈值只 WARN）；SR_PERF_STRICT=1 时
//         有指标超阈值才 exit 1。
// CTest：注册为 perf_baseline（LABELS perf，`ctest -LE perf` 可排除）。
// ============================================================
#include "../Platform/OutputDir.h"
#include "../Render/HeadlessRenderer.h"
#include "../Render/SdlBackend.h"
#include "../Book/BookFactory.h"
#include "../Book/Book.h"
#include "../App/AppSettings.h"
#include "../Core/Theme.h"
#include "../Book/TextUtil.h"
#include "ImageIdTable.h"

#include <stb_image.h>
#include <lunasvg.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <string>
#include <thread>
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
    void draw_text(litehtml::uint_ptr, const char* text, const litehtml::draw_text_opt& opt) override {
        rt_->draw_text(opt.font, text, opt.color, opt.pos);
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

    void load_image_impl(const char* src, const char* baseurl) {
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

    void get_image_size_impl(const char* src, const char* baseurl, litehtml::size& sz) {
        sz = { 0, 0 };
        if (!src || !*src || !book_) return;
        const std::string base = (baseurl && *baseurl) ? baseurl : book_->get_current_dir();
        const std::string key = base + "|" + src;
        auto it = img_cache_.find(key);
        if (it == img_cache_.end()) {
            load_image_impl(src, baseurl);
            it = img_cache_.find(key);
        }
        if (it != img_cache_.end()) {
            sz.width = static_cast<litehtml::pixel_t>(it->second.w);
            sz.height = static_cast<litehtml::pixel_t>(it->second.h);
        }
    }

    void draw_image_impl(const litehtml::background_layer& layer, const std::string& url,
                         const std::string& base_url, const litehtml::clipping* /*clip*/) {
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
    // 上游 97a0c1ba 起图片走 id；键仍是 "base|src"。
    litehtml::uint_ptr load_image(const std::string& src, const std::string& baseurl, bool) override {
        if (src.empty()) return 0;
        load_image_impl(src.c_str(), baseurl.c_str());
        return image_ids_.id_for(baseurl + "|" + src);
    }
    void get_image_size(litehtml::uint_ptr id, litehtml::size& sz) override {
        sz = { 0, 0 };
        const std::string key = image_ids_.key_of(id);
        if (key.empty()) return;
        const std::size_t bar = key.find('|');
        get_image_size_impl(key.c_str() + (bar == std::string::npos ? 0 : bar + 1),
                            bar == std::string::npos ? "" : key.substr(0, bar).c_str(), sz);
    }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer& layer, litehtml::uint_ptr id,
                    const litehtml::clipping* clip) override {
        const std::string key = image_ids_.key_of(id);
        if (key.empty()) return;
        const std::size_t bar = key.find('|');
        draw_image_impl(layer, key.c_str() + (bar == std::string::npos ? 0 : bar + 1),
                        bar == std::string::npos ? "" : key.substr(0, bar), clip);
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
    testutil::ImageIdTable image_ids_;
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
// SoftwareBackend 退役后固定 SdlRenderTarget。
static FrameSplits paint_frame(render::SdlRenderTarget* rt,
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

    auto metrics = render::create_sdl_metrics();
    auto target = render::create_sdl_target(kViewW, kViewH);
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

// 多次运行取每项最小值：单次计时在共享 4 核机上会出现偶发尖峰（实测同一指标 ratio 可到
// 6–7 而其余正常），最小值才是"这台机器上的真实成本"，尖峰不该算回归。
static void merge_min(PerfRow& a, const PerfRow& b) {
    if (!b.ok) return;
    if (!a.ok) { a = b; return; }
    const auto lo = [](double x, double y) {
        return (y > 0.0 && (x <= 0.0 || y < x)) ? y : x;
    };
    a.load_ms = lo(a.load_ms, b.load_ms);
    a.layout_ms = lo(a.layout_ms, b.layout_ms);
    a.layout2_ms = lo(a.layout2_ms, b.layout2_ms);
    a.first_paint_ms = lo(a.first_paint_ms, b.first_paint_ms);
    a.frame_mean = lo(a.frame_mean, b.frame_mean);
    a.frame_p50 = lo(a.frame_p50, b.frame_p50);
    a.frame_p95 = lo(a.frame_p95, b.frame_p95);
    a.frame_max = lo(a.frame_max, b.frame_max);
    a.drag_frame_mean = lo(a.drag_frame_mean, b.drag_frame_mean);
    a.draw_mean = lo(a.draw_mean, b.draw_mean);
    a.split_begin = lo(a.split_begin, b.split_begin);
    a.split_clear = lo(a.split_clear, b.split_clear);
    a.split_draw = lo(a.split_draw, b.split_draw);
    a.split_end = lo(a.split_end, b.split_end);
    a.split_readback = lo(a.split_readback, b.split_readback);
    a.switch_mean = lo(a.switch_mean, b.switch_mean);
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

// ============================================================================
// 性能基线回归（2026-12-19）：把上面的时序测量固化成阈值比较，让悄悄回退变红。
//
// 口径：
//   - 基线文件是手写 JSON（meta 一层 + rows 每行一条），解析只按行取键值对，
//     不引入第三方 JSON 依赖；同一台机器上 git diff 可读。
//   - 只比较"慢"才有意义的指标（开书/排版/首帧/滚动帧 p50·p95/draw-only/翻章）。
//   - 阈值 = 基线 × scale（Release 2.0 / Debug 3.0），并对 <10ms 的小指标再加 3ms
//     绝对余量，抑制 4 核笔记本上的抖动误报。
//   - 自校准：并行构建/系统负载会把整轮指标一起放大（实测同一棵树 open_ms 13→310ms），
//     故取本轮所有 ratio 的中位数当"机器变慢倍数"除回去，只抓单个指标相对恶化。
//   - 基线由某一台机器录制，元数据记核数/构建类型/平台；三者对不上就只警告不失败
//     （换机器不背锅）。Debug 构建默认只警告，SR_PERF_STRICT=1 才真红。
// ============================================================================
struct BaselineMeta {
    std::unordered_map<std::string, std::string> s;   // platform/build_type/cpu/view/git/recorded_at
    int cores = 0;
    int frames = 0;
};

struct BaselineRow {
    std::string fmt;
    std::string book;
    std::unordered_map<std::string, double> v;
};

// 参与比较的指标：key 是基线文件里的字段名，field 指向 PerfRow 的对应成员。
struct MetricDef {
    const char* key;
    double PerfRow::* field;
};

static const MetricDef kGateMetrics[] = {
    { "open_ms",        &PerfRow::load_ms },
    { "layout_ms",      &PerfRow::layout_ms },
    { "first_paint_ms", &PerfRow::first_paint_ms },
    { "frame_p50_ms",   &PerfRow::frame_p50 },
    { "frame_p95_ms",   &PerfRow::frame_p95 },
    { "draw_mean_ms",   &PerfRow::draw_mean },
    { "switch_mean_ms", &PerfRow::switch_mean },
};

static const char* build_type_name() {
#ifdef SR_BUILD_TYPE
    return SR_BUILD_TYPE;
#elif defined(_DEBUG)
    return "Debug";
#else
    return "Release";
#endif
}

static BaselineMeta current_meta(int frames) {
    BaselineMeta m;
    m.s["platform"] =
#ifdef _WIN32
        "windows";
#else
        "linux";
#endif
    m.s["build_type"] = build_type_name();
    const char* cpu = std::getenv("PROCESSOR_IDENTIFIER");   // Windows 自带；Linux 留空
    m.s["cpu"] = cpu ? cpu : "";
    m.cores = static_cast<int>(std::thread::hardware_concurrency());
    char view[32];
    std::snprintf(view, sizeof(view), "%dx%d", kViewW, kViewH);
    m.s["view"] = view;
#ifdef SR_GIT_HASH
    m.s["git"] = SR_GIT_HASH;
#else
    m.s["git"] = "";
#endif
    m.frames = frames;
    return m;
}

static std::string json_escape_text(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
        else if (static_cast<unsigned char>(c) < 0x20) out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}

static void write_baseline_json(std::ostream& os, const BaselineMeta& m,
                                const std::vector<PerfRow>& rows) {
    os << "{\n";
    os << "  \"schema\": 1,\n";
    os << "  \"meta\": {\n";
    os << "    \"platform\": \"" << json_escape_text(m.s.at("platform")) << "\",\n";
    os << "    \"build_type\": \"" << json_escape_text(m.s.at("build_type")) << "\",\n";
    os << "    \"cpu\": \"" << json_escape_text(m.s.at("cpu")) << "\",\n";
    os << "    \"cores\": " << m.cores << ",\n";
    os << "    \"view\": \"" << json_escape_text(m.s.at("view")) << "\",\n";
    os << "    \"frames\": " << m.frames << ",\n";
    os << "    \"git\": \"" << json_escape_text(m.s.at("git")) << "\",\n";
    os << "    \"recorded_at\": \"" << json_escape_text(m.s.at("recorded_at")) << "\"\n";
    os << "  },\n";
    os << "  \"rows\": [\n";
    char buf[64];
    bool first = true;
    for (const auto& r : rows) {
        if (!r.ok) continue;
        if (!first) os << ",\n";
        first = false;
        os << "    {\"fmt\": \"" << json_escape_text(r.fmt) << "\", \"book\": \""
           << json_escape_text(r.book) << "\"";
        for (const auto& md : kGateMetrics) {
            std::snprintf(buf, sizeof(buf), "%.3f", r.*(md.field));
            os << ", \"" << md.key << "\": " << buf;
        }
        os << "}";
    }
    os << "\n  ]\n}\n";
}

// 单行 JSON 取键值对：{"fmt": "TXT", "load_ms": 1.25} → pairs。
// 只处理本文件写出的形态（无嵌套、无转义字符串），够用且无依赖。
static void json_line_pairs(const std::string& line,
                            std::unordered_map<std::string, std::string>& out) {
    size_t i = 0;
    const size_t n = line.size();
    while (i < n) {
        const size_t q0 = line.find('"', i);
        if (q0 == std::string::npos) break;
        const size_t q1 = line.find('"', q0 + 1);
        if (q1 == std::string::npos) break;
        const std::string key = line.substr(q0 + 1, q1 - q0 - 1);
        i = q1 + 1;
        const size_t colon = line.find(':', i);
        if (colon == std::string::npos) break;
        size_t p = colon + 1;
        while (p < n && (line[p] == ' ' || line[p] == '\t')) ++p;
        std::string val;
        if (p < n && line[p] == '"') {
            const size_t v1 = line.find('"', p + 1);
            if (v1 == std::string::npos) break;
            val = line.substr(p + 1, v1 - p - 1);
            i = v1 + 1;
        } else {
            size_t e = p;
            while (e < n && line[e] != ',' && line[e] != '}') ++e;
            val = line.substr(p, e - p);
            while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) val.pop_back();
            i = e;
        }
        if (!key.empty()) out[key] = val;
    }
}

static bool read_baseline(const fs::path& file, BaselineMeta& meta,
                          std::vector<BaselineRow>& rows) {
    std::ifstream f(file, std::ios::binary);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        std::unordered_map<std::string, std::string> kv;
        json_line_pairs(line, kv);
        if (kv.find("fmt") != kv.end()) {
            BaselineRow r;
            r.fmt = kv["fmt"];
            r.book = kv.count("book") ? kv["book"] : "";
            for (const auto& md : kGateMetrics) {
                auto it = kv.find(md.key);
                if (it != kv.end()) r.v[md.key] = std::atof(it->second.c_str());
            }
            rows.push_back(std::move(r));
            continue;
        }
        if (kv.count("cores")) meta.cores = std::atoi(kv["cores"].c_str());
        if (kv.count("frames")) meta.frames = std::atoi(kv["frames"].c_str());
        for (const char* k : { "platform", "build_type", "cpu", "view", "git", "recorded_at" }) {
            auto it = kv.find(k);
            if (it != kv.end()) meta.s[k] = it->second;
        }
    }
    return !rows.empty();
}

// 比较当前行与基线行，打印 PERF-GATE 行；返回失败条数（致命）。
static int compare_baseline(const fs::path& file, const BaselineMeta& cur,
                            const std::vector<PerfRow>& rows, double scale, bool strict,
                            bool forceEnforce) {
    BaselineMeta base;
    std::vector<BaselineRow> baseRows;
    if (!read_baseline(file, base, baseRows)) {
        std::cout << "PERF-GATE | verdict=NO-BASELINE | file=" << file.u8string()
                  << " | 先用 --update-baseline 录制（本次只测量，不判红）\n";
        return 0;
    }

    const bool isDebug = std::string(build_type_name()) == "Debug";
    const bool compat = base.s.count("platform") && cur.s.count("platform") &&
                        base.s.at("platform") == cur.s.at("platform") &&
                        base.cores == cur.cores &&
                        base.s.count("build_type") &&
                        base.s.at("build_type") == cur.s.at("build_type");
    // 默认 advisory：超阈值只打印 WARN、exit 0；SR_PERF_STRICT=1 才判红。
    // 理由：没有干净负载的机器上让 CI 变红只会训练人忽略红灯。
    bool enforce = strict && compat;

    std::cout << "PERF-GATE | baseline=" << file.u8string()
              << " | recorded_at=" << (base.s.count("recorded_at") ? base.s.at("recorded_at") : "?")
              << " | base_cores=" << base.cores << " cur_cores=" << cur.cores
              << " | base_build=" << (base.s.count("build_type") ? base.s.at("build_type") : "?")
              << " cur_build=" << cur.s.at("build_type")
              << " | scale=" << scale
              << " | mode=" << (enforce ? "enforce" : "warn-only") << "\n";
    if (!compat) {
        std::cout << "PERF-GATE | baseline-mismatch：基线不是本机/本构建类型录的，"
                     "本次只报告不失败（换机器请重录）\n";
    } else if (isDebug && !strict) {
        std::cout << "PERF-GATE | Debug 构建默认只警告（SR_PERF_STRICT=1 可强制判红）\n";
    }

    // 两遍：先聚合所有比较点，再按整轮速度因子归一化后判定。
    struct Cmp { std::string book, key; double base, cur, ratio; };
    std::vector<Cmp> cmps;
    std::vector<double> ratios;
    for (const auto& r : rows) {
        if (!r.ok) continue;
        const BaselineRow* b = nullptr;
        for (const auto& br : baseRows) {
            if (br.fmt == r.fmt && br.book == r.book) { b = &br; break; }
        }
        if (!b) continue;
        for (const auto& md : kGateMetrics) {
            auto it = b->v.find(md.key);
            if (it == b->v.end()) continue;
            const double bv = it->second;
            const double cv = r.*(md.field);
            if (bv <= 0.0 || bv < 0.5 || cv <= 0.0) continue;   // 量级太小，噪声占满
            cmps.push_back({ r.book, md.key, bv, cv, cv / bv });
            ratios.push_back(cv / bv);
        }
    }

    // 本机实测：安静的 Release 跑 ratio 中位数 ≈ 1.0；另一条线程编 Release 时到 1.7–2.3
    // （整轮一起变慢）。所以「中位数 ≥ 1.5」= 这台机器此刻被抢，任何阈值都不可信，只报告；
    // 否则用中位数当归一化因子，抓「单个指标相对恶化」。强制判红用 SR_PERF_FORCE_ENFORCE=1。
    double speedFactor = 1.0;
    bool contended = false;
    if (ratios.size() >= 8) {
        std::vector<double> sorted = ratios;
        std::sort(sorted.begin(), sorted.end());
        const double med = sorted[sorted.size() / 2];
        speedFactor = std::min(std::max(med, 1.0), 1.5);
        contended = med >= 1.5;
    }
    if (contended) {
        std::cout << "PERF-GATE | 本轮 ratio 中位数 " << speedFactor
                  << "x：主机正被别的构建/负载占用，判定降级为只报告"
                     "（SR_PERF_FORCE_ENFORCE=1 可强制判红）\n";
    }
    if (contended && !forceEnforce) enforce = false;

    int checked = 0, fails = 0, warns = 0;
    for (const auto& c : cmps) {
        ++checked;
        const double adj = c.ratio / speedFactor;
        const double limit = c.base * scale + (c.base < 10.0 ? 3.0 : 0.0);
        if (adj > scale) {
            std::cout << "PERF-GATE | book=" << c.book << " | metric=" << c.key
                      << " | base=" << c.base << " | cur=" << c.cur
                      << " | ratio=" << c.ratio << " | adj=" << adj
                      << " | verdict=" << (enforce ? "FAIL" : "warn") << "\n";
            if (enforce) ++fails; else ++warns;
        } else if (c.cur > limit && adj > 1.5) {
            std::cout << "PERF-GATE | book=" << c.book << " | metric=" << c.key
                      << " | base=" << c.base << " | cur=" << c.cur
                      << " | ratio=" << c.ratio << " | adj=" << adj
                      << " | verdict=warn(接近阈值)\n";
            ++warns;
        }
    }
    for (const auto& r : rows) {
        if (!r.ok) continue;
        bool known = false;
        for (const auto& br : baseRows) {
            if (br.fmt == r.fmt && br.book == r.book) { known = true; break; }
        }
        if (!known) {
            std::cout << "PERF-GATE | book=" << r.book << " | metric=* | verdict=warn"
                         " | 基线里没有这本（新增样本请重录基线）\n";
            ++warns;
        }
    }

    std::cout << "PERF-GATE | verdict=" << (fails > 0 ? "FAIL" : "PASS")
              << " | checked=" << checked << " | fails=" << fails
              << " | warns=" << warns << "\n";
    return fails;
}

} // namespace

// ---------------- C4：GUI 开书 trace 阈值检查（--open-trace <file>） ----------------
// 解析 `SR_TRACE=open` 产出的 open_trace.txt（[open#N] stage Xms ...），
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
    const fs::path out = argc > 2 ? fs::path(argv[2]) : plat::output_dir("perf-baseline");
    int frames = 30;
    if (const char* e = std::getenv("SR_PERF_FRAMES")) frames = std::max(5, std::atoi(e));
    const std::string filter = std::getenv("SR_PERF_FILTER") ? std::getenv("SR_PERF_FILTER") : "";

    // 基线回归开关：--update-baseline（或 SR_PERF_UPDATE=1）录制，否则比较。
    bool updateBaseline = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--update-baseline") == 0) updateBaseline = true;
    }
    if (const char* e = std::getenv("SR_PERF_UPDATE")) updateBaseline = updateBaseline || std::atoi(e) != 0;
    const bool strict = std::getenv("SR_PERF_STRICT") ? std::atoi(std::getenv("SR_PERF_STRICT")) != 0 : false;
    // 机器明显被抢时默认降级为只报告；CI/安静环境里强制判红用这个开关。
    const bool forceEnforce =
        std::getenv("SR_PERF_FORCE_ENFORCE") ? std::atoi(std::getenv("SR_PERF_FORCE_ENFORCE")) != 0 : false;
    double scale = std::string(build_type_name()) == "Debug" ? 3.0 : 2.0;
    if (const char* e = std::getenv("SR_PERF_SCALE")) {
        const double v = std::atof(e);
        if (v > 1.0) scale = v;
    }
#ifdef SR_PERF_BASELINE_PATH
    fs::path baselinePath = SR_PERF_BASELINE_PATH;
#else
    fs::path baselinePath = fs::path(td).parent_path() / "tests" / "perf" / "perf-baseline.json";
#endif
    if (const char* e = std::getenv("SR_PERF_BASELINE")) baselinePath = fs::path(std::string(e));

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

    // 每本书跑 SR_PERF_PASSES 次（默认 2），逐指标取最小后记录/比较。
    int passes = 2;
    if (const char* e = std::getenv("SR_PERF_PASSES")) passes = std::max(1, std::atoi(e));
    std::vector<PerfRow> rows;
    for (const auto& c : corpus) {
        if (!filter.empty() && filter != c.fmt) continue;
        const std::string book_path = td + "/" + c.file;
        PerfRow best = run_one(c.fmt, book_path, frames);
        for (int pass = 1; pass < passes; ++pass) {
            merge_min(best, run_one(c.fmt, book_path, frames));
        }
        rows.push_back(best);
        print_row(best);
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

    // ---- 基线回归：录制或比较 ----
    BaselineMeta meta = current_meta(frames);
    {
        const std::time_t now = std::time(nullptr);
        char ts[32] = "";
        std::tm tmv{};
#ifdef _WIN32
        localtime_s(&tmv, &now);
#else
        localtime_r(&now, &tmv);
#endif
        std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tmv);
        meta.s["recorded_at"] = ts;
    }

    // 本次运行的结构化快照（与基线同格式，便于 diff / 归档）
    std::ofstream curSnap(out / "perf-baseline-current.json", std::ios::binary);
    if (curSnap) write_baseline_json(curSnap, meta, rows);

    if (updateBaseline) {
        std::error_code bec;
        if (baselinePath.has_parent_path()) fs::create_directories(baselinePath.parent_path(), bec);
        std::ofstream bf(baselinePath, std::ios::binary);
        if (!bf) {
            std::cerr << "PERF-GATE | 无法写入基线：" << baselinePath.u8string() << "\n";
            return 2;
        }
        write_baseline_json(bf, meta, rows);
        int recorded = 0;
        for (const auto& r : rows) if (r.ok) ++recorded;
        std::cout << "PERF-GATE | verdict=UPDATED | file=" << baselinePath.u8string()
                  << " | rows=" << recorded << " | cores=" << meta.cores
                  << " | build=" << meta.s["build_type"] << "\n";
        return 0;
    }

    const int fails = compare_baseline(baselinePath, meta, rows, scale, strict, forceEnforce);
    return fails > 0 ? 1 : 0;
}
