// ImageViewer.cpp — 见 ImageViewer.height。
#include "ImageViewer.h"

#include "HostImageUtil.h"
#include "HostInternal.h"
#include "ImgChainProbe.h"   // SIMP-38：open → first_paint 时间戳
#include "ThemeManager.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Render/ImageScaler.h"
#include "../Render/SdlFont.h"   // 夜间图片调暗增益（与阅读页同一条）

#include "../Widgets/Widgets.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <cstring>
#include <string>
#include <vector>

namespace imgview {
namespace {

class ViewerWindow;

struct Viewer {
    widgets::Widget* frame = nullptr;   // 独立顶层弹出窗口
    widgets::Widget* panel = nullptr;   // 弹窗内的绘制/输入面板（= frame 本身）
    std::vector<std::uint8_t> rgba;   // 源图（straight alpha）
    union { int w = 0; int width; };
    union { int h = 0; int height; };
    Mode mode = Mode::Fit;
    double dpr = 1.0;
    int client_w = 0, client_h = 0;    // 弹窗客户区（DIP）
    int view_w = 0, view_h = 0;        // 合成帧（物理 px）
    double scale = 1.0;                // 物理 px / 源 px
    // 滚轮连续缩放档：>0 时取代三档公式（fit x 1.15^tick）。换档（set_mode*）清零，
    // 于是「滚轮放大后按 +」不会从 fit 突然跳回去，而是回到该档的确定比例。
    double free_scale = 0.0;
    int dst_x = 0, dst_y = 0, dst_w = 0, dst_h = 0;
    std::vector<std::uint8_t> frame_buf;   // 合成帧 RGBA（物理 px）
    widgets::Bitmap bmp;                // frame_buf 的上屏缓存
    bool frame_dirty = true;
    bool dragging = false;
    bool dragged = false;
    int last_x = 0, last_y = 0;
    std::function<void()> on_close;
    bool notify_on_close = true;
    int theme_sub = 0;
    long long t_open_us = 0;          // SIMP-38：建窗时刻（steady_clock 微秒）
    bool first_paint_logged = false;  // SIMP-38：首帧只记一次
};

Viewer* g_viewer = nullptr;

double mode_scale(const Viewer& v, Mode m) {
    const double vw = std::max(1, v.view_w);
    const double vh = std::max(1, v.view_h);
    switch (m) {
    case Mode::Fit: {
        const double fit = std::min(vw / std::max(1, v.width), vh / std::max(1, v.height));
        return std::min(1.0, fit);   // 小图不放大：交给居中即可
    }
    case Mode::Actual: return 1.0;
    case Mode::Double: return 2.0;
    }
    return 1.0;
}

int clamp_off(int off, int img, int view) {
    if (img <= view) return (view - img) / 2;   // 图不比视口大：居中且不抖
    return std::clamp(off, view - img, 0);
}

// 以物理点 (keep_x, keep_y) 为锚重排：该点下的源图像素在换档前后保持不动。
void relayout(Viewer& v, int keep_x, int keep_y) {
    const double src_x = v.scale > 0.0 ? (keep_x - v.dst_x) / v.scale : v.width * 0.5;
    const double src_y = v.scale > 0.0 ? (keep_y - v.dst_y) / v.scale : v.height * 0.5;
    v.scale = std::max(0.01, v.free_scale > 0.0 ? v.free_scale : mode_scale(v, v.mode));
    v.dst_w = std::max(1, static_cast<int>(std::lround(v.width * v.scale)));
    v.dst_h = std::max(1, static_cast<int>(std::lround(v.height * v.scale)));
    v.dst_x = clamp_off(static_cast<int>(std::lround(keep_x - src_x * v.scale)), v.dst_w, v.view_w);
    v.dst_y = clamp_off(static_cast<int>(std::lround(keep_y - src_y * v.scale)), v.dst_h, v.view_h);
    v.frame_dirty = true;
}

void compose(Viewer& v) {
    if (v.view_w <= 0 || v.view_h <= 0 || v.width <= 0 || v.height <= 0) return;
    const long long t0 = imgprobe::on() ? imgprobe::now_us() : 0;
    const std::size_t px = static_cast<std::size_t>(v.view_w) * static_cast<std::size_t>(v.view_h);
    v.frame_buf.assign(px * 4, 0);
    const theme::ThemeTokens tok = theme::current();
    std::uint8_t bg_r = tok.window_bg.r, bg_g = tok.window_bg.g, bg_b = tok.window_bg.b;
    for (std::size_t i = 0; i < px; ++i) {
        v.frame_buf[i * 4 + 0] = bg_r;
        v.frame_buf[i * 4 + 1] = bg_g;
        v.frame_buf[i * 4 + 2] = bg_b;
        v.frame_buf[i * 4 + 3] = 255;
    }
    render::Surface dst{v.frame_buf.data(), v.view_w, v.view_h,
                        static_cast<std::size_t>(v.view_w) * 4};
    render::Surface src{v.rgba.data(), v.width, v.height, static_cast<std::size_t>(v.width) * 4};
    const render::RectI dst_rect{v.dst_x, v.dst_y, v.dst_w, v.dst_h};
    const render::RectF src_rect{0.0f, 0.0f, static_cast<float>(v.width), static_cast<float>(v.height)};
    // 1:1 档必须逐像素一一对应：Nearest + 整数目标矩形 = 纯拷贝，不引入任何插值。
    const float ratio = static_cast<float>(v.width) / static_cast<float>(std::max(1, v.dst_w));
    const render::Sampler sampler =
        std::fabs(v.scale - 1.0) < 1.0e-6
            ? render::Sampler::Nearest
            : render::pick_sampler(ratio, render::ScaleContext::InlinePhoto);
    // 夜间图片调暗：与阅读页走同一个增益、同样在这一次采样遍历里压暗，
    // 否则弹窗看插图会突然跳回亮色（同一张图两种亮度）。
    render::DimScope dim_scope(render::sdl_detail::image_dim_gain());
    render::blit_scaled(dst, dst_rect, src, src_rect, sampler, 255);
    if (t0) {
        imgprobe::log("compose", imgprobe::fmt("ms=%.3f view=%dx%d img=%dx%d scale=%.4f "
                                               "dst=%d,%d,%d,%d sampler=%d",
                                               static_cast<double>(imgprobe::now_us() - t0) / 1000.0,
                                               v.view_w, v.view_h, v.width, v.height, v.scale, v.dst_x,
                                               v.dst_y, v.dst_w, v.dst_h,
                                               static_cast<int>(sampler)));
    }
}

void viewer_paint(Viewer& v, widgets::Canvas& c) {
    if (!v.panel) return;
    long long tb = 0;
    if (imgprobe::on()) tb = imgprobe::now_us();
    if (!v.frame_buf.empty() && (v.frame_dirty || !v.bmp.ok())) {
        widgets::Image img = host_image::rgba_to_image(v.frame_buf.data(), v.view_w, v.view_h);
        if (img.ok()) {
            v.bmp = widgets::Bitmap(img);
            v.frame_dirty = false;
        }
    }
    if (v.bmp.ok()) c.draw_bitmap_device(v.bmp, 0, 0);
    if (tb && !v.first_paint_logged) {
        v.first_paint_logged = true;
        const long long now = imgprobe::now_us();
        const widgets::Size cs = v.panel->client_size();
        imgprobe::log("first_paint", imgprobe::fmt("d_open_us=%lld bmp_ms=%.3f client=%dx%d "
                                                   "shown=%d",
                                                   now - v.t_open_us,
                                                   static_cast<double>(now - tb) / 1000.0,
                                                   cs.x, cs.y,
                                                   static_cast<int>(v.panel->visible())));
    }
}

void sync_view_metrics(Viewer& v) {
    if (!v.panel) return;
    const widgets::Size sz = v.panel->client_size();
    v.client_w = std::max(1, sz.x);
    v.client_h = std::max(1, sz.y);
    const double dpr = plat::ui_scale_factor();
    v.dpr = dpr > 0.05 ? dpr : 1.0;
    v.view_w = std::max(1, static_cast<int>(std::lround(v.client_w * v.dpr)));
    v.view_h = std::max(1, static_cast<int>(std::lround(v.client_h * v.dpr)));
}

void redraw(Viewer& v) {
    if (!v.panel) return;
    compose(v);
    v.panel->invalidate();
}

// 滚轮缩放：以光标（客户区 DIP）为锚连续缩放，比例 = fit x 1.15^tick。
// 上下界与三档一致地交给 relayout 的钳制（不自己再写一套边界）：
// 下界 = Fit（小图不放大到比适应窗口更小），上界 = 8 物理 px / 源 px。
bool zoom_wheel_at(int client_x, int client_y, int ticks) {
    Viewer* v = g_viewer;
    if (!v || ticks == 0) return false;
    const double fit = mode_scale(*v, Mode::Fit);
    const double base = v->free_scale > 0.0 ? v->free_scale : v->scale;
    const double want = base * std::pow(1.15, static_cast<double>(ticks));
    const double bounded = std::clamp(want, std::min(fit, base), 8.0);
    if (std::fabs(bounded - v->scale) < 1.0e-9 && v->free_scale > 0.0) return false;
    v->free_scale = bounded;
    // 锚点换算成物理 px 再交给 relayout：那一点下的源图像素缩放前后不动。
    const int ax = static_cast<int>(std::lround(client_x * v->dpr));
    const int ay = static_cast<int>(std::lround(client_y * v->dpr));
    relayout(*v, ax, ay);
    redraw(*v);
    return true;
}

class ViewerPanel final : public widgets::Widget {
public:
    ViewerPanel(int px, int py, int cw, int ch)
        : widgets::Widget(nullptr, widgets::Rect(px, py, cw, ch),
                          widgets::kTopLevel | widgets::kWantChars)
    {
    }

    void on_paint(widgets::Canvas& c) override
    {
        if (g_viewer && g_viewer->panel == this) viewer_paint(*g_viewer, c);
    }

    bool on_event(const SDL_Event& e) override
    {
        if (!g_viewer || g_viewer->panel != this) return false;
        Viewer& v = *g_viewer;
        switch (e.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            imgview::close();
            return true;
        case SDL_EVENT_WINDOW_RESIZED:
            sync_view_metrics(v);
            relayout(v, v.view_w / 2, v.view_h / 2);
            redraw(v);
            return false;
        case SDL_EVENT_KEY_DOWN:
            return handle_key(e.key.key);
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT) {
                v.dragging = true;
                v.dragged = false;
                v.last_x = static_cast<int>(e.button.x);
                v.last_y = static_cast<int>(e.button.y);
                return true;
            }
            return false;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                v.dragging = false;
                v.dragged = false;
            }
            return false;
        case SDL_EVENT_MOUSE_MOTION: {
            if (!v.dragging) return false;
            if ((e.motion.state & SDL_BUTTON_LMASK) == 0) return false;
            const int mx = static_cast<int>(e.motion.x);
            const int my = static_cast<int>(e.motion.y);
            const int dx = mx - v.last_x;
            const int dy = my - v.last_y;
            if (dx == 0 && dy == 0) return false;
            v.last_x = mx;
            v.last_y = my;
            v.dragged = true;
            pan_by(dx, dy);
            return true;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            const float dy = e.wheel.y;
            if (dy == 0.0f) return false;
            const int ticks = static_cast<int>(std::lround(dy));
            if (ticks == 0) return false;
            zoom_wheel_at(static_cast<int>(e.wheel.mouse_x),
                          static_cast<int>(e.wheel.mouse_y), ticks);
            return true;
        }
        default:
            return false;
        }
    }
};

// 释放查看器状态（不销毁窗口本体：调用方/关闭链负责 Destroy）。
void release_viewer() {
    Viewer* v = g_viewer;
    if (!v) return;
    g_viewer = nullptr;
    if (v->theme_sub > 0) {
        theme_mgr::unsubscribe(v->theme_sub);
        v->theme_sub = 0;
    }
    v->panel = nullptr;
    v->frame = nullptr;
    // 图像像素必须归还：开/关多次不能一路涨。
    v->rgba.clear();
    v->rgba.shrink_to_fit();
    v->frame_buf.clear();
    v->frame_buf.shrink_to_fit();
    v->bmp = widgets::Bitmap();
    auto cb = std::move(v->on_close);
    const bool notify = v->notify_on_close;
    delete v;
    if (notify && cb) cb();
}

void refresh_theme(Viewer& v) {
    if (v.panel) redraw(v);
}

}  // namespace

void pan_by(int dx_dip, int dy_dip) {
    Viewer* v = g_viewer;
    if (!v) return;
    const int dx = static_cast<int>(std::lround(dx_dip * v->dpr));
    const int dy = static_cast<int>(std::lround(dy_dip * v->dpr));
    const int nx = clamp_off(v->dst_x + dx, v->dst_w, v->view_w);
    const int ny = clamp_off(v->dst_y + dy, v->dst_h, v->view_h);
    if (nx == v->dst_x && ny == v->dst_y) return;   // 到边：不动、不重绘、不抖
    v->dst_x = nx;
    v->dst_y = ny;
    redraw(*v);
}

void set_mode_at(Mode m, int client_x, int client_y) {
    Viewer* v = g_viewer;
    if (!v) return;
    v->mode = m;
    v->free_scale = 0.0;   // 换档即退出滚轮连续档
    const int ax = static_cast<int>(std::lround(client_x * v->dpr));
    const int ay = static_cast<int>(std::lround(client_y * v->dpr));
    relayout(*v, ax, ay);
    redraw(*v);
}

void set_mode(Mode m) {
    Viewer* v = g_viewer;
    if (!v) return;
    set_mode_at(m, v->client_w / 2, v->client_h / 2);
}

bool handle_key(int keycode) {
    Viewer* v = g_viewer;
    if (!v) return false;
    switch (keycode) {
    case SDLK_ESCAPE:
        close();
        return true;
    case SDLK_PLUS:
    case SDLK_EQUALS:
    {
        const Mode next = v->mode == Mode::Fit ? Mode::Actual
                          : v->mode == Mode::Actual ? Mode::Double : Mode::Double;
        set_mode(next);
        return true;
    }
    case SDLK_MINUS:
    case SDLK_UNDERSCORE: {
        const Mode next = v->mode == Mode::Double ? Mode::Actual
                          : v->mode == Mode::Actual ? Mode::Fit : Mode::Fit;
        set_mode(next);
        return true;
    }
    case SDLK_LEFT:
    case SDLK_KP_4: pan_by(60, 0); return true;
    case SDLK_RIGHT:
    case SDLK_KP_6: pan_by(-60, 0); return true;
    case SDLK_UP:
    case SDLK_KP_8: pan_by(0, 60); return true;
    case SDLK_DOWN:
    case SDLK_KP_2: pan_by(0, -60); return true;
    default: return false;
    }
}

bool open(std::vector<std::uint8_t> rgba, int w, int h, void* parent,
          std::function<void()> on_close) {
    if (!parent || w <= 0 || h <= 0 ||
        rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4)
        return false;
    close(false);
    widgets::Widget* anchorWin = static_cast<widgets::Widget*>(parent);
    widgets::Widget* main_frame = anchorWin ? anchorWin->top_level() : nullptr;

    // 初始尺寸：按图像宽高比拟合，不超过主窗口客户区（上限 768×576）；
    // 小图不放大，但窗口不小于 200×150（保持比例）。
    const int kMaxW = 768, kMaxH = 576;
    int main_w = kMaxW, main_h = kMaxH;
    widgets::Point anchor(0, 0);
    if (main_frame) {
        const widgets::Size mcs = main_frame->client_size();
        if (mcs.x > 0) main_w = mcs.x;
        if (mcs.y > 0) main_h = mcs.y;
        anchor = main_frame->rect().top_left();
    } else {
        const widgets::Size asz = anchorWin->client_size();
        if (asz.x > 0) main_w = asz.x;
        if (asz.y > 0) main_h = asz.y;
        anchor = anchorWin->rect().top_left();
    }
    const int avail_w = std::max(160, std::min(kMaxW, main_w));
    const int avail_h = std::max(120, std::min(kMaxH, main_h));
    double s = std::min({1.0, static_cast<double>(avail_w) / w,
                         static_cast<double>(avail_h) / h});
    if (w * s < 200.0 || h * s < 150.0) {
        const double up = std::max(200.0 / w, 150.0 / h);
        s = std::max(s, std::min({up, static_cast<double>(avail_w) / w,
                                  static_cast<double>(avail_h) / h}));
    }
    int cw = std::min(avail_w, std::max(1, static_cast<int>(std::lround(w * s))));
    int ch = std::min(avail_h, std::max(1, static_cast<int>(std::lround(h * s))));
    int px = anchor.x + (main_w - cw) / 2;
    int py = anchor.y + (main_h - ch) / 2;
    if (px < 0) px = 0;
    if (py < 0) py = 0;

    auto* v = new Viewer();
    v->rgba = std::move(rgba);
    v->w = w;
    v->h = h;
    v->on_close = std::move(on_close);

    const std::string title = lang::tr_or("imgview.title", "查看图片");
    auto* panel = new ViewerPanel(px, py, cw, ch);
    panel->set_title(title);
    v->frame = panel;
    v->panel = panel;
    g_viewer = v;

    v->theme_sub = theme_mgr::subscribe([] {
        if (g_viewer) refresh_theme(*g_viewer);
    });

    v->frame_dirty = true;
    v->t_open_us = imgprobe::on() ? imgprobe::now_us() : 0;
    panel->show(true);
    sync_view_metrics(*v);
    // 初始定点：视图中心对应源图中心。
    v->scale = mode_scale(*v, v->mode);
    v->dst_w = std::max(1, static_cast<int>(std::lround(v->w * v->scale)));
    v->dst_h = std::max(1, static_cast<int>(std::lround(v->h * v->scale)));
    v->dst_x = clamp_off((v->view_w - v->dst_w) / 2, v->dst_w, v->view_w);
    v->dst_y = clamp_off((v->view_h - v->dst_h) / 2, v->dst_h, v->view_h);
    panel->set_focus();
    if (v->t_open_us) {
        const widgets::Size cs = panel->client_size();
        imgprobe::log("create", imgprobe::fmt("frame=%p panel=%p at=%d,%d req=%dx%d "
                                              "client=%dx%d view=%dx%d scale=%.4f",
                                              static_cast<void*>(panel),
                                              static_cast<void*>(panel), px, py, cw, ch,
                                              cs.x, cs.y,
                                              v->view_w, v->view_h, v->scale));
    }
    redraw(*v);
    return true;
}

void close(bool notify) {
    Viewer* v = g_viewer;
    if (!v) return;
    v->notify_on_close = notify;
    widgets::Widget* frame = v->frame;
    // 先断开 panel 与 frame 的引用，防止事件循环仍访问已删除的控件
    v->panel = nullptr;
    v->frame = nullptr;
    if (!frame) {
        release_viewer();
        return;
    }
    // 先隐藏窗口再释放，防止 paint 循环访问已析构对象
    frame->show(false);
    release_viewer();
    // 用 App::post 延迟一帧再 delete，让当前事件循环安全完成
    widgets::App::instance().post([frame]() { delete frame; });
}

bool visible() { return g_viewer != nullptr && g_viewer->frame != nullptr; }

bool state(State& out) {
    Viewer* v = g_viewer;
    if (!v) return false;
    out.open = true;
    out.mode = static_cast<int>(v->mode);
    out.scale = v->scale;
    out.dpr = v->dpr;
    out.view_w = v->view_w;
    out.view_h = v->view_h;
    out.client_w = v->client_w;
    out.client_h = v->client_h;
    out.img_w = v->w;
    out.img_h = v->h;
    out.dst_x = v->dst_x;
    out.dst_y = v->dst_y;
    out.dst_w = v->dst_w;
    out.dst_h = v->dst_h;
    out.src_x = v->scale > 0.0 ? (0.0 - v->dst_x) / v->scale : 0.0;
    out.src_y = v->scale > 0.0 ? (0.0 - v->dst_y) / v->scale : 0.0;
    return true;
}

bool save_png(const std::string& utf8_path) {
    Viewer* v = g_viewer;
    if (!v || v->frame_buf.empty()) return false;
    widgets::Image img = host_image::rgba_to_image(v->frame_buf.data(), v->view_w, v->view_h);
    if (!img.ok()) return false;
    return img.save_png(utf8_path);
}

bool save_surface_png(const std::string& utf8_path) {
    Viewer* v = g_viewer;
    if (!v || !v->panel) return false;
    return draw::DumpWindowPng(v->panel, utf8_path);
}

bool has_focus() {
    Viewer* v = g_viewer;
    if (!v || !v->panel) return false;
    return widgets::Widget::focus_widget() == v->panel;
}

// ---- 宿主接线：从正文图片缓存取像素并打开（点击与测试钩子共用）----
bool open_from_cache(const std::string& src_key_or_src, std::function<void()> on_close) {
    const long long t0 = imgprobe::on() ? imgprobe::now_us() : 0;
    ui_portable::PortableContainer* pc = ui_portable::active_doc_container();
    if (!pc || !ui_portable::g_host.canvas) {
        imgprobe::log("cache", imgprobe::fmt("reason=no-container pc=%d canvas=%d src=%.120s",
                                             pc ? 1 : 0, ui_portable::g_host.canvas ? 1 : 0,
                                             src_key_or_src.c_str()));
        return false;
    }
    const auto& imgs = pc->images();
    auto it = imgs.end();
    if (imgs.count(src_key_or_src)) {
        it = imgs.find(src_key_or_src);
    } else {
        const std::string key = pc->current_base_url() + "|" + src_key_or_src;
        if (imgs.count(key)) {
            it = imgs.find(key);
        } else {   // 按 src 子串兜底：测试钩子与 base 不一致时仍能定位
            for (auto cand = imgs.begin(); cand != imgs.end(); ++cand) {
                const std::size_t bar = cand->first.rfind('|');
                const std::string src = bar == std::string::npos ? cand->first
                                                                 : cand->first.substr(bar + 1);
                if (src == src_key_or_src || src.find(src_key_or_src) != std::string::npos) {
                    it = cand;
                    break;
                }
            }
        }
    }
    if (it == imgs.end()) {
        imgprobe::log("cache", imgprobe::fmt("reason=key-miss entries=%zu src=%.120s base=%.80s",
                                             imgs.size(), src_key_or_src.c_str(),
                                             pc->current_base_url().c_str()));
        return false;
    }
    const long long t_dec0 = imgprobe::on() ? imgprobe::now_us() : 0;
    if (!pc->ensure_image_full(it->first)) {   // 头信息条目按需取像素
        imgprobe::log("cache", imgprobe::fmt("reason=decode-fail src=%.120s", it->first.c_str()));
        return false;
    }
    const long long t_dec1 = imgprobe::on() ? imgprobe::now_us() : 0;
    const auto& im = it->second;
    if (im.width <= 0 || im.height <= 0 || im.rgba.empty()) {
        imgprobe::log("cache", imgprobe::fmt("reason=no-pixels src=%.120s w=%d h=%d bytes=%zu",
                                             it->first.c_str(), im.width, im.height, im.rgba.size()));
        return false;
    }
    std::vector<std::uint8_t> pixels = im.rgba;            // 拷贝：查看器要独立持有像素
    widgets::Widget* parent = ui_portable::g_host.canvas;
    const bool ok = open(std::move(pixels), im.width, im.height, parent, std::move(on_close));
    if (t0) {
        imgprobe::log("cache", imgprobe::fmt("reason=ok key=%.120s img=%dx%d decode_ms=%.3f "
                                             "total_ms=%.3f ok=%d",
                                             it->first.c_str(), im.width, im.height,
                                             static_cast<double>(t_dec1 - t_dec0) / 1000.0,
                                             static_cast<double>(imgprobe::now_us() - t0) / 1000.0,
                                             ok ? 1 : 0));
    }
    return ok;
}

int client_w() { return g_viewer ? g_viewer->client_w : 0; }
int client_h() { return g_viewer ? g_viewer->client_h : 0; }

void set_close_callback(std::function<void()> cb) {
    if (g_viewer) g_viewer->on_close = std::move(cb);
}

}  // namespace imgview
