// ============================================================================
// test_layout_invariants.cpp —— 版式不变量（属性测试，SIMP-22 任务二）
//
// 三条历史上真出过事故的不变量，用固定种子的随机参数组合批量跑：
//
//   I1 行末不越界：任意一行最后一个字形的右缘 ≤ 内容盒右缘（半像素容差）。
//   I2 章高自洽：连续滚动的累积高度 == 逐章高度之和；锚点章高 == 该章真实文档高
//                （「ah == doc_h」那一族断言，见 TestHooks 的 flow_plan 转储）。
//   I3 首行缩进不越裁剪区：负 text-indent 的首字不被内容盒裁掉。
//
// 参数轴（xorshift32 固定种子，可复现）：字号 12–32 / 版心宽 400–1200 /
// 中西文间隙 0 或 0.12em / 有无连续标点簇。
//
// 失败时打印**最小复现参数**（种子 + 字号 + 宽 + 间隙 + 文本片段 + 实测/允许值），
// 不是只报「断言失败」。
//
// 度量口径（CREW「同一度量只能有一个来源」）：
//   * 行末右缘用 render::draw_advance_sum（draw_text 的同一份步进和），而不是
//     text_width 的另一条路径——两条口径在非整数缩放下必然按字号系统性错开。
//   * 行末溢出允许量 = 半像素 + （开中西文间隙时）该行汉字↔拉丁边界数 × 间隙。
//     SdlRenderTarget::set_cjk_latin_spacing 的契约就是「只影响绘制笔位、不进版式
//     测量」，因此行末最多累积「边界数 × 间隙」；把该上界写成断言，超界即回归。
//   * 章高一律取 litehtml 真实排版高（document::height()），不估算、不复用缓存。
//   * 每条不变量都先断言「被测对象真的被测量到」（行数/项数/墨迹数 > 0），
//     避免 0 == 0 式空断言。
// ============================================================================

#include "../App/FlowPlan.h"
#include "../App/ScrollMetrics.h"
#include "../Render/HeadlessRenderer.h"
#include "../Render/LitehtmlContainerBase.h"
#include "../Render/RenderInterfaces.h"
#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Render/TextBreak.h"

#include <litehtml/document.h>
#include <litehtml/el_text.h>
#include <litehtml/render_item.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_check = 0;
int g_fail = 0;

void check(bool ok, const char* expr, int line)
{
    ++g_check;
    if (!ok) {
        std::printf("FAIL %s:%d: %s\n", __FILE__, line, expr);
        ++g_fail;
    }
}

// ---- 固定种子随机源（xorshift32：同一 seed 在任何平台复现同一序列）----
struct Rng {
    std::uint32_t s = 0x9E3779B9u;
    explicit Rng(std::uint32_t seed) : s(seed ? seed : 1u) {}
    std::uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    int range(int lo, int hi)  // 闭区间
    {
        return lo + static_cast<int>(next() % static_cast<std::uint32_t>(hi - lo + 1));
    }
    bool coin() { return (next() & 1u) != 0u; }
};

// ---- 一组复现参数 ----
struct Config {
    std::uint32_t seed = 0;
    int font_px = 16;
    int width = 800;
    float cjk_gap_em = 0.0f;     // 中西文间隙（em）
    bool punct_cluster = false;  // 文本里放连续收尾标点（kinsoku 贴附）
    std::string text;            // 最小复现的文本片段
};

void print_config(const char* tag, const Config& c, const char* extra = nullptr)
{
    std::printf("  repro[%s] seed=%u font=%dpx width=%d gap=%.2fem cluster=%d%s%s\n", tag, c.seed,
                c.font_px, c.width, static_cast<double>(c.cjk_gap_em), c.punct_cluster ? 1 : 0,
                extra ? " | " : "", extra ? extra : "");
    std::printf("  text=%.64s%s\n", c.text.c_str(), c.text.size() > 64 ? "…" : "");
}

// ---- 中文正文 + 拉丁词/数字 + 标点（可带连续标点簇）----
std::string make_text(Rng& rng, int width_px, bool punct_cluster)
{
    static const char* kZh[] = {
        "阅读器把版心宽度当作排版约束，行末的字形不得越过内容盒的右缘",
        "行首禁则与行尾禁则合起来保证标点不会孤零零地留在行首或行尾",
        "连续滚动的坐标只有一个来源，任何二次换算都会在章界处露出接缝",
        "首行缩进为负时文字盒左缘落在内容盒之外，裁剪必须让开这块区域",
        "属性测试用固定种子穷举参数，失败时打印能复现的最小参数组合",
    };
    static const char* kEn[] = { "SimpleReader", "layout", "invariant", "PDF",
                                 "FXL", "1234", "EPUB3", "CJK" };
    static const char* kPunct[] = { "，", "。", "；", "：", "！", "？", "、" };
    static const char* kCluster[] = { "……」", "。——", "，」", "！！" };
    const int target_bytes = std::max(120, width_px);   // 3 屏左右的正文
    std::string out;
    int guard = 0;
    while (static_cast<int>(out.size()) < target_bytes && guard++ < 4000) {
        if (rng.range(0, 9) < 7) out += kZh[rng.range(0, 4)];
        else out += kEn[rng.range(0, 7)];
        out += kPunct[rng.range(0, 6)];
        if (punct_cluster && rng.range(0, 2) == 0) out += kCluster[rng.range(0, 3)];
        if (rng.range(0, 3) == 0) out += ' ';
    }
    return out;
}

// ---- litehtml 容器：度量转发给 IMetrics，其余绘制只计数（本文件不断言像素）----
class ProbeContainer final : public render::LitehtmlContainerBase {
public:
    ProbeContainer(render::IMetrics* metrics, int viewport_w, int viewport_h)
        : metrics_(metrics), viewport_w_(viewport_w), viewport_h_(viewport_h)
    {
    }

    int draw_calls = 0;   // 空断言守卫：> 0 说明文档真的被走过绘制

    litehtml::uint_ptr create_font(const litehtml::font_description& descr, const litehtml::document*,
                                   litehtml::font_metrics* fm) override
    {
        return metrics_->create_font(descr, fm);
    }
    void delete_font(litehtml::uint_ptr hFont) override { metrics_->delete_font(hFont); }
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override
    {
        return metrics_->text_width(text, hFont);
    }
    litehtml::pixel_t pt_to_px(float pt) const override { return metrics_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override
    {
        return metrics_->get_default_font_size();
    }
    const char* get_default_font_name() const override { return metrics_->get_default_font_name(); }

    void draw_text(litehtml::uint_ptr, const char*, const litehtml::draw_text_opt&) override
    {
        ++draw_calls;
    }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker&,
                          const litehtml::clipping*) override
    {
        ++draw_calls;
    }
    litehtml::uint_ptr load_image(const std::string& src, const std::string&, bool) override
    {
        (void)src;
        return 0;   // 本测试不断言图片：返回 0 让 litehtml 当作「无图」
    }
    void get_image_size(litehtml::uint_ptr, litehtml::size& sz) override { sz = { 0, 0 }; }
    litehtml::element::ptr create_element(const char*, const litehtml::string_map&,
                                          const std::shared_ptr<litehtml::document>&) override
    {
        return nullptr;   // 用内置元素工厂
    }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer&, litehtml::uint_ptr,
                    const litehtml::clipping*) override
    {
        ++draw_calls;
    }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer&,
                         const litehtml::web_color&, const litehtml::clipping*) override
    {
        ++draw_calls;
    }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                              const litehtml::background_layer::linear_gradient&,
                              const litehtml::clipping*) override
    {
        ++draw_calls;
    }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                              const litehtml::background_layer::radial_gradient&,
                              const litehtml::clipping*) override
    {
        ++draw_calls;
    }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                             const litehtml::background_layer::conic_gradient&,
                             const litehtml::clipping*) override
    {
        ++draw_calls;
    }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders&, const litehtml::position&, bool,
                      const litehtml::clipping*) override
    {
        ++draw_calls;
    }
    void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position&,
                              const litehtml::web_color&, const litehtml::clipping*) override
    {
    }
    void draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position&,
                              const litehtml::web_color&, const litehtml::clipping*) override
    {
    }

    void set_caption(const char*) override {}
    void set_base_url(const char*) override {}
    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
    void on_anchor_click(const char*, const litehtml::element::ptr&) override {}
    void on_mouse_event(const litehtml::element::ptr&, litehtml::mouse_event) override {}
    void set_cursor(const char*) override {}
    void import_css(std::string&, const std::string&, std::string&) override {}
    void get_viewport(litehtml::position& client) const override
    {
        client = { 0, 0, static_cast<litehtml::pixel_t>(viewport_w_),
                   static_cast<litehtml::pixel_t>(viewport_h_) };
    }
    int viewport_width() const { return viewport_w_; }

    void get_media_features(litehtml::media_features& mf) const override
    {
        mf.type = litehtml::media_type_screen;
        mf.width = static_cast<litehtml::pixel_t>(viewport_w_);
        mf.height = static_cast<litehtml::pixel_t>(viewport_h_);
    }
    void get_language(std::string& language, std::string& culture) const override
    {
        language = "zh";
        culture = "CN";
    }

protected:
    render::IRenderTarget* svg_target() override { return nullptr; }

private:
    render::IMetrics* metrics_;
    int viewport_w_;
    int viewport_h_;
};

std::string build_html(const Config& c, const std::string& extra_css = {})
{
    char head[768];
    std::snprintf(head, sizeof(head),
                  "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
                  "html,body{margin:0;padding:0;}"
                  "body{font-family:sans-serif;font-size:%dpx;line-height:1.6;}"
                  "#box{width:%dpx;}%s</style></head><body>"
                  "<div id=\"box\"><p id=\"p1\">",
                  c.font_px, c.width, extra_css.c_str());
    return std::string(head) + c.text + "</p></div></body></html>";
}

// ---- 排版 + 文本项收集（与 ChapterTextIndex 同口径的绝对盒）----
struct Item {
    float bx = 0.0f, by = 0.0f, bw = 0.0f, bh = 0.0f;
    litehtml::uint_ptr font = 0;
    std::string text;
    bool hidden = false;   // 空白项（不绘制）
};

litehtml::position absolute_ri_box(const std::shared_ptr<litehtml::render_item>& ri)
{
    // 与 NavSelection::absolute_ri_box 同一口径：calc_placement 后逐级累加父级 pos。
    litehtml::position p = ri->calc_placement(0, 0);
    for (auto cur = ri->parent(); cur; cur = cur->parent()) {
        p.x += cur->pos().x;
        p.y += cur->pos().y;
    }
    return p;
}

class Harness {
public:
    Harness(const Config& c, int viewport_h = 1600)
        : metrics_(render::create_sdl_metrics()),
          container_(std::make_unique<ProbeContainer>(metrics_.get(), c.width, viewport_h))
    {
    }

    bool layout(const std::string& html)
    {
        doc_ = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 }, container_.get(), litehtml::master_css);
        if (!doc_) return false;
        doc_->render(static_cast<litehtml::pixel_t>(container_->viewport_width()));
        height_ = static_cast<float>(doc_->height());
        return true;
    }

    std::vector<Item> text_items() const
    {
        std::vector<Item> out;
        if (!doc_) return out;
        auto root = doc_->root_render();
        if (!root) return out;
        std::function<void(const std::shared_ptr<litehtml::render_item>&)> walk =
            [&](const std::shared_ptr<litehtml::render_item>& ri) {
                if (!ri) return;
                auto el = ri->src_el();
                if (el && el->is_text() && !ri->skip()) {
                    auto t = std::dynamic_pointer_cast<litehtml::el_text>(el);
                    auto par = el->parent();
                    if (t && par) {
                        // 上游把 display_text() 移进了 protected：改用公开的 rendered_text()。
                        const std::string* drawnp = t->rendered_text();
                        const std::string drawn = drawnp ? *drawnp : std::string();
                        if (!drawn.empty()) {
                            const litehtml::position p = absolute_ri_box(ri);
                            Item item;
                            item.bx = p.x.value();
                            item.by = p.y.value();
                            item.bw = p.width.value();
                            item.bh = p.height.value();
                            item.font = par->css().get_font();
                            item.text = drawn;
                            item.hidden = el->is_white_space() && !t->draws_spaces();
                            if (item.bw > 0.0f && item.bh > 0.0f) out.push_back(item);
                        }
                    }
                }
                for (const auto& child : ri->children()) walk(child);
            };
        walk(root);
        return out;
    }

    // 计数「汉字↔拉丁」边界：绘制笔位在这些边界上额外加 gap（不进版式测量）。
    static int boundary_count(const std::string& text)
    {
        int count = 0;
        std::uint32_t prev = 0;
        for (std::size_t i = 0; i < text.size();) {
            std::uint32_t cp = 0;
            const std::size_t step = render::utf8_next_cp(text.c_str(), text.size(), i, &cp);
            if (step == 0) break;
            if (prev != 0 && render::is_cjk_latin_boundary(prev, cp)) ++count;
            prev = cp;
            i += step;
        }
        return count;
    }

    float height() const { return height_; }
    ProbeContainer& container() { return *container_; }

private:
    std::unique_ptr<render::IMetrics> metrics_;
    std::unique_ptr<ProbeContainer> container_;
    litehtml::document::ptr doc_;
    float height_ = 0.0f;
};

// ============================================================================
// I1：行末不越界
// ============================================================================
void invariant_line_end(const Config& c)
{
    Harness h(c, 2400);
    const std::string html = build_html(c);
    if (!h.layout(html)) {
        check(false, "layout(doc) != null", __LINE__);
        print_config("I1", c, "文档创建失败");
        return;
    }
    const std::vector<Item> items = h.text_items();
    if (items.empty()) {
        check(false, "text items > 0 (空断言守卫)", __LINE__);
        print_config("I1", c, "没有任何文本项");
        return;
    }

    // 按行分组：同一行的文本项 by 相同（±0.5px）。
    std::vector<const Item*> sorted;
    sorted.reserve(items.size());
    for (const Item& it : items) sorted.push_back(&it);
    std::sort(sorted.begin(), sorted.end(), [](const Item* a, const Item* b) {
        if (std::fabs(a->by - b->by) > 0.5f) return a->by < b->by;
        return a->bx < b->bx;
    });

    const float content_right = static_cast<float>(c.width);
    const float gap_px = static_cast<float>(c.font_px) * c.cjk_gap_em;
    int lines = 0;
    int filled_lines = 0;
    float worst_over = 0.0f;
    std::string worst_line;

    for (std::size_t i = 0; i < sorted.size();) {
        const float line_y = sorted[i]->by;
        std::size_t j = i;
        std::string line_text;
        float right = 0.0f;
        while (j < sorted.size() && std::fabs(sorted[j]->by - line_y) <= 0.5f) {
            const Item& it = *sorted[j];
            line_text += it.text;
            if (!it.hidden) {
                const float adv = render::draw_advance_sum(it.font, it.text.c_str(), 1.0f);
                right = std::max(right, it.bx + adv);
            }
            ++j;
        }
        ++lines;
        if (right > content_right * 0.5f) ++filled_lines;   // 该行确实排了内容

        const float allow = 0.5f + gap_px * static_cast<float>(Harness::boundary_count(line_text));
        const float over = right - (content_right + allow);
        if (over > worst_over) {
            worst_over = over;
            worst_line = line_text;
        }
        i = j;
    }

    check(lines >= 3, "I1 至少排出了 3 行（空断言守卫）", __LINE__);
    check(filled_lines >= 3, "I1 至少 3 行排到版心一半以上（空断言守卫）", __LINE__);
    if (worst_over > 0.0f) {
        char extra[192];
        std::snprintf(extra, sizeof(extra),
                      "行末越界 %.2fpx（允许 %.2f = 半像素 + 边界数×间隙）line=\"%.40s…\"",
                      static_cast<double>(worst_over),
                      static_cast<double>(0.5f + gap_px), worst_line.c_str());
        print_config("I1", c, extra);
    }
    check(worst_over <= 0.0f, "I1 行末不越界（字形右缘 ≤ 内容盒右缘 + 半像素 + 间隙上界）", __LINE__);
}

// ============================================================================
// I2：章高自洽（累积高度 == 逐章高度之和；锚点章高 == 该章真实文档高）
// ============================================================================
void invariant_chapter_height(const Config& c)
{
    constexpr int kChapters = 6;
    Rng rng(c.seed ^ 0xA5A5A5A5u);
    std::vector<float> heights;
    std::vector<std::uint32_t> chars;
    for (int i = 0; i < kChapters; ++i) {
        Config cc = c;
        cc.text = make_text(rng, c.width, c.punct_cluster);
        Harness h(cc, 1600);
        if (!h.layout(build_html(cc))) {
            check(false, "layout(chapter doc) != null", __LINE__);
            print_config("I2", cc, "章文档创建失败");
            return;
        }
        heights.push_back(h.height());
        chars.push_back(static_cast<std::uint32_t>(cc.text.size()));
    }

    scrollmetrics::BookMetrics bm(static_cast<float>(c.font_px), 1.6f, 1.0f);
    bm.set_chapters(kChapters, chars);
    for (int i = 0; i < kChapters; ++i) bm.set_measured(i, static_cast<double>(heights[i]));

    // ① 逐章回投必须原样进表（同一度量只能有一个来源）
    for (int i = 0; i < kChapters; ++i) {
        if (std::fabs(bm.height(i) - static_cast<double>(heights[i])) > 1.0e-6) {
            char extra[160];
            std::snprintf(extra, sizeof(extra), "第 %d 章：表内高 %.3f ≠ 文档高 %.3f", i,
                          bm.height(i), static_cast<double>(heights[i]));
            print_config("I2", c, extra);
        }
        check(std::fabs(bm.height(i) - static_cast<double>(heights[i])) <= 1.0e-6,
              "I2 回投后表内章高 == 该章真实文档高", __LINE__);
    }

    // ② 累积高度 == 逐章高度之和
    double sum = 0.0;
    for (float h : heights) sum += static_cast<double>(h);
    const double prefix_end = bm.prefix(kChapters);
    const double total = bm.total();
    if (std::fabs(prefix_end - sum) > 1.0e-6 * std::max(1.0, sum) ||
        std::fabs(total - sum) > 1.0e-6 * std::max(1.0, sum)) {
        char extra[192];
        std::snprintf(extra, sizeof(extra), "prefix(n)=%.3f total=%.3f Σh=%.3f", prefix_end, total, sum);
        print_config("I2", c, extra);
    }
    check(std::fabs(prefix_end - sum) <= 1.0e-6 * std::max(1.0, sum),
          "I2 prefix(n) == Σ 逐章高", __LINE__);
    check(std::fabs(total - sum) <= 1.0e-6 * std::max(1.0, sum), "I2 total() == Σ 逐章高",
          __LINE__);

    // ③ 锚点章：ah == doc_h，且 plan 的锚点切片 y == -local
    const int anchor = rng.range(0, kChapters - 1);
    const double ah = bm.height(anchor);
    const double doc_h = static_cast<double>(heights[static_cast<std::size_t>(anchor)]);
    if (std::fabs(ah - doc_h) > 1.0e-6) {
        print_config("I2", c, "锚点章 ah != doc_h");
    }
    check(std::fabs(ah - doc_h) <= 1.0e-6, "I2 锚点章 ah == doc_h", __LINE__);

    const double vh = static_cast<double>(std::max(1, c.width / 2));   // 视口高取半宽，保证可滚
    const double local = std::clamp(static_cast<double>(rng.range(0, 100)) / 100.0 * ah, 0.0,
                                    std::max(0.0, ah - 1.0));
    // G 的合法域由 FlowPlan.h 写死：G ∈ [0, max(0, total - viewport_height)]。
    // prefix(anchor)+local 在「锚点靠近书末」时会越过 max_global（local 最多到 ah-1），
    // 此时 plan() 按契约把 global 钳下来，计划里的锚点因此是 from_global(clamp(g)) 而不是
    // from_global(前缀+local)。断言必须对着**钳制后**的锚点做，否则是在要求实现接受域外 G。
    const double g_raw = bm.prefix(anchor) + local;
    const double g = flow::clamp_global(bm, g_raw, vh);
    const flow::Anchor at = flow::from_global(bm, g);
    const flow::Plan plan = flow::plan(bm, g, vh);
    check(std::fabs(plan.global - g) <= 1.0e-6, "I2 plan 采纳的 global == 钳制后的 G", __LINE__);

    check(!plan.slices.empty(), "I2 plan 至少产出一个切片（空断言守卫）", __LINE__);
    if (!plan.slices.empty()) {
        const flow::Slice& first = plan.slices.front();
        // 首切片必须是「视口顶所在的那一章」：unit 相同、top == -章内偏移、height == 该章显示高。
        const double at_h = bm.height(at.unit);
        const bool anchor_ok = first.unit == at.unit &&
                               std::fabs(first.top + at.local) <= 1.0e-6 &&
                               std::fabs(first.height - at_h) <= 1.0e-6;
        if (!anchor_ok) {
            char extra[224];
            std::snprintf(extra, sizeof(extra),
                          "锚点切片 unit=%d(期望 %d) top=%.3f(期望 %.3f) h=%.3f(期望 %.3f) "
                          "G=%.3f(原始 %.3f)",
                          first.unit, at.unit, first.top, -at.local, first.height, at_h, g, g_raw);
            print_config("I2", c, extra);
        }
        check(anchor_ok, "I2 锚点切片 unit/top(len=-local)/height(==ah) 自洽", __LINE__);

        // 切片严格衔接 + 可见带无缝覆盖视口
        bool chained = true;
        double prev_bottom = 0.0;
        double covered = 0.0;
        bool have_prev = false;
        for (const flow::Slice& s : plan.slices) {
            if (have_prev && std::fabs(s.top - prev_bottom) > 1.0e-6) chained = false;
            prev_bottom = s.top + s.height;
            covered += s.clip_height;
            have_prev = true;
        }
        if (!chained) print_config("I2", c, "相邻切片 top 不满足 top[i+1] == top[i] + h[i]");
        check(chained, "I2 相邻切片严格衔接（章间无零高间隙/重叠）", __LINE__);
        if (std::fabs(covered - vh) > 0.5) {
            char extra[128];
            std::snprintf(extra, sizeof(extra), "可见带并集 %.3f != 视口 %.3f", covered, vh);
            print_config("I2", c, extra);
        }
        check(std::fabs(covered - vh) <= 0.5, "I2 可见带并集覆盖整个视口", __LINE__);
    }

    // ④ 全表高度 == total（从 0 开始的整篇计划，视口高 = 总高）
    const flow::Plan whole = flow::plan(bm, 0.0, std::max(1.0, total));
    double sum_slices = 0.0;
    for (const flow::Slice& s : whole.slices) sum_slices += s.height;
    if (std::fabs(sum_slices - total) > 1.0e-6 * std::max(1.0, total)) {
        char extra[128];
        std::snprintf(extra, sizeof(extra), "Σ 切片高 %.3f != total %.3f", sum_slices, total);
        print_config("I2", c, extra);
    }
    check(std::fabs(sum_slices - total) <= 1.0e-6 * std::max(1.0, total),
          "I2 全书 Σ 切片高 == total", __LINE__);

    // ⑤ 锚点往返：对**域内**的 G 必须逐位还原（from_global 只按 total 钳，域钳制由调用方做，
    // 所以这里喂的是已经钳过的 g，而不是原始 g_raw——否则是在要求往返把越界值也还回来）。
    const double round_trip = flow::to_global(bm, flow::from_global(bm, g));
    if (std::fabs(round_trip - g) > 1.0e-6) {
        char extra[160];
        std::snprintf(extra, sizeof(extra), "to_global(from_global(%.3f)) = %.3f（原始 G=%.3f）", g,
                      round_trip, g_raw);
        print_config("I2", c, extra);
    }
    check(std::fabs(round_trip - g) <= 1.0e-6, "I2 锚点往返 g → anchor → g 恒等（G 在域内）",
          __LINE__);
}

// ============================================================================
// I3：负 text-indent 的首字不被内容盒裁掉（真实绘制，墨迹判据）
// ============================================================================
// 探针产物目录：按队规只许落工作区内（ctest 的工作目录是构建树 .build/<线程>），
// 不使用系统临时目录（那在工作区外）。
static std::filesystem::path probe_dir()
{
    std::error_code ec;
    const std::filesystem::path d =
        std::filesystem::current_path(ec) / "_testtmp" / "layout_invariants";
    if (ec) return {};
    std::filesystem::create_directories(d, ec);
    return ec ? std::filesystem::path{} : d;
}

// 首行带内的最左墨迹列（-1 = 无墨）。单独实现以避免把后续行的墨迹算进来。
int render_first_band_left(const std::string& html, int width, int height, int& ink_count,
                           bool& ok)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = probe_dir();
    if (dir.empty()) {
        ok = false;
        return -1;
    }
    std::filesystem::create_directories(dir, ec);
    const fs::path ppm = dir / "layout_invariants_band.ppm";
    ok = render::render_html_to_ppm(html, ppm.string(), width, height);
    if (!ok) return -1;

    std::ifstream f(ppm, std::ios::binary);
    if (!f) {
        ok = false;
        return -1;
    }
    std::string magic;
    int w = 0, h = 0, maxv = 0;
    f >> magic >> w >> h >> maxv;
    if (magic != "P6" || w <= 0 || h <= 0) {
        ok = false;
        return -1;
    }
    f.get();
    std::vector<unsigned char> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3);
    f.read(reinterpret_cast<char*>(px.data()), static_cast<std::streamsize>(px.size()));
    if (f.gcount() != static_cast<std::streamsize>(px.size())) {
        ok = false;
        return -1;
    }
    fs::remove(ppm, ec);

    auto dark = [&](int x, int y) {
        const std::size_t i =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 3;
        const int lum = (px[i] * 299 + px[i + 1] * 587 + px[i + 2] * 114) / 1000;
        return lum < 128;
    };
    int top = -1, bottom = -1;
    for (int y = 0; y < h; ++y) {
        bool any = false;
        for (int x = 0; x < w && !any; ++x) any = dark(x, y);
        if (any) {
            if (top < 0) top = y;
            bottom = y;
        } else if (top >= 0) {
            break;
        }
    }
    ink_count = 0;
    if (top < 0) return -1;
    int left = -1;
    for (int y = top; y <= bottom; ++y) {
        for (int x = 0; x < w; ++x) {
            if (!dark(x, y)) continue;
            ++ink_count;
            if (left < 0 || x < left) left = x;
        }
    }
    return left;
}

void invariant_negative_indent(const Config& c)
{
    // 内容盒左缘留 40px padding：负缩进后首字落在 padding 区（内容盒之外），
    // 被裁 = 该区域完全没有墨迹。
    const int pad = 40;
    const int canvas_w = c.width + 20;
    const int canvas_h = std::max(200, c.font_px * 6);

    const std::string css_common =
        "p{margin:0;padding-left:" + std::to_string(pad) + "px;}";

    Config cn = c;
    const std::string html_neg = build_html(cn, css_common + "p{text-indent:-1em;}");
    const std::string html_zero = build_html(cn, css_common + "p{text-indent:0;}");

    int ink_neg = 0, ink_zero = 0;
    bool ok_neg = false, ok_zero = false;
    const int left_neg = render_first_band_left(html_neg, canvas_w, canvas_h, ink_neg, ok_neg);
    const int left_zero = render_first_band_left(html_zero, canvas_w, canvas_h, ink_zero, ok_zero);

    if (!ok_neg || !ok_zero || ink_neg <= 0 || ink_zero <= 0 || left_neg < 0 || left_zero < 0) {
        check(false, "I3 两次渲染都真的画出了墨迹（空断言守卫）", __LINE__);
        print_config("I3", c, "渲染失败或空白");
        return;
    }

    // 负缩进后首字必须真的左移了一段（≈1em），且首行墨量不被削掉。
    const float shift = static_cast<float>(left_zero - left_neg);
    const float want = static_cast<float>(c.font_px) * 0.5f;
    char extra[224];
    std::snprintf(extra, sizeof(extra),
                  "首行最左墨迹: 负缩进 x=%d / 零缩进 x=%d（左移 %.1fpx，期望 ≥ %.1f）墨量 %d vs %d",
                  left_neg, left_zero, static_cast<double>(shift), static_cast<double>(want),
                  ink_neg, ink_zero);
    if (shift < want) print_config("I3", c, extra);
    check(shift >= want, "I3 负缩进的首字真的落在内容盒左侧（未被裁掉）", __LINE__);

    const bool ink_kept = ink_neg >= static_cast<int>(ink_zero * 0.6f);
    if (!ink_kept) print_config("I3", c, extra);
    check(ink_kept, "I3 负缩进后首行墨量不低于零缩进的 60%（首字未被切掉）", __LINE__);
}

// ============================================================================
// I4：词内折行（SIMP-100/101）：63 字德语复合词在 f24 / 568 版心（墨迹宽 725px）下折行，
// 每行右缘 ≤ 版心宽。
// ============================================================================
// 判据来自评审门：f16 放得下，f24 必须 overflow-wrap:break-word 词内折行。
// 真实离屏渲染后按墨迹判：① 至少两条墨迹行带（真的折了，空断言守卫）；
// ② 最右墨迹列 ≤ 版心宽（被切/溢出即红）。
void invariant_long_word_wrap()
{
    const int box_w = 568;
    const int canvas_w = box_w + 60;
    const int canvas_h = 260;
    const std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
        "html,body{margin:0;padding:0;}"
        "body{font-family:sans-serif;font-size:24px;line-height:1.6;width:568px;"
        "overflow-wrap:break-word;}"
        "p{margin:0;}"
        "</style></head><body><p>"
        "Rindfleischetikettierungsüberwachungsaufgabenübertragungsgesetz"
        "</p></body></html>";
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = probe_dir();
    const fs::path ppm = dir / "layout_invariants_longword.ppm";
    if (!render::render_html_to_ppm(html, ppm.string(), canvas_w, canvas_h)) {
        check(false, "I4 render_html_to_ppm 成功", __LINE__);
        return;
    }
    std::ifstream f(ppm, std::ios::binary);
    std::string magic;
    int w = 0, h = 0, maxv = 0;
    f >> magic >> w >> h >> maxv;
    if (magic != "P6" || w <= 0 || h <= 0) {
        check(false, "I4 PPM 头合法", __LINE__);
        return;
    }
    f.get();
    std::vector<unsigned char> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3);
    f.read(reinterpret_cast<char*>(px.data()), static_cast<std::streamsize>(px.size()));
    fs::remove(ppm, ec);
    auto dark = [&](int x, int y) {
        const std::size_t i =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 3;
        const int lum = (px[i] * 299 + px[i + 1] * 587 + px[i + 2] * 114) / 1000;
        return lum < 128;
    };
    int ink = 0, max_x = -1, bands = 0;
    bool in_band = false;
    int blank_rows = 0;
    for (int y = 0; y < h; ++y) {
        bool row_ink = false;
        for (int x = 0; x < w; ++x) {
            if (!dark(x, y)) continue;
            row_ink = true;
            ++ink;
            if (x > max_x) max_x = x;
        }
        if (row_ink) {
            if (!in_band) { ++bands; in_band = true; }
            blank_rows = 0;
        } else if (in_band) {
            if (++blank_rows >= 2) in_band = false;
        }
    }
    check(ink > 0, "I4 渲染真的画出了墨迹（空断言守卫）", __LINE__);
    check(bands >= 2, "I4 63 字德语词在 f24 下真的折成了多行（空断言守卫）", __LINE__);
    if (max_x + 1 > box_w + 1) {
        char extra[160];
        std::snprintf(extra, sizeof(extra), "bands=%d max_x=%d box_w=%d ink=%d", bands, max_x, box_w, ink);
        std::printf("  repro[I4] %s\n", extra);
    }
    check(max_x + 1 <= box_w + 1, "I4 折行后最右墨迹 ≤ 版心宽（+1px 抗锯齿容差）", __LINE__);
}

// ---- 参数组合：固定种子 + 边界值（最小/最大字号与宽）+ 反向用例 ----
std::vector<Config> make_configs()
{
    std::vector<Config> out;
    const std::uint32_t seeds[] = { 1u, 7u, 42u, 1337u, 20261220u, 0xDEADBEEFu };
    for (std::uint32_t seed : seeds) {
        Rng rng(seed);
        Config c;
        c.seed = seed;
        c.font_px = rng.range(12, 32);
        c.width = rng.range(400, 1200);
        c.cjk_gap_em = rng.coin() ? 0.12f : 0.0f;
        c.punct_cluster = rng.coin();
        c.text = make_text(rng, c.width, c.punct_cluster);
        out.push_back(c);
    }
    // 边界值：最小字号+最小宽、最大字号+最大宽（历史上这两端最容易翻车）
    for (const auto& pair : { std::pair<int, int>{ 12, 400 }, std::pair<int, int>{ 32, 1200 } }) {
        Rng rng(static_cast<std::uint32_t>(pair.first * 1000 + pair.second));
        Config c;
        c.seed = static_cast<std::uint32_t>(pair.first * 1000 + pair.second);
        c.font_px = pair.first;
        c.width = pair.second;
        c.cjk_gap_em = 0.12f;
        c.punct_cluster = true;
        c.text = make_text(rng, c.width, c.punct_cluster);
        out.push_back(c);
    }
    return out;
}

} // namespace

int main()
{
    const std::vector<Config> configs = make_configs();
    std::printf("[layout-invariants] %d 组参数 × 3 条不变量\n",
                static_cast<int>(configs.size()));

    for (const Config& c : configs) {
        invariant_line_end(c);
        invariant_chapter_height(c);
        invariant_negative_indent(c);
    }
    invariant_long_word_wrap();

    std::printf("[layout-invariants] checks=%d fail=%d\n", g_check, g_fail);
    return g_fail == 0 ? 0 : 1;
}
