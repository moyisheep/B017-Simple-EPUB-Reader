// C1：从 HostContract.cpp 拆出的预排版控制器（worker 服务 + UI 提交/采纳）。
// C2：任务改投统一 JobQueue（Jump/Current=Interactive，Prefetch=Normal），
//     关停走 job_queue_stop() 的取消+join，不再自持线程。
#include "HostInternal.h"
#include "DocGraveyard.h"
#include "NoticePage.h"
#include "JobQueue.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：行高按设备像素取整
#include "../Engine/MathLayout.h"   // srmath::rewrite_mathjax_scripts
#include "../Core/Lang.h"          // 公式源码标识文案

#include <atomic>
#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include "../Widgets/Widgets.h"

namespace ui_portable {

std::map<int, std::shared_ptr<PrelaidDoc>> g_prelaidDocs;
std::map<int, uint64_t> g_prelaidRequested;
std::vector<std::shared_ptr<PrelaidDoc>> g_prelaidAlive;

static void prelayout_drop_prelaid(std::shared_ptr<PrelaidDoc>& p)
{
    if (p) DocGraveyard::instance().push(std::move(p));
}

static void prelayout_erase_doc_entry(std::map<int, std::shared_ptr<PrelaidDoc>>::iterator it)
{
    prelayout_drop_prelaid(it->second);
    g_prelaidDocs.erase(it);
}

static void prelayout_clear_doc_map()
{
    for (auto& kv : g_prelaidDocs) prelayout_drop_prelaid(kv.second);
    g_prelaidDocs.clear();
}
std::shared_ptr<PlContext> g_plCtx;
bool g_plJumpPending = false;
int g_plJumpSpine = -1;
double g_plJumpLocal = 0.0;
double g_plJumpDesired = 0.0;
double g_plJumpRatio = 0.0;
bool g_plJumpByRatio = false;
int g_plJumpAttempts = 0;
bool g_plCurrentPending = false;
int g_plCurrentSpine = -1;
uint64_t g_plCurrentKey = 0;
uint64_t g_plCurrentSubmittedKey = 0;
double g_plCurrentRatio = 0.0;
double g_plCurrentLocal = 0.0;
bool g_plCurrentUseRatio = false;
std::atomic<int> g_uiLayoutCount{ 0 };
std::atomic<int> g_workerLayoutCount{ 0 };

// 在途请求提交时刻（毫秒）。worker 任务被取消/丢弃时不会回投，g_prelaidRequested
// 与 g_plCurrentPending 会永久滞留：相邻章永不安装（章末滚不动）、滚轮被永久吞掉。
// 超过阈值即视为丢失并允许重新提交。
namespace {
std::map<int, int64_t> s_reqSubmitMs;
int64_t s_currentSubmitMs = 0;
constexpr int64_t kPlStaleMs = 5000;
int64_t pl_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

// ---- 方案 A2：per-tab 预排版池 ----
// g_pl* 全局是「当前标签池」的快照镜像：rebind 时把池值拷入全局（出向），
// 并把全局旧值写回旧池（入向）。既有代码读写 g_pl* 不变；切换标签时
// save→rebind→load 三步保证各标签状态独立。池按标签下标存（-1=defaultTab）。
static std::map<int, PlPool> s_plPools;
PlPool* g_plPool = nullptr;

static void pl_save_to_pool(PlPool& p) {
    p.docs = std::move(g_prelaidDocs);
    p.requested = std::move(g_prelaidRequested);
    p.alive = std::move(g_prelaidAlive);
    p.ctx = g_plCtx;
    p.jumpPending = g_plJumpPending;
    p.jumpSpine = g_plJumpSpine;
    p.jumpLocal = g_plJumpLocal;
    p.jumpDesired = g_plJumpDesired;
    p.jumpRatio = g_plJumpRatio;
    p.jumpByRatio = g_plJumpByRatio;
    p.jumpAttempts = g_plJumpAttempts;
    p.currentPending = g_plCurrentPending;
    p.currentSpine = g_plCurrentSpine;
    p.currentKey = g_plCurrentKey;
    p.currentSubmittedKey = g_plCurrentSubmittedKey;
    p.currentRatio = g_plCurrentRatio;
    p.currentLocal = g_plCurrentLocal;
    p.currentUseRatio = g_plCurrentUseRatio;
}
static void pl_load_from_pool(PlPool& p) {
    g_prelaidDocs = std::move(p.docs);
    g_prelaidRequested = std::move(p.requested);
    g_prelaidAlive = std::move(p.alive);
    g_plCtx = p.ctx;
    g_plJumpPending = p.jumpPending;
    g_plJumpSpine = p.jumpSpine;
    g_plJumpLocal = p.jumpLocal;
    g_plJumpDesired = p.jumpDesired;
    g_plJumpRatio = p.jumpRatio;
    g_plJumpByRatio = p.jumpByRatio;
    g_plJumpAttempts = p.jumpAttempts;
    g_plCurrentPending = p.currentPending;
    g_plCurrentSpine = p.currentSpine;
    g_plCurrentKey = p.currentKey;
    g_plCurrentSubmittedKey = p.currentSubmittedKey;
    g_plCurrentRatio = p.currentRatio;
    g_plCurrentLocal = p.currentLocal;
    g_plCurrentUseRatio = p.currentUseRatio;
}
PlPool& pl_pool_for(int tabIndex) {
    return s_plPools[tabIndex];
}
void pl_pool_erase(int tabIndex) {
    auto it = s_plPools.find(tabIndex);
    if (it == s_plPools.end()) return;
    if (g_plPool == &it->second) g_plPool = nullptr;
    s_plPools.erase(it);
}
void rebind_pl_globals(PlPool& pool) {
    if (g_plPool == &pool) return;
    if (g_plPool) pl_save_to_pool(*g_plPool);
    g_plPool = &pool;
    pl_load_from_pool(pool);
}
// 初始：defaultTab 池（index -1）接管全局，行为与旧单例等价。
static const bool s_plPoolInit = [] {
    g_plPool = &s_plPools[-1];
    return true;
}();

// 排版期不绘制；提供空目标避免 litehtml 回调空指针（仅防御，不产生像素）。
class NullRenderTarget final : public render::IRenderTarget {
public:
    bool begin(int, int) override { return true; }
    void end() override {}
    void present() override {}
    void set_transform_scale(float, float, float, float) override {}
    void set_raster_scale(float, float) override {}
    void reset_transform() override {}
    void set_dpi(float, float) override {}
    void get_desktop_dpi(float& x, float& y) override { x = 96.0f; y = 96.0f; }
    void resize(int, int) override {}
    void clear_background(const litehtml::web_color&) override {}
    void clear_now(const litehtml::web_color&) override {}
    void fill_rect(float, float, float, float, const litehtml::web_color&) override {}
    void draw_text(litehtml::uint_ptr, const char*,
                   const litehtml::web_color&, const litehtml::position&) override {}
    void draw_image(const litehtml::background_layer&, const std::string&,
                    const std::uint8_t*, std::size_t, int, int,
                    render::ScaleContext, render::Sampler) override {}
    void draw_image_rgba(float, float, float, float, const std::uint8_t*, std::size_t,
                         int, render::ScaleContext, render::Sampler) override {}
    void draw_solid_fill(const litehtml::background_layer&, const litehtml::web_color&) override {}
    void draw_borders(const litehtml::borders&, const litehtml::position&, bool) override {}
    void draw_list_marker(const litehtml::list_marker&) override {}
    void draw_linear_gradient(const litehtml::background_layer::linear_gradient&,
                              const litehtml::background_layer&) override {}
    void draw_radial_gradient(const litehtml::background_layer::radial_gradient&,
                              const litehtml::background_layer&) override {}
    void draw_conic_gradient(const litehtml::background_layer::conic_gradient&,
                             const litehtml::background_layer&) override {}
    void push_clip(const litehtml::position&, const litehtml::border_radiuses&) override {}
    void pop_clip() override {}
    void push_opacity(float) override {}
    void pop_opacity() override {}
    void push_mask(const std::vector<render::MaskLayerPaint>&) override {}
    void pop_mask() override {}
    void draw_box_shadow(const litehtml::position&, const litehtml::border_radiuses&,
                         const litehtml::shadow_paint&) override {}
    void clear_device_caches() override {}
    bool snapshot_png(const std::string&) override { return false; }
    // 表面/导出：metrics-only 预排版通道不落屏，空实现。
    const std::vector<std::uint8_t>& rgba() override { static const std::vector<std::uint8_t> e; return e; }
    std::uint64_t pixel_sync_count() const override { return 0; }
    bool save_png(const std::string&) const override { return false; }
    bool save_ppm(const std::string&) const override { return false; }
    int width() const override { return 0; }
    int height() const override { return 0; }
    void set_image_provider(render::ImageProvider) override {}
    const render::DecodedImage* get_image(const std::string&) override { return nullptr; }
    void clear_image_cache() override {}
};

class PrelayoutService {
public:
    static PrelayoutService& get() {
        static PrelayoutService s;
        return s;
    }
    ~PrelayoutService() { stop(); }

    void submit(std::shared_ptr<PlContext> ctx, int spine, std::string href,
                PrepConfig prep, std::string user_css, PlPurpose purpose) {
        Job job;
        job.ctx = std::move(ctx);
        job.spine = spine;
        job.href = std::move(href);
        job.prep = std::move(prep);
        job.user_css = std::move(user_css);
        job.purpose = purpose;
        job.tSubmit = std::chrono::steady_clock::now();
        // 令牌在途去重与取消：单章排版可能耗时数十秒，原逻辑 5s 超时重投且不取消旧
        // token，会让同一章的全量 render 在 worker 上重复堆积；样式键变化后排队的旧
        // Prefetch 也会白跑几十秒再因 key 不符被丢弃。只保留未取消且未完成的任务。
        for (auto it = m_tokens.begin(); it != m_tokens.end(); ) {
            if (!it->token || it->token->finished() || it->token->cancelled())
                it = m_tokens.erase(it);
            else
                ++it;
        }
        const void* bookKey = ctx ? static_cast<const void*>(ctx->book.get()) : nullptr;
        const uint64_t cfgKey = ctx ? ctx->key : 0;
        for (const auto& e : m_tokens) {
            if (e.book == bookKey && e.spine == spine && e.key == cfgKey && e.purpose == purpose)
                return;   // 完全相同的任务已在队列或执行中
        }
        for (auto& e : m_tokens) {
            if (e.book != bookKey || !e.token) continue;
            // 同章 Prefetch 换新配置（或同章已有新 Prefetch）：取消旧任务。
            if (purpose == PlPurpose::Prefetch && e.purpose == PlPurpose::Prefetch &&
                e.spine == spine)
                e.token->cancel();
            // 同书当前章配置已变（字号/版宽/主题）：旧配置的 Current/Jump 结果不再可用。
            if ((purpose == PlPurpose::Current || purpose == PlPurpose::Jump) &&
                (e.purpose == PlPurpose::Current || e.purpose == PlPurpose::Jump) &&
                e.key != cfgKey)
                e.token->cancel();
        }
        for (auto it = m_tokens.begin(); it != m_tokens.end(); ) {
            if (it->token->cancelled()) it = m_tokens.erase(it);
            else ++it;
        }
        const JobPriority prio = (purpose == PlPurpose::Jump ||
                                  purpose == PlPurpose::Current)
                                     ? JobPriority::Interactive
                                     : JobPriority::Normal;
        auto tok = job_queue().submit(prio, [this, job = std::move(job)](const JobToken& token) {
            run(job, token);
        });
        m_tokens.push_back(TokenEntry{ bookKey, spine, cfgKey, purpose, std::move(tok) });
    }

    void cancel_prefetches()
    {
        for (auto it = m_tokens.begin(); it != m_tokens.end(); ) {
            if (it->purpose == PlPurpose::Prefetch && it->token && !it->token->finished())
                it->token->cancel();
            if (!it->token || it->token->finished() || it->token->cancelled())
                it = m_tokens.erase(it);
            else
                ++it;
        }
    }

    void stop() { m_tokens.clear(); job_queue_stop(); }

private:
    struct TokenEntry {
        const void* book = nullptr;
        int spine = -1;
        uint64_t key = 0;
        PlPurpose purpose = PlPurpose::Prefetch;
        std::shared_ptr<JobToken> token;
    };
    std::vector<TokenEntry> m_tokens;   // 仅 UI 线程访问（submit/stop/cancel_prefetches）

    struct Job {
        std::shared_ptr<PlContext> ctx;
        int spine = -1;
        std::string href;          // B2：worker 内取章（get_content），UI 不再解压正文
        PrepConfig prep;
        std::string user_css;
        PlPurpose purpose = PlPurpose::Prefetch;
        // 开书首章排版段细分：提交时刻 → worker 进入的排队时间（SR_TRACE=open 用）。
        std::chrono::steady_clock::time_point tSubmit{};
    };

    void run(const Job& job, const JobToken& token) {
            const auto tEnter = std::chrono::steady_clock::now();
            if (token.cancelled()) return;
            // 开书首章（PlPurpose::Current）才打细分点：预取章的排版不该混进开书账里。
            const bool traceCur = (job.purpose == PlPurpose::Current) && open_trace_on();
            auto tPrev = tEnter;
            double queueMs = -1.0, contentMs = -1.0, preprocessMs = -1.0,
                   createMs = -1.0, fontsMs = -1.0, renderMs = -1.0;
            auto mark = [&](double& slot) {
                if (!traceCur) return;
                const auto now = std::chrono::steady_clock::now();
                slot = std::chrono::duration<double, std::milli>(now - tPrev).count();
                tPrev = now;
            };
            if (traceCur)
                queueMs = std::chrono::duration<double, std::milli>(tEnter - job.tSubmit).count();
            auto res = std::make_shared<PrelaidDoc>();
    res->metrics = std::shared_ptr<render::IMetrics>(render::create_metrics());
            res->target = std::make_shared<NullRenderTarget>();
            res->container = std::make_shared<PortableContainer>(
                res->metrics.get(), res->target.get(), job.ctx->vw, job.ctx->vh);
            // 容器会被搬进宿主长期保活，自己保留 metrics/target（见 PortableContainer）。
            res->container->retain_owners(res->metrics, res->target);
            res->spine = job.spine;
            res->key = job.ctx->key;
            res->book = job.ctx->book.get();
            res->purpose = job.purpose;
            // B2：正文解压/预处理全部在 worker；load 后 Book 只读访问线程安全。
            ChapterContent cc;
            if (job.ctx->book) cc = job.ctx->book->get_content(job.href);
            mark(contentMs);
            std::string html = std::move(cc.html);
            std::string base = std::move(cc.base_dir);
            if (html.empty() && job.purpose == PlPurpose::Current)
                res->emptyChapter = true;   // 自绘空章页：不建文档，回投时置页状态
            res->container->set_book_at(job.ctx->book, base);
            res->container->mirror_context_from(*job.ctx->templ);
            res->container->set_config_snapshot(job.ctx->font_size, job.ctx->font_name,
                                                job.ctx->default_family, job.ctx->enable_css);
            res->container->set_resource_base(base);
            res->container->set_viewport(job.ctx->vw, job.ctx->vh);
            res->container->set_layout_w(job.ctx->layout_w);
            if (!html.empty()) {
                // 章节 HTML 预处理（Math/SVG/media/连续样式）也在 worker 完成。
                html = prepare_chapter_html_cfg(
                    job.ctx->book.get(), std::move(html), base, job.prep);
                res->plain = html_to_plain(html);
                mark(preprocessMs);
                // 样式表只解析一次（每线程一份），见 create_document_worker 的注释。
                auto doc = create_document_worker(html.c_str(), res->container.get(), job.user_css);
                disable_litehtml_selection(doc);
                mark(createMs);
                if (doc) {
                    res->container->sync_private_fonts();
                    mark(fontsMs);
                    res->user_css = job.user_css;
                    res->layout_w = job.ctx->layout_w;
                    doc->render(static_cast<litehtml::pixel_t>(job.ctx->layout_w));
                    mark(renderMs);
                    res->height = static_cast<float>(doc->height());
                    res->doc = std::move(doc);
                }
            }
            if (traceCur) {
                // 排版段（1.8 s 那条）在 worker 里的内部构成：排队 / 取章 / 预处理 /
                // 建文档 / 字体 / 整章 render。四段之外的时间 = 列表/容器初始化。
                auto ms = [](double v) {
                    return v < 0.0 ? std::string("na") : std::to_string(static_cast<long long>(v));
                };
                open_trace_line("[open] worker.spine=" + std::to_string(job.spine) +
                                " queue=" + ms(queueMs) + " content=" + ms(contentMs) +
                                " preprocess=" + ms(preprocessMs) + " create=" + ms(createMs) +
                                " fonts=" + ms(fontsMs) + " render=" + ms(renderMs));
            }
            g_workerLayoutCount.fetch_add(1, std::memory_order_relaxed);
            if (token.cancelled()) return;   // 宿主关停：结果不再回投
            widgets::App::instance().post([res] { prelayout_on_ready(res); });
    }
};

void prelayout_service_stop() { PrelayoutService::get().stop(); }

std::string prepare_chapter_html_cfg(Book* book, std::string html,
                                            const std::string& chapterDir,
                                            const PrepConfig& cfg) {
    if (html.empty()) return html;
    const std::string plain = html_to_plain(html);

    // P2-c：含脚本章节的静态提示（书内脚本不执行，仅在可见文本极少时提示）。
    if (book && book->has_script() &&
        plain.size() < 24 && html.find("sr-js-hint") == std::string::npos) {
        std::string low = html;
        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (low.find("<script") != std::string::npos) {
            const std::string hint =
                "<div class=\"sr-js-hint\" style=\"margin:16px;padding:12px;border:1px solid #888;"
                "border-radius:6px;line-height:1.6\">" + cfg.js_hint + "</div>";
            const size_t bp = html.find("<body");
            if (bp != std::string::npos) {
                const size_t be = html.find('>', bp);
                if (be != std::string::npos) html.insert(be + 1, hint);
            } else {
                html = hint + html;
            }
        }
    }


    // MathJax 式脚本（<script type="math/tex">）：JS 引擎退役后没有渲染路径，
    // 原样保留等于公式位置白屏。这里先改写成可见的 TeX 源码。
    html = srmath::rewrite_mathjax_scripts(html, lang::tr_or("math.tex_source", "TeX"));

    // 内联 SVG：先按本章目录内联 <image> 相对资源，再交给原生钩子/可选光栅。
    if (book) {
        const std::string svgReady = srmath::inline_svg_external_images(
            html, [book, chapterDir](const std::string& href, std::vector<uint8_t>& bytes) {
                if (href.empty() || !book) return false;
                bytes = book->get_binary(chapterDir, href);
                return !bytes.empty();
            });
        if (cfg.svg_raster) {
            auto sw = srmath::rewrite_svg(svgReady, [](const std::string& svg, std::string& uri) {
                return srmath::raster_svg_png(svg, uri);
            });
            html = std::move(sw.html);
        } else {
            html = std::move(svgReady);
        }
    }

    // media 降级占位。
    if (book) html = std::move(srhtml::replace_media_placeholders(html).html);

    // 连续滚动（单栏文本书）：统一 body 外边距，章与章首尾相接无可见缝。
    if (cfg.continuous_css) {
        static const char kContCss[] =
            "<style id=\"sr-cont\">html,body{margin:0!important;padding:0!important;}</style>";
        const size_t hp = html.find("</head");
        if (hp != std::string::npos) html.insert(hp, kContCss);
        else {
            const size_t bp = html.find("<body");
            if (bp != std::string::npos) html.insert(bp, kContCss);
            else html = std::string(kContCss) + html;
        }
    }
    return html;
}

// UI 线程生成配置快照（语言文案/连续样式门控只在这里读取）。
PrepConfig prep_config_for_book(Book* book) {
    PrepConfig cfg;
    const char* svg_mode = std::getenv("SR_SVG");
    cfg.svg_raster = svg_mode && std::strcmp(svg_mode, "raster") == 0;
    cfg.continuous_css = book && !book->is_paged() && !book->is_fxl() &&
                         continuous_active() && continuous_handoff_eligible();
    cfg.js_hint = lang::tr_or("chapter.js_hint",
        "本章含脚本，SimpleReader 不执行书内脚本，部分交互内容可能不可用。");
    return cfg;
}

// 正文 user CSS：UI 生成后随任务传给 worker（避免 worker 读 g_cfg）。
// 末尾按开关叠加数据目录下的 user.css（全局 CSS，仅正文文档生效，不参与主题配色——
// 夜间/深色主题由绘制期亮度重映射负责，用户 CSS 写 color 会被二次反色）。
static void append_user_css(std::string& out) {
    if (!g_cfg.enableGlobalCSS) return;
    if (!g_host.active->book || g_host.active->homeActive) return;
    const std::string path = resolve_data_dir() + "user.css";
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
    if (!f) return;
    std::string css((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (css.rfind("\xEF\xBB\xBF", 0) == 0) css.erase(0, 3);   // 去 UTF-8 BOM
    constexpr std::size_t kMaxUserCss = 1u << 20;              // 1MB 上限，防误放大文件
    if (css.size() > kMaxUserCss) css.resize(kMaxUserCss);
    if (css.empty()) return;
    out += "\n";
    out += css;
}

std::string build_user_css(bool body_margin_zero) {
    // 页族/FXL 的文档就是“页”本身，任何模式都不得注入正文边距：16px 边距让 <img>
    // 按“布局宽 −边际”排版，文档宽高比偏离图片真实宽高比 → 跨页行高漂移；
    // 单页/连续各路径（含 worker 预排版）必须同一口径。
    const bool pageBook = g_host.active && g_host.active->book &&
                          (g_host.active->book->is_paged() || g_host.active->book->is_fxl());
    // 流式边距来自设置（默认 16px = 旧硬编码值）；页族书/FXL 恒贴边。
    const std::string bodyMargin = (body_margin_zero || pageBook)
                                       ? "0"
                                       : std::to_string(g_cfg.body_margin_px) + "px";
    // SIMP-29：正文样式（字号/行距/字体族/覆盖开关/段距/缩进/对齐）由
    // reading::build_typography_css 单点生成。测试里的「每个设置项一条生效断言」
    // 用的是同一个函数，因此「测试绿但产品不生效」不可能发生。
    // 下面只剩三类书相关注入（版心宽 !important 条件、img 约束、sbo-rt-content）：
    // 它们取决于书的类型而不是阅读状态，留在宿主侧。
    // 行距覆盖只对「正文可重排」的书生效：FXL 的垂直节奏属于页面本身，竖排的
    // 「行距」是列距（由 ReadingLayout 的列前进给出），两条链都不许改写。
    const bool forceLeading = !(g_host.active && g_host.active->book &&
                                g_host.active->book->is_fxl()) &&
                              !reading_vertical_active();
    std::string user_css = reading::build_typography_css(
        reading_current_values(), bodyMargin, forceLeading,
        static_cast<float>(plat::ui_scale_factor()));
    // 版心宽三层优先级：**用户显式改过宽度 > 书内 max-width > 我们的默认值**。
    // - 用户改过（!= default_document_width）：用 !important 压过作者 CSS，宽度真正生效；
    // - 没改过：不注入，让书内 max-width 说话，最终由版心宽（layout_w）兜底。
    // 早先 TXT/Markdown 各自往 HTML 里塞 body{max-width:48em}（=我们的默认值伪装成书内
    // 样式），把用户设置硬压在 768px 上：设 2000 也看不出反应。
    if (g_host.active->book && !pageBook && g_cfg.document_width != g_cfg.default_document_width) {
        user_css += "body{max-width:" + std::to_string(g_cfg.document_width) + "px !important;}";
    }
    if (g_host.active->book && !g_host.active->book->is_fxl()) {
        user_css += "img{max-width:100%;height:auto;}";
        // SIMP-88：正文流的三类越界兜底——
        //   ① 无空格长串（URL/长词）允许词内折行，不再被列右缘硬切（overflow-wrap 可继承）；
        //   ② 独占一段的图片作块级排版，不吃 <p> 的首行缩进（2em 缩进会把它顶出列右缘）；
        //   ③ <pre> 长行折行：白空格默认 `white-space:pre` 会溢出列宽，而本仓没有文本层横向滚动。
        user_css += "body{overflow-wrap:break-word;}";
        user_css += "p>img:only-child{display:block;text-indent:0;}";
        user_css += "pre{white-space:pre-wrap;}";
    }
    // 印刷复制管线（sbo-rt-content）兼容：作者 CSS「#sbo-rt-content div{...white;
    // height:1008px}」会命中嵌套的不可见文字层（color:transparent），整页白盒
    // 盖住页面图像且把载入文档撑高。只中和嵌套 div 的背景与固定高，外层页面框
    // （#pageNNN）保持原样；作用面仅该管线 FXL 书。
    if (g_host.active->book && g_host.active->book->is_fxl()) {
        user_css += "#sbo-rt-content div div{background-color:transparent!important;"
                    "height:auto!important;}";
    }
    append_user_css(user_css);
    return user_css;
}

// ---- worker 预排版：UI 侧上下文/提交/采纳 -----------------------------------

void prelayout_trim_caches() {
    // 流式下预排版结果会直接装进窗口池，g_prelaidDocs 只是短暂中转，上限压到 2；
    // 非流式保留少量近期文档供翻页/翻章零排版采纳。
    const std::size_t maxDocs = stream_scroll_active() ? 2 : 4;
    // 字节预算兜底：CJK 逐字切词（el_text），实测大章 DOM 驻留约为正文 UTF-8 字节的 320 倍，
    // 仅按份数封顶会让 4 章缓存吃掉 ~2GB。超预算优先驱逐离当前章最远的条目。
    constexpr std::size_t kByteBudget = 192ull * 1048576ull;
    auto estBytes = [](const std::shared_ptr<PrelaidDoc>& p) -> std::size_t {
        if (!p || !p->doc) return 0;
        return p->plain.size() * 320 + (1u << 20);
    };
    for (;;) {
        std::size_t totalBytes = 0;
        for (const auto& kv : g_prelaidDocs) totalBytes += estBytes(kv.second);
        if (g_prelaidDocs.size() <= maxDocs && totalBytes <= kByteBudget) break;
        auto victim = g_prelaidDocs.begin();
        int victimDist = -1;
        const int curSpine = g_host.active ? g_host.active->cur_spine : 0;
        for (auto it = g_prelaidDocs.begin(); it != g_prelaidDocs.end(); ++it) {
            const int d = std::abs(it->first - curSpine);
            if (d > victimDist) { victimDist = d; victim = it; }
        }
        prelayout_erase_doc_entry(victim);
    }
    // 先无条件清掉失效项（旧实现只在超上限时才清，且每轮只删 1 个、不足 12 个时
    // 残留 PrelaidDoc 会一直占着 plain 纯文本与 metrics/target 引用）。
    for (auto it = g_prelaidAlive.begin(); it != g_prelaidAlive.end(); ) {
        litehtml::document::ptr d = (*it) ? (*it)->doc_weak.lock()
                                          : litehtml::document::ptr();
        // 弱引用已失效 = 文档被换下并析构；仍在安装位上的条目强引用未断，lock 必非空。
        if (!d || (d != g_host.active->doc && d != g_host.active->contNextDoc &&
                   d != g_host.active->contPrevDoc && !stream_pool_holds(d.get()))) {
            prelayout_drop_prelaid(*it);
            it = g_prelaidAlive.erase(it);
        } else {
            ++it;
        }
    }
    while (g_prelaidAlive.size() > 6) {
        prelayout_drop_prelaid(*g_prelaidAlive.begin());
        g_prelaidAlive.erase(g_prelaidAlive.begin());
    }
}

void prelayout_clear_unadopted() {
    PrelayoutService::get().cancel_prefetches();
    prelayout_clear_doc_map();
    g_prelaidRequested.clear();
    s_reqSubmitMs.clear();
    // P1b：模式切换（连续/分页、样式键变化）后旧窗口文档作废（排版口径已变）。
    // 注意：不重置 contDocContainer——锚点文档此刻仍在用，其容器必须保活。
    if (g_host.active) {
        for (auto& kv : g_host.active->contStream) DocGraveyard::instance().push(std::move(kv.second));
        g_host.active->contStream.clear();
        g_host.active->contPendingG = -1.0;
    }
    g_plCtx.reset();
    g_plJumpPending = false;
    g_plJumpSpine = -1;
    g_plJumpDesired = 0.0;
    g_plJumpRatio = 0.0;
    g_plJumpAttempts = 0;
    g_plCurrentPending = false;
    g_plCurrentSpine = -1;
    g_plCurrentKey = 0;
    g_plCurrentSubmittedKey = 0;
}

void prelayout_clear_all() {
    prelayout_clear_unadopted();
    g_prelaidAlive.clear();
}

// 建立 worker 字体/配置模板（UI 线程执行一次；换书/排版键变化时重建）。
void prelayout_refresh_context() {
    if (!g_host.active->book || !g_host.active->container || !g_host.canvas) return;
    const int layoutW = g_host.active->container->layout_width();
    // 阶段 12：预处理样式（continuous_css 边距归零）随连续/分页而异，
    // 键上带模式标记，两轴预排版文档不互相采纳。
    const uint64_t modeKey = (continuous_active() && continuous_handoff_eligible())
        ? 0x9e3779b97f4a7c15ull : 0ull;
    const uint64_t key = metrics_typography_hash(layoutW) ^ modeKey;
    if (g_plCtx && g_plCtx->book == g_host.active->book && g_plCtx->key == key) return;

    const widgets::Size sz = g_host.canvas->client_size();
    // worker 模板要在 UI 线程建一份（字体上下文 + 容器），冷开时这是一笔真实开销。
    const bool traceCtx = open_trace_on();
    auto tCtx = std::chrono::steady_clock::now();
    double ctxMetricsMs = -1.0, ctxContainerMs = -1.0;
    auto markCtx = [&](double& slot) {
        if (!traceCtx) return;
        const auto now = std::chrono::steady_clock::now();
        slot = std::chrono::duration<double, std::milli>(now - tCtx).count();
        tCtx = now;
    };
    auto ctx = std::make_shared<PlContext>();
    ctx->book = g_host.active->book;
    ctx->metrics = std::shared_ptr<render::IMetrics>(render::create_metrics());
    markCtx(ctxMetricsMs);
    ctx->target = std::make_shared<NullRenderTarget>();
    ctx->templ = std::make_shared<PortableContainer>(
        ctx->metrics.get(), ctx->target.get(),
        std::max(1, sz.width), std::max(1, sz.height));
    ctx->templ->set_book(g_host.active->book);
    ctx->templ->mirror_context_from(*g_host.active->container);
    ctx->font_size = g_cfg.font_size;
    ctx->font_name = g_cfg.font_name;
    ctx->default_family = g_cfg.default_font_name;
    ctx->enable_css = g_cfg.enableCSS;
    ctx->templ->set_config_snapshot(ctx->font_size, ctx->font_name,
                                    ctx->default_family, ctx->enable_css);
    ctx->templ->set_layout_w(layoutW);
    markCtx(ctxContainerMs);
    if (traceCtx && (ctxMetricsMs >= 0.0 || ctxContainerMs >= 0.0)) {
        auto ms = [](double v) {
            return v < 0.0 ? std::string("na") : std::to_string(static_cast<long long>(v));
        };
        open_trace_line("[open] pl_ctx metrics=" + ms(ctxMetricsMs) +
                        " container=" + ms(ctxContainerMs));
    }
    ctx->vw = std::max(1, sz.width);
    ctx->vh = std::max(1, sz.height);
    ctx->layout_w = layoutW;
    ctx->key = key;
    g_plCtx = std::move(ctx);
    prelayout_clear_doc_map();
    g_prelaidRequested.clear();
    s_reqSubmitMs.clear();
}

// 提交一章预排版：HTML 预处理仍在 UI（Math/SVG），createFromString+render 在 worker。
bool prelayout_submit_spine(int spine, bool jump) {
    if (!g_host.active->book) return false;
    const bool cont = continuous_active() && continuous_handoff_eligible();
    // 阶段 12：分页文本书同样预排版 ±1 邻居（命中零排版翻章）。
    if (!cont && !paged_text_prefetch_active()) return false;
    const auto& sv = g_host.active->book->get_spine();
    const int n = static_cast<int>(sv.size());
    if (spine < 0 || spine >= n) return false;
    prelayout_refresh_context();
    if (!g_plCtx) return false;
    const uint64_t key = g_plCtx->key;
    if (cont) {
        // P1b 连续流式：已在视口窗口池里的章不重复排版。
        if (stream_scroll_active() && g_host.active->contStream.count(spine)) return false;
        // 已在页带槽位（worker 或既有缓存）则不重复排版。
        if (spine == g_host.active->cur_spine + 1 && g_host.active->contNextDoc &&
            g_host.active->contNextSpine == spine) return false;
        if (spine == g_host.active->cur_spine - 1 && g_host.active->contPrevDoc &&
            g_host.active->contPrevSpine == spine) return false;
    }
    auto cached = g_prelaidDocs.find(spine);
    if (cached != g_prelaidDocs.end() && cached->second && cached->second->key == key) return false;
    auto req = g_prelaidRequested.find(spine);
    if (req != g_prelaidRequested.end() && req->second == key) {
        const auto at = s_reqSubmitMs.find(spine);
        if (at != s_reqSubmitMs.end() && pl_now_ms() - at->second < kPlStaleMs) return false;
        g_prelaidRequested.erase(req);   // 在途结果已丢失：重新提交，避免永久卡住
    }

    // B2：正文与资源基址均由 worker 内 get_content 取得，UI 只登记在途请求。
    g_prelaidRequested[spine] = key;
    s_reqSubmitMs[spine] = pl_now_ms();
    PrelayoutService::get().submit(
        g_plCtx, spine, sv[static_cast<size_t>(spine)].href,
        prep_config_for_book(g_host.active->book.get()),
        build_user_css(false), jump ? PlPurpose::Jump : PlPurpose::Prefetch);
    return true;
}

// 当前章（开书首章 / 字号版宽变化）走 worker：UI 只取原始 HTML、构建配置快照与
// user CSS；预处理 + createFromString + render 全部后台完成，回投后采纳。
void request_current_chapter_worker() {
    if (!g_host.active->book || !g_host.canvas) return;
    const widgets::Size sz = g_host.canvas->client_size();
    const int w = std::max(1, sz.width);
    const int h = std::max(1, sz.height);
    // 首章派发的各步耗时（冷开时 ensure_render_objects 与 pl_ctx 都在 UI 线程上）。
    const bool traceCur = open_trace_on();
    auto tCur = std::chrono::steady_clock::now();
    double curEnsureMs = -1.0, curSetupMs = -1.0, curCtxMs = -1.0, curSubmitMs = -1.0;
    auto markCur = [&](double& slot) {
        if (!traceCur) return;
        const auto now = std::chrono::steady_clock::now();
        slot = std::chrono::duration<double, std::milli>(now - tCur).count();
        tCur = now;
    };
    ensure_render_objects(w, h);
    markCur(curEnsureMs);
    if (!g_host.active->container) return;
    const auto& sv = g_host.active->book->get_spine();
    const int n = static_cast<int>(sv.size());
    if (n <= 0) return;
    g_host.active->cur_spine = std::clamp(g_host.active->cur_spine, 0, n - 1);
    const int cur = g_host.active->cur_spine;

    g_host.active->container->set_viewport(w, h);
    // B2：资源基址是章节路径的纯函数（无解压），正文由 worker 内 get_content 取得。
    const std::string curHref = sv[static_cast<size_t>(cur)].href;
    const std::string base = g_host.active->book->content_base(curHref);
    g_host.active->container->set_resource_base(base);
    g_host.active->container->set_host_page(false);
    g_host.active->homeActive = false;
    apply_toc_visibility();

    // 文本书版心：与 UI 排版同口径（含流式双栏半宽槽），连续/分页共用。
    const int layout_w = reading_text_layout_w(w);
    g_host.active->container->set_layout_w(layout_w);
    const float avail_w = viewport_w_doc();
    g_host.active->offset_x_doc = reading_offset_x_doc(layout_w, avail_w);

    markCur(curSetupMs);
    prelayout_refresh_context();
    markCur(curCtxMs);
    if (!g_plCtx) return;
    if (g_plCurrentPending && g_plCurrentSpine == cur &&
        g_plCurrentKey == g_plCtx->key && g_plCurrentSubmittedKey == g_plCtx->key) {
        if (pl_now_ms() - s_currentSubmitMs < kPlStaleMs) return;   // 同配置任务在途：避免重复提交
        g_plCurrentPending = false;   // 在途结果已丢失：重新提交，避免永久卡住
    }

    // 位置锚：有旧文档按比例保留（字号变化不跳段落）；首开沿用 recorder 锚点。
    const bool hasOld = static_cast<bool>(g_host.active->doc);
    g_plCurrentUseRatio = hasOld;
    g_plCurrentLocal = g_host.active->scroll_y;
    if (hasOld) {
        const float vh = viewport_h_doc();
        const float avail = std::max(1.0f, g_host.active->doc_h - vh);
        g_plCurrentRatio = std::clamp(g_host.active->scroll_y / avail, 0.0f, 1.0f);
    }
    g_plCurrentPending = true;
    g_plCurrentSpine = cur;
    g_plCurrentKey = g_plCtx->key;
    g_plCurrentSubmittedKey = g_plCtx->key;
    // 该章已被预排版：直接采纳，省一次 worker 往返。
    auto cachedIt = g_prelaidDocs.find(cur);
    if (cachedIt != g_prelaidDocs.end() && cachedIt->second &&
        cachedIt->second->doc && cachedIt->second->key == g_plCtx->key &&
        cachedIt->second->book == g_host.active->book.get()) {
        auto res = cachedIt->second;
        prelayout_erase_doc_entry(cachedIt);
        if (prelayout_adopt_current(std::move(res))) return;
    }
    if (!hasOld) {
        // 首开占位：清旧文档，按估算高显示滚动范围；worker 完成后采纳。
        defer_doc(g_host.active->contDocContainer, std::move(g_host.active->doc));
        g_host.active->doc.reset();
        g_host.active->chapterPlain.clear();
        g_host.active->doc_h = static_cast<float>(
            std::max(1.0, g_host.active->bookMetrics.height(cur)));
        invalidate_base_frame();
        invalidate_hover_cache();
    }
    PrelayoutService::get().submit(
        g_plCtx, cur, curHref, prep_config_for_book(g_host.active->book.get()),
        build_user_css(false), PlPurpose::Current);
    s_currentSubmitMs = pl_now_ms();
    markCur(curSubmitMs);
    if (traceCur) {
        auto ms = [](double v) {
            return v < 0.0 ? std::string("na") : std::to_string(static_cast<long long>(v));
        };
        open_trace_line("[open] current_chapter ensure=" + ms(curEnsureMs) +
                        " setup=" + ms(curSetupMs) + " ctx=" + ms(curCtxMs) +
                        " submit=" + ms(curSubmitMs) + " spine=" + std::to_string(cur));
    }
    sync_nav();
    // 带待应用片段（目录/跨章锚点）时先保持旧帧，采纳时一次性落到锚点；
    // 此处若刷新会先显示 scroll 位置（常见为章首），形成“先跳章首再跳锚点”。
    if (g_host.active->pendingFragment.empty() && g_host.canvas)
        g_host.canvas->invalidate();
}

// 采纳 worker 当前章：恢复锚点/命中/片段后只刷新绘制，不做任何 UI 排版。
bool prelayout_adopt_current(std::shared_ptr<PrelaidDoc> res) {
    if (!res || !res->doc) return false;
    const double ratio = g_plCurrentRatio;
    const double local = g_plCurrentLocal;
    const bool useRatio = g_plCurrentUseRatio;
    prelayout_prepare_container(*res);
    defer_doc(g_host.active->contDocContainer, std::move(g_host.active->doc));
    g_host.active->doc = std::move(res->doc);
    g_host.active->doc_h = unit_height_from_doc(res->height);
    // P1b：锚点章文档的容器随文档保活（litehtml 文档只持容器裸指针）。
    g_host.active->contDocContainer = res->container;
    g_host.active->cur_spine = res->spine;
    g_host.active->verticalScrollX = 0.0f;
    g_host.active->chapterPlain = res->plain;
    std::string().swap(res->plain);
    g_host.active->cacheBook = nullptr;
    g_host.active->cacheSpine = -1;
    g_host.active->preBook = nullptr;
    g_host.active->preSpine = -1;
    clear_selection();
    invalidate_base_frame();
    invalidate_hover_cache();

    if (g_host.active->pendingAnchor) {
        apply_pending_anchor();               // 首开：recorder 指纹/比例/像素三级恢复
    } else if (useRatio) {
        const float vh = viewport_h_doc();
        const float avail = std::max(0.0f, g_host.active->doc_h - vh);
        g_host.active->scroll_y = static_cast<float>(ratio) * avail;
    } else {
        g_host.active->scroll_y = static_cast<float>(local);
    }
    if (!g_host.active->pendingAnchor)
        apply_reflow_anchor_if_pending();     // SIMP-97：字号/行距/版宽重排后回原首字符
    if (g_host.active->pendingHit) {
        g_host.active->pendingHit = false;
        const size_t total = std::max<size_t>(1, g_host.active->chapterPlain.size());
        const size_t off = std::min(g_host.active->pendingHitOffset, total - 1);
        const float r = static_cast<float>(off) / static_cast<float>(total);
        const float vh = viewport_h_doc();
        g_host.active->scroll_y = std::clamp(r * g_host.active->doc_h, 0.0f,
                                     std::max(0.0f, g_host.active->doc_h - vh));
    }
    if (!g_host.active->pendingFragment.empty()) {
        const std::string frag = g_host.active->pendingFragment;
        g_host.active->pendingFragment.clear();
        (void)scroll_to_fragment(frag);
    }
    // 阶段 11：分页模式采纳后与 UI 排版出口同口径做单页 fit 与页边界对齐。
    apply_paged_layout_snap();

    const bool band = cont_band_active();
    const float vh = viewport_h_doc();
    // P1b 连续流式：scroll_y 是锚点章内偏移（视口顶所在位置），上限取锚点章高。
    const float maxY = stream_scroll_active()
        ? std::max(0.0f, g_host.active->doc_h)
        : reading::cont::band_max_scroll(
            g_host.active->doc_h, band ? cont_next_height() : 0.0f, vh, band);
    g_host.active->scroll_y = std::clamp(g_host.active->scroll_y, 0.0f, maxY);

    metrics_record_measurement(res->spine, g_host.active->doc_h);
    res->doc_weak = g_host.active->doc;
    g_prelaidAlive.push_back(res);
    g_plCurrentPending = false;
    g_plCurrentSubmittedKey = 0;
    if (stream_scroll_active()) {
        // 流式只按视口覆盖区间请求，不再固定双向预取 ±1 外再扩一圈。
        stream_pool_trim();
        stream_request_window();
    } else {
        prelayout_install_neighbor(res->spine + 1);
        prelayout_install_neighbor(res->spine - 1);
        prelayout_submit_spine(res->spine + 1, false);
        prelayout_submit_spine(res->spine - 1, false);
    }
    prelayout_trim_caches();
    if (g_recorder) {
        g_recorder->m_book_record.lastSpineId = g_host.active->cur_spine;
        g_recorder->m_book_record.lastOffset = static_cast<int>(g_host.active->scroll_y);
    }
    sync_nav();
    // C4：连续模式首个 worker 文档落地 = 排版段闭合（首帧等这一帧真正画完）。
    // 必须在 Refresh 之前闭合，否则本次出图会被判成「旧内容」而丢掉首帧。
    open_trace_layout_done();
    open_first_frame_content_ready();
    if (g_host.canvas) g_host.canvas->invalidate();
    // 首帧优先：状态栏/阅读特性同步会把首帧往后推（实测 124-143 ms）。
    // 它们只影响状态栏与饰并，不影响正文；开书等首帧期间改成首帧画完再补。
    // 取证开关（默认关，风格同 SR_TEST_NO_CSS_CACHE）：SR_NO_F1=1 退回「首帧前同步
    // 执行」的老行为，用于首帧时刻的 A/B；SR_F1_AB=1 单独设时只打点、不改行为。
    // 两种臂都在 stderr 打 `[f1] status_ctx when=<before-paint|after-paint> ms=<n>`，
    // 只在设了上面任一变量时才打，默认路径不做任何额外 I/O。
    {
        const bool abTrace = std::getenv("SR_NO_F1") != nullptr ||
                             std::getenv("SR_F1_AB") != nullptr;
        auto runStatus = [abTrace](const char* when) {
            const auto t0 = std::chrono::steady_clock::now();
            reading_features_sync();
            update_status_context();
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0).count();
            if (abTrace) {
                std::fprintf(stderr, "[f1] status_ctx when=%s ms=%.1f\n", when, ms);
                std::fflush(stderr);
            }
        };
        const bool noF1 = std::getenv("SR_NO_F1") != nullptr;
        if (!noF1 && open_first_frame_pending()) {
            widgets::App::instance().post([runStatus] { runStatus("after-paint"); });
        } else {
            runStatus("before-paint");
        }
    }
    return true;
}

// 把 worker 文档装入当前/相邻槽位前的公共准备。
void prelayout_prepare_container(PrelaidDoc& d) {
    if (g_host.active->target) d.container->set_target(g_host.active->target.get());
    if (g_host.active->container) d.container->adopt_interaction_from(*g_host.active->container);
}

// 相邻章 worker 文档入 contNext/contPrev 槽（不触发整章重排）。
void prelayout_install_neighbor(int spine) {
    // 连续页带专用槽位；分页文档留在 g_prelaidDocs 供翻章采纳。
    if (!continuous_active() || !continuous_handoff_eligible()) return;
    auto it = g_prelaidDocs.find(spine);
    if (it == g_prelaidDocs.end() || !it->second || !it->second->doc) return;
    auto res = it->second;
    if (res->book != g_host.active->book.get()) { prelayout_erase_doc_entry(it); return; }
    prelayout_prepare_container(*res);
    if (stream_scroll_active()) {
        int keepFirst = 0, keepLast = 0;
        stream_keep_range(keepFirst, keepLast);
        if (spine < keepFirst || spine > keepLast) {
            // 已超出视口保留区间：直接丢弃结果，不占窗口池也不进保活表。
            prelayout_erase_doc_entry(it);
            return;
        }
        // P1b 连续流式：装入视口窗口池（锚点之外的可视章）；
        // 容器随文档进池，保证 litehtml 文档的容器不先于文档析构。
        litehtml::document::ptr doc = std::move(res->doc);
        const float h = res->height;
        std::shared_ptr<PortableContainer> ctr = std::move(res->container);
        prelayout_erase_doc_entry(it);
        // doc 所有权归窗口池（doc_weak 在池释放前仍有效），不把只剩 plain/metrics
        // 的空壳 PrelaidDoc 再塞进 g_prelaidAlive 白占纯文本内存。
        stream_install_doc(spine, std::move(doc), std::move(ctr), h);
        prelayout_trim_caches();
        // 邻章就绪后必须重绘：否则屏上仍是旧帧（空白带）。
        if (g_host.canvas) g_host.canvas->invalidate();
        // 之前因邻章未就绪而挂起的全局目标可以继续推进。
        stream_apply_pending();
        return;
    }
    if (spine == g_host.active->cur_spine + 1) {
        g_host.active->contNextDoc = std::move(res->doc);
        g_host.active->contNextHeight = res->height;
        g_host.active->contNextSpine = spine;
        g_host.active->contNextBook = g_host.active->book.get();
        g_host.active->contNextLayoutW = g_host.active->container ? g_host.active->container->layout_width() : 0;
    } else if (spine == g_host.active->cur_spine - 1) {
        g_host.active->contPrevDoc = std::move(res->doc);
        g_host.active->contPrevHeight = res->height;
        g_host.active->contPrevSpine = spine;
        g_host.active->contPrevBook = g_host.active->book.get();
        g_host.active->contPrevLayoutW = g_host.active->container ? g_host.active->container->layout_width() : 0;
    } else {
        return;
    }
    res->doc_weak = (spine == g_host.active->cur_spine + 1)
        ? g_host.active->contNextDoc : g_host.active->contPrevDoc;
    metrics_record_measurement(spine, res->height);
    std::string().swap(res->plain);   // 邻居文档不再用于 chapterPlain，释放纯文本副本
    g_prelaidAlive.push_back(std::move(res));
    prelayout_erase_doc_entry(it);
    prelayout_trim_caches();
    // 邻章就绪后必须重绘：带缓存会按邻章快照失配，但没有事件会主动触发下一次
    // 绘制；不刷新则“邻章 pending 时烘出的空白带”会一直贴在屏上。
    if (g_host.canvas) g_host.canvas->invalidate();
}

// 采纳 worker 文档为当前章：零 createFromString/render；只替换指针与状态。
bool prelayout_adopt_main(std::shared_ptr<PrelaidDoc> res, float local) {
    if (!res || !res->doc) return false;
    prelayout_prepare_container(*res);
    defer_doc(g_host.active->contDocContainer, std::move(g_host.active->doc));
    g_host.active->doc = std::move(res->doc);
    g_host.active->doc_h = unit_height_from_doc(res->height);
    // P1b：锚点章文档的容器随文档保活。
    g_host.active->contDocContainer = res->container;
    g_host.active->cur_spine = res->spine;
    g_host.active->verticalScrollX = 0.0f;
    g_host.active->chapterPlain = res->plain;
    std::string().swap(res->plain);
    const float vh = viewport_h_doc();
    // P1b 连续流式：锚点局部偏移上限为章高（非章内可滚跨度）。
    const float localMax = stream_scroll_active()
        ? std::max(0.0f, g_host.active->doc_h)
        : std::max(0.0f, g_host.active->doc_h - vh);
    g_host.active->scroll_y = std::clamp(local, 0.0f, localMax);
    g_host.active->cacheBook = nullptr;
    g_host.active->cacheSpine = -1;
    g_host.active->preBook = nullptr;
    g_host.active->preSpine = -1;
    clear_selection();
    invalidate_base_frame();
    invalidate_hover_cache();
    g_plJumpPending = false;
    g_plJumpSpine = -1;
    metrics_record_measurement(res->spine, g_host.active->doc_h);
    res->doc_weak = g_host.active->doc;
    g_prelaidAlive.push_back(res);
    // 安装两侧已缓存的 worker 文档，供后续页带晋升零排版。
    if (stream_scroll_active()) {
        // 流式只按视口覆盖区间请求，不再固定双向预取 ±1 外再扩一圈。
        stream_pool_trim();
        stream_request_window();
    } else {
        prelayout_install_neighbor(res->spine + 1);
        prelayout_install_neighbor(res->spine - 1);
        prelayout_submit_spine(res->spine + 1, false);
        prelayout_submit_spine(res->spine - 1, false);
    }
    prelayout_trim_caches();
    sync_nav();
    if (g_host.canvas) g_host.canvas->invalidate();
    // 远跳实测回投后按全局目标二次校正（误差收敛；最多 3 次）。
    jump_maybe_refine();
    return true;
}

// 阶段 12：分页翻章命中 worker 预排版文档——只换指针不做 UI 排版；
// scroll 归零，页定位（下一章第 1 页/上一章末页）由调用方 pg_goto_page 完成。
bool prelayout_try_adopt_paged(int spine) {
    if (!paged_text_prefetch_active()) return false;
    if (!g_host.active->book || g_host.active->homeActive || spine < 0) return false;
    auto it = g_prelaidDocs.find(spine);
    if (it == g_prelaidDocs.end() || !it->second || !it->second->doc) return false;
    auto res = it->second;
    if (res->book != g_host.active->book.get() || !g_plCtx || res->key != g_plCtx->key) {
        prelayout_erase_doc_entry(it);
        return false;
    }
    prelayout_prepare_container(*res);
    defer_doc(g_host.active->contDocContainer, std::move(g_host.active->doc));
    g_host.active->doc = std::move(res->doc);
    g_host.active->doc_h = unit_height_from_doc(res->height);
    g_host.active->cur_spine = res->spine;
    g_host.active->verticalScrollX = 0.0f;
    g_host.active->chapterPlain = res->plain;
    std::string().swap(res->plain);
    g_host.active->cacheBook = nullptr;
    g_host.active->cacheSpine = -1;
    g_host.active->preBook = nullptr;
    g_host.active->preSpine = -1;
    clear_selection();
    invalidate_base_frame();
    invalidate_hover_cache();
    g_host.active->scroll_y = 0.0f;
    metrics_record_measurement(res->spine, g_host.active->doc_h);
    res->doc_weak = g_host.active->doc;
    g_prelaidAlive.push_back(std::move(res));
    prelayout_erase_doc_entry(it);
    prelayout_trim_caches();
    if (!stream_scroll_active()) {
        prelayout_submit_spine(spine + 1, false);
        prelayout_submit_spine(spine - 1, false);
    } else {
        stream_request_window();
    }
    sync_nav();
    if (g_host.canvas) g_host.canvas->invalidate();
    reading_features_sync();
    update_status_context();
    return true;
}

void prelayout_on_ready(std::shared_ptr<PrelaidDoc> res) {
    if (!res || res->spine < 0) return;
    const int spine = res->spine;
    // 先校验书身份再动在途请求表：旧书的迟到结果不得抹掉新书同 spine 的在途项，
    // 否则新书邻居预取会被“已在途”判据永久跳过。
    if (!g_host.active->book || res->book != g_host.active->book.get()) return;
    auto req = g_prelaidRequested.find(spine);
    if (req != g_prelaidRequested.end() && req->second == res->key) {
        g_prelaidRequested.erase(req);
        s_reqSubmitMs.erase(spine);
    }
    // 远端跳转（Jump）的结果不可用时必须在这里收尾：跳转先把 doc 置空、等 worker 文档，
    // 若结果被静默丢弃（排版键已变 / 建档失败），g_plJumpPending 会永久为真——没有任何
    // 路径会再排版，整帧空白就停在屏上（实测症状：doc_h≈1、nonwhite=0，同二进制复跑正常）。
    // 兜底：清在途 + 走同步排版，宁可多一次整章排版，也不留白屏。
    if (res->purpose == PlPurpose::Jump && spine == g_plJumpSpine) {
        // SR_FORCE_STALE_JUMP=1 把「结果已过期」这条路强制走一遍（兜底分支的可达性验证）。
        static const bool forceStale = std::getenv("SR_FORCE_STALE_JUMP") != nullptr;
        if (res->emptyChapter && g_plCtx && res->key == g_plCtx->key && !forceStale) {
            g_plJumpPending = false;
            g_plJumpSpine = -1;
            g_host.active->cur_spine = spine;
            show_notice_page(notice::kPageEmptyChapter, g_host.active->lastFailure);
            return;
        }
        if (res->doc && g_plCtx && res->key == g_plCtx->key && !forceStale) {
            (void)prelayout_adopt_main(std::move(res), static_cast<float>(g_plJumpLocal));
            return;
        }
        g_plJumpPending = false;
        g_plJumpSpine = -1;
        obs::crumb("pljump", "drop stale jump result spine=" + std::to_string(spine) +
                                 " doc=" + (res->doc ? "1" : "0") +
                                 " key=" + ((g_plCtx && res->key == g_plCtx->key) ? "same"
                                                                                  : "changed"));
        render_current_chapter();
        return;
    }
    // 空章：worker 不建档，回投时直接进自绘空章页（不重入 worker）。
    if (res->purpose == PlPurpose::Current && res->emptyChapter) {
        if (g_plCurrentPending && spine == g_plCurrentSpine) {
            g_plCurrentPending = false;
            g_plCurrentSubmittedKey = 0;
            if (res->key == g_plCurrentKey) {
                g_host.active->cur_spine = spine;
                show_notice_page(notice::kPageEmptyChapter, g_host.active->lastFailure);
            }
        }
        return;
    }
    if (!res->doc) return;
    if (res->purpose == PlPurpose::Current) {
        if (g_plCurrentPending && spine == g_plCurrentSpine) {
            if (res->doc && res->key == g_plCurrentKey) {
                (void)prelayout_adopt_current(std::move(res));
            } else {
                // 过期（排版键已变）或建档失败的结果必须清在途标记：否则
                // g_plCurrentPending 永久为真，scroll_by 会一直吞掉滚轮输入。
                g_plCurrentPending = false;
                g_plCurrentSubmittedKey = 0;
            }
        }
        return;
    }
    if (!g_plCtx || res->key != g_plCtx->key) return;
    if (stream_scroll_active()) {
        int keepFirst = 0, keepLast = 0;
        stream_keep_range(keepFirst, keepLast);
        if (spine < keepFirst || spine > keepLast) return;   // 视口区间外的迟到预取直接丢弃
        g_prelaidDocs[spine] = std::move(res);
        prelayout_install_neighbor(spine);
        sync_nav();
        if (g_host.canvas) g_host.canvas->invalidate();
        return;
    }
    if (continuous_active() && continuous_handoff_eligible() &&
        (spine == g_host.active->cur_spine + 1 || spine == g_host.active->cur_spine - 1)) {
        g_prelaidDocs[spine] = std::move(res);
        prelayout_install_neighbor(spine);
        sync_nav();
        if (g_host.canvas) g_host.canvas->invalidate();
        return;
    }
    // 分页文本书：只入缓存等翻章采纳；其余离位章节同样缓存后裁剪。
    g_prelaidDocs[spine] = std::move(res);
    prelayout_trim_caches();
}

// 页族书（is_paged 非 FXL：漫画 CBZ/CBR、DjVu、PDF）单页口径跨章衔接：
// 每图/每页一个 spine 项，连续态滚到底推进下一项、到顶回退上一项末尾，
// 溢出文档 px 携带进相邻项（与 continuous_scroll 同构，但以整页为单位）。
// 门控与 continuous_handoff_eligible 互斥（书型条件相反），双页 spread / FXL /
// 竖排 / 流式双栏 / 分页态各走既有专用通道。
// 无缝晋升：仅交换已缓存的 prev/current/next 文档指针并重定位 scroll，
// 不调用 render_current_chapter（滚动帧不整章重绘、不丢余量、无空白/跳变）。
// 晋升后旧当前章成为另一侧邻居缓存；缺失的一侧交给异步预取，避免占住滚动帧。

} // namespace ui_portable
