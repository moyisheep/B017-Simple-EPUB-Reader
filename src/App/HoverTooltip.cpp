// HoverTooltip.cpp —— 悬停提示（文本/图片浮层）与悬停文本缓存，从 NavSelection.cpp 拆出。
#include "HostInternal.h"
#include "../Core/Theme.h"      // theme::luma / blend_hit_over / hit_mask_weight（命中底）
#include "../Core/NavHistory.h"   // SIMP-9：正文链接返回栈（navhist::Point/Stack）

#include "HostImageUtil.h"
#include "NavSelectionCount.h"
#include "ImgChainProbe.h"   // SIMP-38：命中矩形与光标坐标同口径取证
#include "PgMath.h"
#include "../Book/TextUtil.h"   // bookutil::item_separator（隐藏文字层分隔符推断）

#include <ctime>            // 复制报告的时间戳

#include "ErrorReport.h"    // 错误报告文本（与错误页共用同一份格式化）

#include <algorithm>   // std::clamp（选区填充色的混合比）
#include <cmath>   // llround：高亮矩形文档→物理像素
#include <deque>
#include <unordered_map>
#include <atomic>
#include <cstdio>


namespace ui_portable {

std::string tip_normalize_ws(const std::string& in)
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

// ---- 锚点就地预览：文本缓存与计数器（SIMP-4 / dwell 预览批） ----------------
// 键 = (文档指针, id)：换章后同一个 fn1 指向不同内容，只用 id 会串。
// 缓存只为把「每次鼠标移动都做一次 select_one」压成「每个不同 id 一次」，
// 命中/未命中计数进状态 dump，用来证明这件事真的发生了。
namespace {
std::unordered_map<std::string, std::string> g_hoverText;
std::deque<std::string> g_hoverTextOrder;
std::atomic<int> g_hoverTextHit{0};
std::atomic<int> g_hoverTextMiss{0};
std::atomic<int> g_hoverSelectOne{0};
constexpr std::size_t kHoverTextCacheMax = 256;

std::string hover_text_key(const void* doc, const std::string& id)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%p#", doc);
    return std::string(buf) + id;
}
} // namespace

int hover_text_cache_hit() { return g_hoverTextHit.load(std::memory_order_relaxed); }
int hover_text_cache_miss() { return g_hoverTextMiss.load(std::memory_order_relaxed); }
int hover_text_select_one_calls() { return g_hoverSelectOne.load(std::memory_order_relaxed); }

// 取目标元素的块级纯文本。找不到目标返回 false（调用方据此**不弹**，
// 绝不回落到链接文字——那会弹出一个「看起来像预览、其实是链接文字」的框）。
bool hover_text_lookup(const void* doc, const std::string& id, std::string& out)
{
    out.clear();
    if (!doc || id.empty() || !g_host.active || !g_host.active->doc) return false;
    const std::string key = hover_text_key(doc, id);
    const auto it = g_hoverText.find(key);
    if (it != g_hoverText.end()) {
        g_hoverTextHit.fetch_add(1, std::memory_order_relaxed);
        out = it->second;
        return !out.empty();
    }
    g_hoverTextMiss.fetch_add(1, std::memory_order_relaxed);
    g_hoverSelectOne.fetch_add(1, std::memory_order_relaxed);
    auto target = g_host.active->doc->root()->select_one(("#" + id).c_str());
    if (!target) return false;
    std::string raw;
    target->get_text(raw);
    out = tip_normalize_ws(raw);
    if (out.empty()) return false;
    if (g_hoverText.size() >= kHoverTextCacheMax && !g_hoverTextOrder.empty()) {
        g_hoverText.erase(g_hoverTextOrder.front());
        g_hoverTextOrder.pop_front();
    }
    g_hoverText.emplace(key, out);
    g_hoverTextOrder.push_back(key);
    return true;
}


// 悬浮提示浮层（SDL3 原生）：一块圆角底 + 单色描边，文字按宽度折行，或显示缩略图。
class TooltipWindow final : public widgets::Widget {
public:
    TooltipWindow()
        : widgets::Widget(nullptr, widgets::Rect(0, 0, 10, 10),
                          widgets::kBorderNone | widgets::kPopup | widgets::kTopLevel)
    {
        show(false);
    }

    void set_text(const std::string& text)
    {
        is_image_ = false;
        text_ = widgets::to_wide(text);
        relayout();
    }

    void set_image(const widgets::Image& img)
    {
        is_image_ = true;
        image_ = img;
        relayout();
    }

    bool has_image() const { return is_image_; }
    widgets::Size content_size() const { return widgets::Size(w_, h_); }

    void place_at(const widgets::Point& p) { set_position(p.x + 12, p.y + 16); }

    void on_paint(widgets::Canvas& c) override
    {
        const theme::ThemeTokens& tk = theme::current();
        c.clear(widgets::rgb(tk.window_bg.r, tk.window_bg.g, tk.window_bg.b));
        c.set_pen(widgets::rgb(tk.border.r, tk.border.g, tk.border.b), 1);
        c.stroke_round(widgets::Rect(0, 0, w_, h_), 4);
        if (is_image_) {
            if (image_.ok()) c.draw_bitmap(widgets::Bitmap(image_), pad_, pad_);
            return;
        }
        widgets::Font f;
        f.px = 12;
        c.set_font(f);
        c.set_text_color(widgets::rgb(tk.text_primary.r, tk.text_primary.g, tk.text_primary.b));
        int y = pad_;
        for (const std::wstring& line : lines_) {
            c.draw_text(line, pad_, y);
            y += line_h();
        }
    }

private:
    int line_h() const { return 18; }
    int pad_ = 8;

    void relayout()
    {
        const int maxW = std::clamp(g_cfg.tooltip_width, 200, 900);
        const int maxH = 240;
        lines_.clear();
        w_ = 0; h_ = 0;
        if (is_image_) {
            w_ = image_.width() + pad_ * 2;
            h_ = image_.height() + pad_ * 2;
            set_size(w_, h_);
            return;
        }
        SDL_Surface* scratch = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
        widgets::Canvas mc(scratch, 1.0);
        widgets::Font f;
        f.px = 12;
        mc.set_font(f);
        std::wstring cur;
        for (wchar_t ch : text_) {
            if (ch == L'\n') {
                lines_.push_back(cur);
                w_ = std::max(w_, mc.measure_text(cur).x);
                cur.clear();
                continue;
            }
            const std::wstring next = cur + ch;
            if (!cur.empty() && mc.measure_text(next).x > maxW - pad_ * 2) {
                lines_.push_back(cur);
                w_ = std::max(w_, mc.measure_text(cur).x);
                cur = std::wstring(1, ch);
            } else {
                cur = next;
            }
        }
        if (!cur.empty()) {
            lines_.push_back(cur);
            w_ = std::max(w_, mc.measure_text(cur).x);
        }
        if (scratch) SDL_DestroySurface(scratch);
        while (static_cast<int>(lines_.size()) * line_h() + pad_ * 2 > maxH && lines_.size() > 1)
            lines_.pop_back();
        w_ += pad_ * 2;
        h_ = static_cast<int>(lines_.size()) * line_h() + pad_ * 2;
        set_size(w_, h_);
    }

    bool is_image_ = false;
    std::wstring text_;
    std::vector<std::wstring> lines_;
    widgets::Image image_;
    int w_ = 0, h_ = 0;
};

widgets::Widget* make_tooltip_window() { return new TooltipWindow(); }

// 浮层显示次数：只给取证用（判「鼠标横扫状态栏不得触发 Show/Hide 循环」）。
static std::atomic<int> g_tooltipShows{ 0 };
int tooltip_show_count() { return g_tooltipShows.load(std::memory_order_relaxed); }
void tooltip_show_count_reset() { g_tooltipShows.store(0, std::memory_order_relaxed); }

// ---- moved from wx_portable_host.cpp line 3287 ----
void hide_tooltip()
{
    if (g_host.tooltip && g_host.tooltip->visible()) g_host.tooltip->show(false);
    if (g_host.tooltipTimer) g_host.tooltipTimer->stop();
}

// ---- moved from wx_portable_host.cpp line 3293 ----
void show_tooltip_now()
{
    if (!g_host.tooltip) return;
    auto* tip = static_cast<TooltipWindow*>(g_host.tooltip);
    if (g_host.tooltipIsImage) {
        if (!g_host.tooltipImage.ok()) return;
        tip->set_image(g_host.tooltipImage);
    } else {
        if (g_host.tooltipPending.empty()) return;
        tip->set_text(g_host.tooltipPending);
    }
    tip->place_at(g_host.tooltipPos);
    if (!tip->visible()) g_tooltipShows.fetch_add(1, std::memory_order_relaxed);
    tip->show(true);
    tip->invalidate();
}

// ---- moved from wx_portable_host.cpp line 3314 ----
void schedule_tooltip(const std::string& text, const widgets::Point& pos, int delayMs)
{
    if (delayMs < 0) {
        if (g_cfg.tooltipCtrlHover && (SDL_GetModState() & SDL_KMOD_CTRL) == 0) {
            hide_tooltip();
            return;
        }
        delayMs = g_cfg.tooltip_delay_ms > 0 ? g_cfg.tooltip_delay_ms : 300;
    }
    g_host.tooltipPending = text;
    g_host.tooltipPos = pos;
    if (g_host.tooltipTimer) {
        g_host.tooltipTimer->stop();
        g_host.tooltipTimer->start(delayMs > 0 ? delayMs : 1, true);
    }
}

// ---- moved from wx_portable_host.cpp line 3325 ----
void hover_anchor_el(const litehtml::element::ptr& el, const widgets::Point& pos)
{
    if (!g_cfg.enableHoverPreview || !el || !g_host.active || !g_host.active->doc) return;
    const char* hrefC = el->get_attr("href");
    const std::string href = hrefC ? hrefC : std::string();
    const std::size_t h = href.find('#');
    if (h == std::string::npos) { hide_tooltip(); return; }        // 没有锚点：不预览
    const std::string chapter = href.substr(0, h);
    const std::string id = href.substr(h + 1);
    if (id.empty()) { hide_tooltip(); return; }
    // 跨章目标（ch02.xhtml#note3）不弹：目标章没预排版就排版等于一次整章开销，
    // 悬停触发它是不可接受的隐形成本（SIMP-4 的核查结论）。
    if (!chapter.empty()) { hide_tooltip(); return; }
    std::string text;
    if (!hover_text_lookup(g_host.active->doc.get(), id, text)) {
        hide_tooltip();                                            // 目标不存在：0 次 Show
        return;
    }
    // 两条并列路径：按住 Ctrl = 立即弹（熟练用户），否则 dwell 400 ms。
    const bool ctrl = g_cfg.tooltipCtrlHover && (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
    schedule_tooltip(text, pos, ctrl ? 0 : 400);
}

// ---- moved from wx_portable_host.cpp line 3356 ----
void hover_image_el(const litehtml::element::ptr& el, const widgets::Point& pos)
{
    PortableContainer* pc = active_doc_container();
    if (!g_cfg.enableHoverPreview || !el || !pc) return;
    const char* srcC = el->get_attr("src");
    if (!srcC || !*srcC) return;
    const std::string src = srcC;
    const std::string key = pc->current_base_url() + "|" + src;
    const auto& imgs = pc->images();
    auto it = imgs.find(key);
    if (it == imgs.end()) {
        for (const auto& kv : imgs) {
            const size_t bar = kv.first.rfind('|');
            if (bar != std::string::npos && kv.first.substr(bar + 1) == src) { it = imgs.find(kv.first); break; }
        }
    }
    if (it == imgs.end()) return;
    if (it->second.rgba.empty()) {
        (void)pc->ensure_image_full(it->first);   // 头信息条目按需取像素
    }
    const auto& im = it->second;
    if (im.width <= 0 || im.height <= 0 || im.rgba.empty()) return;

    // P2-5/L8：单遍 RGBA→widgets::Image（RGB+Alpha 同一循环直接写缓冲），替代原先
    // 「全图 SetRGB 一遍 + 有 alpha 再 SetAlpha 第二遍」的双遍全分辨率循环。
    const widgets::Image srcImg = host_image::rgba_to_image(im.rgba.data(), im.width, im.height);
    if (!srcImg.ok()) return;
    const int maxSide = 160;
    float z = std::min(static_cast<float>(maxSide) / im.width, static_cast<float>(maxSide) / im.height);
    if (z > 1.0f) z = 1.0f;
    const int sw = std::max(1, static_cast<int>(im.width * z));
    const int sh = std::max(1, static_cast<int>(im.height * z));
    widgets::Image scaled(sw, sh);
    if (scaled.ok()) {
        const unsigned char* sp = srcImg.data();
        unsigned char* dp = scaled.data();
        for (int y = 0; y < sh; ++y) {
            const int sy = std::min(im.height - 1, static_cast<int>(y / z));
            for (int x = 0; x < sw; ++x) {
                const int sx = std::min(im.width - 1, static_cast<int>(x / z));
                const std::size_t si = (static_cast<std::size_t>(sy) * im.width + sx) * 3;
                const std::size_t di = (static_cast<std::size_t>(y) * sw + x) * 3;
                dp[di] = sp[si];
                dp[di + 1] = sp[si + 1];
                dp[di + 2] = sp[si + 2];
            }
        }
    }
    g_host.tooltipImage = std::move(scaled);
    g_host.tooltipIsImage = true;
    g_host.tooltipPending.clear();
    schedule_tooltip("", pos);
}

// ---- moved from wx_portable_host.cpp line 3403 ----
void hover_leave() { hide_tooltip(); }

} // namespace ui_portable
