// C1：从 HostContract.cpp 机械搬迁的开书控制器（纯搬迁，行为不变）。
// C2：开书加载/延迟字数改投统一 JobQueue（Background 优先级）。
#include "HostInternal.h"
#include "ImageViewer.h"
#include "JobQueue.h"
#include "BookCache.h"   // B4：冷启动 TOC/字符数/字数缓存
#include "../Book/BookPosition.h"   // SIMP-30：结构版本变化时的位置迁移
#include "../Core/OpenStages.h"   // 开书四段计时（解包/解析在 worker 上打点）

#include "../Core/TocTreeModel.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <wx/app.h>

namespace ui_portable {

// 回投 UI 线程执行标签登记/recorder/TOC/排版/标题等控件操作。
struct OpenBookJob {
    uint64_t gen = 0;
    std::string path;
    std::shared_ptr<Book> book;
    bool ok = false;
    bool cached = false;   // A4：来自标签热切换缓存（跳过 load/统计）
    std::string error;
    int errorKind = 0;     // B6：LoadErrorKind（错误页文案分派）
    notify::LoadFailureInfo failure;   // 结构化失败信息（阶段/稳定码/细节）
    int totalWords = 0;
    std::vector<uint32_t> chapterChars;   // 阶段 2：每 spine 纯文本字节数（估高）
    std::vector<OCFNavPoint> toc;         // B4：冷启动缓存命中的目录（省解析）
    bool tocCached = false;
    // C4：SR_TRACE=open 阶段计时（提交/解析/统计/建树/首帧）。
    std::chrono::steady_clock::time_point tSubmit{};
    double loadMs = -1.0;
    double statsMs = -1.0;
    bool wordsDeferred = false;
    // 四段计时（解包/解析由 worker 上的 openstage 记录，-1 = 该格式没打点）
    double unpackMs = -1.0;
    double parseMs = -1.0;
    std::chrono::steady_clock::time_point tLoadEnd{};
};

// ---- 首帧优先门控（与 SR_TRACE 无关）----
// 开书窗口内状态栏/阅读特性同步会排在首帧之前（实测 124-143 ms）。这里给出
// 「还在等首帧」的判据，让它让到首帧之后；首帧画完立即失效（见 PaintTimer）。
static bool g_firstFramePending = false;
static bool g_firstFrameContentReady = false;
static std::chrono::steady_clock::time_point g_openWaitT0{};
void open_first_frame_begin() {
    g_firstFramePending = true;
    g_firstFrameContentReady = false;
    g_openWaitT0 = std::chrono::steady_clock::now();
}
// SIMP-97：等待期计时钟（加载环 150 ms 门控用）。
double open_wait_elapsed_ms() {
    if (g_openWaitT0 == std::chrono::steady_clock::time_point{}) return 0.0;
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - g_openWaitT0).count();
}
void open_first_frame_content_ready() {
    if (g_firstFramePending) g_firstFrameContentReady = true;
}
bool open_first_frame_painted() {
    if (g_firstFramePending && g_firstFrameContentReady) {
        g_firstFramePending = false;
        g_firstFrameContentReady = false;
        return true;
    }
    return false;
}
bool open_first_frame_pending() { return g_firstFramePending; }

// ---- C4：开书阶段 trace（SR_TRACE=open → stderr + settings 目录 open_trace.txt）----
static bool open_trace_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("SR_TRACE");
        return v && std::strstr(v, "open");
    }();
    return on;
}
static std::mutex g_openTraceMtx;
void open_trace_line(const std::string& line) {
    if (!open_trace_enabled()) return;
    std::lock_guard<std::mutex> lk(g_openTraceMtx);
    std::fprintf(stderr, "%s\n", line.c_str());
    std::fflush(stderr);
    const std::string dir = settings_dir();
    if (dir.empty()) return;
    std::ofstream f(dir + "open_trace.txt", std::ios::app);
    if (f) f << line << '\n';
}
static double elapsed_ms(std::chrono::steady_clock::time_point t0,
                         std::chrono::steady_clock::time_point t1
                             = std::chrono::steady_clock::now()) {
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
}
static void open_trace_stage(const OpenBookJob& job, const char* stage,
                             double ms, const std::string& extra = {}) {
    if (!open_trace_enabled()) return;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", ms);
    open_trace_line("[open#" + std::to_string(job.gen) + "] " + stage + " " + buf +
                    "ms" + (extra.empty() ? std::string() : " " + extra));
}
// 供其它 TU（排版 worker）判断是否打细分点；关闭态返回 false，调用点空转。
bool open_trace_on() { return open_trace_enabled(); }

// ---- 四段计时状态（解包 / 解析 / 排版 / 首帧）--------------------------------
// 「解包」「解析」在 worker 线程上由 Book 层的 openstage 记录，随 job 带回；
// 「排版」= 解析结束（load() 返回）→ 首个 doc 就绪；「首帧」= doc 就绪 → 这一帧
// 真正画完（on_paint 出口）。四段互不重叠，加总即 total（提交 → 首帧画完）。
// 口径文档：docs/open-timing-2026-12-20.md。
struct OpenSpan {
    bool pending = false;                       // 等首帧（页面还没画完）
    uint64_t gen = 0;
    std::chrono::steady_clock::time_point tSubmit{};
    std::chrono::steady_clock::time_point tLoadEnd{};    // 解析结束
    std::chrono::steady_clock::time_point tLayoutDone{};  // doc 就绪
    double unpackMs = -1.0;
    double parseMs = -1.0;
    std::string info;   // 汇总行附带：spine/format/cache
};
static OpenSpan g_openSpan;

// 开书时清掉上一次的分段结果：状态栏在本次开书期间不显示旧数字。
static void open_span_reset() {
    g_openSpan = OpenSpan{};
    g_host.openUnpackMs = -1.0f;
    g_host.openParseMs = -1.0f;
    g_host.openLayoutMs = -1.0f;
    g_host.openFrameMs = -1.0f;
    g_host.openTotalMs = -1.0f;
}

// apply 收到解析结果：登记本次开书的时钟起点与解包/解析两段。
// C18（2026-12-23 用户裁定）：这四段耗时是**常驻测量**（状态栏字段可勾选显示），
// 不再受 SR_TRACE=open 门控——被门控的是落盘（open_trace_line / open_trace_stage），
// 时间戳与赋值必须无条件发生，否则「不设 SR_TRACE 就没有开书耗时」。
static void open_span_mark_apply(const OpenBookJob& job) {
    g_openSpan.pending = true;
    g_openSpan.gen = job.gen;
    g_openSpan.tSubmit = job.tSubmit;
    g_openSpan.tLoadEnd = job.tLoadEnd;
    g_openSpan.unpackMs = job.unpackMs;
    g_openSpan.parseMs = job.parseMs;
    g_openSpan.info =
        " spine=" + std::to_string(job.book ? job.book->get_spine().size() : 0) +
        (job.cached ? " cache=1" : " cache=0");
}

// 首个排版文档可用（排版段在此闭合）：apply 内同步出文档，或连续模式 worker
// 文档被采纳时。只记第一次，后续章节的排版不再影响本次开书。
void open_trace_layout_done() {
    if (!g_openSpan.pending || g_openSpan.tLayoutDone !=
            std::chrono::steady_clock::time_point{})
        return;
    g_openSpan.tLayoutDone = std::chrono::steady_clock::now();
}

// 首帧真正画完（on_paint 出口调用）：出汇总行 + 写入状态栏所用的数值。
void open_trace_paint_done() {
    if (!g_openSpan.pending) return;
    if (g_openSpan.tLayoutDone == std::chrono::steady_clock::time_point{})
        return;   // 这一帧画的还是旧内容（doc 尚未就绪），等下一帧
    const OpenSpan span = g_openSpan;
    g_openSpan.pending = false;

    const auto tNow = std::chrono::steady_clock::now();
    const double layoutMs = elapsed_ms(span.tLoadEnd, span.tLayoutDone);
    const double frameMs = elapsed_ms(span.tLayoutDone, tNow);
    const double totalMs = elapsed_ms(span.tSubmit, tNow);
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "total %.1fms unpack=%.1f parse=%.1f layout=%.1f frame=%.1f",
                  totalMs, span.unpackMs, span.parseMs, layoutMs, frameMs);
    open_trace_line("[open#" + std::to_string(span.gen) + "] " + buf + span.info);

    g_host.openUnpackMs = static_cast<float>(span.unpackMs);
    g_host.openParseMs = static_cast<float>(span.parseMs);
    g_host.openLayoutMs = static_cast<float>(layoutMs);
    g_host.openFrameMs = static_cast<float>(frameMs);
    g_host.openTotalMs = static_cast<float>(totalMs);
    if (wxTheApp) wxTheApp->CallAfter([]() { update_status_context(); });
}

// SIMP-30 §2：位置迁移的章节纯文本适配器。只服务"结构版本变了"这一条罕见路径
//（每次开书最多扫 ±32 章），不进共享缓存、不改任何渲染状态。第 3 步接入
// Book::get_plain_text 后这里退化为一行转发。
namespace {
class AnchorChapters final : public bookpos::IChapterText {
public:
    explicit AnchorChapters(Book& book) : book_(book) {}
    int chapter_count() const override {
        return static_cast<int>(book_.get_spine().size());
    }
    std::string chapter_plain(int spine) const override {
        const auto& refs = book_.get_spine();
        if (spine < 0 || spine >= static_cast<int>(refs.size())) return {};
        return html_to_plain(book_.get_string(refs[static_cast<size_t>(spine)].href));
    }
private:
    Book& book_;
};
} // namespace

// ---- A4：标签热切换缓存 -----------------------------------------------------
// 切标签时若同一路径的 Book 仍驻留且文件 size/mtime 未变，直接复用解析结果
//（解析器内部章/图 LRU 一并保留），跳过 load/统计/建树。上限 2 本（活跃书不
// 计入），LRU 淘汰；文件变化即时失效，缓存缺失自动回退完整开书。
namespace {
struct TabBookCacheEntry {
    uint64_t size = 0;
    uint64_t mtime = 0;
    uint64_t lastUse = 0;
    std::vector<uint32_t> chars;
    std::shared_ptr<Book> book;
};
} // namespace
static std::map<std::string, TabBookCacheEntry> g_tabBookCache;
static constexpr size_t kTabBookCacheMax = 2;
static uint64_t g_tabBookUseTick = 0;

bool file_stamp(const std::string& path, uint64_t& size, uint64_t& mtime) {
    std::error_code ec;
    const auto p = plat::fs_path_from_utf8(path);
    const auto sz = std::filesystem::file_size(p, ec);
    if (ec) return false;
    const auto mt = std::filesystem::last_write_time(p, ec);
    if (ec) return false;
    size = static_cast<uint64_t>(sz);
    mtime = static_cast<uint64_t>(mt.time_since_epoch().count());
    return true;
}

static void tab_book_cache_put(const std::shared_ptr<Book>& b,
                               const std::vector<uint32_t>& chars) {
    if (!b) return;
    const std::string path = b->get_book_path();
    if (path.empty()) return;
    uint64_t sz = 0, mt = 0;
    if (!file_stamp(path, sz, mt)) return;
    TabBookCacheEntry& e = g_tabBookCache[path];
    e.size = sz;
    e.mtime = mt;
    e.lastUse = ++g_tabBookUseTick;
    e.chars = chars;
    e.book = b;
    while (g_tabBookCache.size() > kTabBookCacheMax) {
        auto victim = g_tabBookCache.end();
        for (auto it = g_tabBookCache.begin(); it != g_tabBookCache.end(); ++it) {
            if (it->first == path) continue;
            if (victim == g_tabBookCache.end() ||
                it->second.lastUse < victim->second.lastUse)
                victim = it;
        }
        if (victim == g_tabBookCache.end()) break;
        g_tabBookCache.erase(victim);
    }
}

static std::shared_ptr<Book> tab_book_cache_take(const std::string& path,
                                                 std::vector<uint32_t>& chars) {
    auto it = g_tabBookCache.find(path);
    if (it == g_tabBookCache.end()) return {};
    uint64_t sz = 0, mt = 0;
    if (!file_stamp(path, sz, mt) ||
        sz != it->second.size || mt != it->second.mtime) {
        g_tabBookCache.erase(it);
        return {};
    }
    chars = std::move(it->second.chars);
    std::shared_ptr<Book> b = std::move(it->second.book);
    g_tabBookCache.erase(it);
    return b;
}

static void apply_open_book(std::shared_ptr<OpenBookJob> job);

bool open_book(const std::string& path) {
    imgview::close();   // 换书：先收掉上一本书打开的插图弹窗
    // B-P1-1：create+load 重活移到后台线程，本函数仅派发并立即返回（请求已接受）。
    // 快速连续开书：每次递增 generation，旧任务完成回调因代际过期被丢弃（last-wins）；
    // 开书中关窗：destroy_host 递增代际，在途回调不再触碰任何控件。
    const uint64_t gen = g_host.openGeneration.next();
    g_host.openBookBusy = true;
    g_host.openPendingPath = path;
    // SIMP-83：上一次没被消费掉的挂起跳转不得落到这一次开书上（开失败/被取代的残留）。
    // 本次的挂起目标由调用方在 open_book 返回之后经 nav_go_anchor 重新登记。
    g_host.pendingNavJump.valid = false;
    // D7：开书是异步的——新书就绪（apply_open_book → toc_rebuild_tree）之前，
    // 目录面板还挂着上一本的 TOC。开书一开始就清空，加载期目录面板保持空白，
    // 新书落地后 toc_rebuild_tree 再装新目录。反臂开关 SR_TOC_KEEP_OLD_OPEN=1。
    if (g_host.toc && std::getenv("SR_TOC_KEEP_OLD_OPEN") == nullptr)
        g_host.toc->SetModel(toc_model::Model{});
    const std::string path8 = path;
    {
        const std::string leaf = fs_filename_u8(path8);
        obs::crumb("book", "open " + leaf);
    }
    auto job = std::make_shared<OpenBookJob>();
    job->gen = gen;
    job->path = path8;
    job->tSubmit = std::chrono::steady_clock::now();
    open_first_frame_begin();
    job->tLoadEnd = job->tSubmit;
    open_span_reset();
    // A4：热切换命中驻留 Book（同路径且 size/mtime 未变）——跳过解析与统计。
    if (auto cached = tab_book_cache_take(path8, job->chapterChars)) {
        job->book = std::move(cached);
        job->ok = true;
        job->cached = true;
        job->loadMs = 0.0;
        job->statsMs = 0.0;
        job->unpackMs = 0.0;   // 热切换：无容器/解析动作，两段如实记 0
        job->parseMs = 0.0;
        open_trace_stage(*job, "load", 0.0,
                         "cache=1 spine=" + std::to_string(job->book->get_spine().size()));
        job->wordsDeferred = job->book->defer_word_count();
        if (!job->wordsDeferred)
            job->totalWords = static_cast<int>(job->book->get_total_words());
        if (!job->book->is_paged() && !job->book->is_fxl() &&
            job->chapterChars.size() != job->book->get_spine().size())
            job->chapterChars = job->book->get_chapter_text_sizes();
        open_trace_stage(*job, "stats", 0.0,
                         std::string("words=") +
                             (job->wordsDeferred ? "deferred"
                                                 : std::to_string(job->totalWords)));
        wxTheApp->CallAfter([job]() { apply_open_book(job); });
        return true;
    }
    job_queue().submit(JobPriority::Background, [job](const JobToken&) {
        uint64_t fileSize = 0, fileMtime = 0;
        bool haveStamp = false;
        try {
            const auto tLoad = std::chrono::steady_clock::now();
            openstage::begin();   // 解包段起点（解析器在容器就绪处 mark_unpacked）
            // 文件不可达（不存在 / 无权限 / 被占用）必须在进入任何容器解析之前判定：
            // 否则解析器会把它记成容器错误（曾出现「文件不存在」的标题配
            // 「zipinit failed」的细节，标题与结构化失败不同源）。
            bool reachable = false;
            {
                std::ifstream probe(plat::fs_path_from_utf8(job->path), std::ios::binary);
                reachable = probe.good();
            }
            if (!reachable) {
                job->ok = false;
                job->errorKind = static_cast<int>(LoadErrorKind::NotFound);
                job->error = "文件不存在或无法访问：" + job->path;
                job->failure.kind = job->errorKind;
                job->failure.stage = static_cast<int>(bookfail::LoadErrorStage::Probe);
                job->failure.code = "FS-01";
                job->failure.file = job->path;
                job->failure.message = job->error;
                job->failure.detail = "fopen failed（不存在 / 无权限 / 被占用）";
                open_trace_stage(*job, "load", 0.0, "unreachable");
            } else {
            auto b = BookFactory::create(job->path);
            if (!b || !b->load(job->path)) {
                job->ok = false;
                // B6：格式不支持由工厂判定；其余类别由解析器在失败点标注。
                job->errorKind = b ? static_cast<int>(b->load_error_kind())
                                   : static_cast<int>(LoadErrorKind::Unsupported);
                job->error = b ? b->get_error() : std::string("unsupported format");
                if (job->error.empty()) job->error = "load failed";
                // Book → 中性载荷镜像：kind 以 load_error_kind() 为准，其余取结构化记录。
                const bookfail::LoadFailure lf = b ? b->load_failure() : bookfail::LoadFailure();
                job->failure.kind    = job->errorKind;
                job->failure.stage   = static_cast<int>(lf.stage);
                job->failure.code    = lf.code;
                job->failure.file    = lf.file.empty() ? job->path : lf.file;
                job->failure.message = job->error;
                job->failure.detail  = lf.detail;
            } else {
                job->ok = true;
                job->book = std::move(b);
                // 解析段在此闭合：load() 已返回，紧随其后的统计/缓存回写属排版段。
                job->unpackMs = openstage::unpack_ms();
                job->parseMs = openstage::parse_ms();
                job->tLoadEnd = std::chrono::steady_clock::now();
                const auto tStats = std::chrono::steady_clock::now();
                haveStamp = file_stamp(job->path, fileSize, fileMtime);
                const auto& sp = job->book->get_spine();
                ui_portable::BookCacheData cached;
                const bool cacheHit = haveStamp &&
                    ui_portable::book_cache_load(job->path, fileSize, fileMtime, cached) &&
                    cached.spineCount == static_cast<int>(sp.size());
                // 字数统计可能需全章解压（EPUB）；冷启动缓存命中则直接复用，
                // 否则昂贵的格式延后到首屏后后台补算。
                if (cacheHit && cached.totalWords > 0) {
                    job->totalWords = cached.totalWords;
                    job->wordsDeferred = false;
                } else {
                    job->wordsDeferred = job->book->defer_word_count();
                    if (!job->wordsDeferred)
                        job->totalWords = static_cast<int>(job->book->get_total_words());
                }
                // 阶段 2：流式书逐章纯文本字节数，供 BookMetrics 估算全书高度。
                // 冷启动缓存命中先复用；未命中再查容器元数据，最后按文件大小摊分。
                if (!job->book->is_paged() && !job->book->is_fxl()) {
                    if (cacheHit && cached.chapterChars.size() == sp.size())
                        job->chapterChars = cached.chapterChars;
                    else
                        job->chapterChars = job->book->get_chapter_text_sizes();
                    bool allZero = !job->chapterChars.empty();
                    for (uint32_t v : job->chapterChars)
                        if (v != 0) { allZero = false; break; }
                    if (job->chapterChars.size() != sp.size() || allZero) {
                        uint64_t per = 0;
                        std::error_code ec;
                        const auto sz = std::filesystem::file_size(
                            plat::fs_path_from_utf8(job->path), ec);
                        if (!ec && !sp.empty())
                            per = static_cast<uint64_t>(sz) / sp.size();
                        job->chapterChars.assign(sp.size(),
                            static_cast<uint32_t>(std::min<uint64_t>(per, 0xFFFFFFFFu)));
                    }
                }
                // B4：目录冷缓存命中时跳过 pkg.toc 遍历（解析器差异由缓存统一）。
                if (cacheHit && !cached.toc.empty()) {
                    job->toc.reserve(cached.toc.size());
                    for (const auto& n : cached.toc) {
                        OCFNavPoint np;
                        np.label = n.label;
                        np.href = n.href;
                        np.order = n.order;
                        np.spine = n.spine;
                        np.fragment = n.fragment;
                        job->toc.push_back(std::move(np));
                    }
                    job->tocCached = true;
                }
                // 回写缓存：TOC 总是取解析结果，供下次冷启动使用。
                if (haveStamp) {
                    ui_portable::BookCacheData out;
                    out.spineCount = static_cast<int>(sp.size());
                    out.chapterChars = job->chapterChars;
                    out.totalWords = job->totalWords;
                    const auto& pkg = job->book->get_ocf_package();
                    out.toc.reserve(pkg.toc.size());
                    for (const auto& np : pkg.toc) {
                        ui_portable::CachedNavPoint n;
                        n.label = np.label;
                        n.href = np.href;
                        n.order = np.order;
                        n.spine = np.spine;
                        n.fragment = np.fragment;
                        out.toc.push_back(std::move(n));
                    }
                    ui_portable::book_cache_save(job->path, fileSize, fileMtime, out);
                }
                job->statsMs = elapsed_ms(tStats);
            }
            }   // end: 可达性预检 else（不可达分支不碰容器解析）
            job->loadMs = elapsed_ms(tLoad);
        } catch (const std::exception& e) {
            job->ok = false;
            job->error = e.what() ? e.what() : "open book failed";
        } catch (...) {
            job->ok = false;
            job->error = "open book failed";
        }
        openstage::end();
        if (job->ok) {
            open_trace_stage(*job, "load", job->loadMs,
                             "spine=" + std::to_string(job->book->get_spine().size()));
            open_trace_stage(*job, "stats", job->statsMs,
                             std::string("words=") +
                                 (job->wordsDeferred ? "deferred"
                                                     : std::to_string(job->totalWords)));
        } else {
            open_trace_stage(*job, "load", job->loadMs, "fail=" + job->error);
        }
        // CallAfter 线程安全：把结果投递到 wx 主循环（UI 线程）执行。
        wxTheApp->CallAfter([job]() { apply_open_book(job); });
    });
    return true;
}

// 首屏后补算字数：EPUB 首次统计需全章解压（Gumbo 热点），不阻塞首帧。
// 复用主 Book 只读统计（EPUB 逐章放锁，翻页解压可穿插），不再二次解析全书。
static void start_deferred_word_count(uint64_t gen, std::shared_ptr<Book> book,
                                      const std::string& identity_path) {
    if (!book) return;
    job_queue().submit(JobPriority::Background,
                       [gen, book = std::move(book), identity_path](const JobToken& token) {
        int words = 0;
        try {
            words = static_cast<int>(book->get_total_words());
        } catch (...) {
        }
        if (words > 0) {
            uint64_t sz = 0, mt = 0;
            if (file_stamp(identity_path, sz, mt))
                ui_portable::book_cache_update_words(identity_path, sz, mt, words);
        }
        if (words <= 0 || token.cancelled() || !wxTheApp) return;
        wxTheApp->CallAfter([gen, book, identity_path, words]() {
            if (g_host.openGeneration.current() != gen) return;
            if (g_host.active->book != book) return;
            if (!g_recorder) return;
            auto& rec = g_recorder->m_book_record;
            if (rec.totalWords == 0) {
                rec.totalWords = words;
                g_recorder->flushAsync();
                obs::crumb("book", "deferred words " + std::to_string(words));
                open_trace_line("[open#" + std::to_string(gen) + "] words " +
                                std::to_string(words) + " total=1");
            }
        });
    });
}

// R3-2：按书重建目录模型。open_book 与切标签快路径共用——目录栏是控件级资源，
// 换书必须整模型重建；只切标签而不重建会让目录停在上本书。
// tocOverride 为冷启动缓存命中的目录（nullptr 时读解析器 TOC）。
static double g_tocModelBuildMs = 0.0;
double toc_model_build_ms() { return g_tocModelBuildMs; }

// 分段计时（诊断）：摊平 / 父链还原 / 建模型 / 收尾（编号+spineFirst+keyFirst）。
// 8.9 万标题的书上「打开目录」到底花在哪一段，只能靠这四个数说话。
struct TocPhase { double flatten = 0, parents = 0, build = 0, finalize = 0, expand = 0; };
static TocPhase g_tocPhase;
std::string toc_build_phases()
{
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "flatten_ms=%.2f parents_ms=%.2f build_ms=%.2f finalize_ms=%.2f expand_ms=%.2f",
                  g_tocPhase.flatten, g_tocPhase.parents, g_tocPhase.build, g_tocPhase.finalize,
                  g_tocPhase.expand);
    return std::string(buf);
}

static double ms_since(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void toc_rebuild_tree(const std::shared_ptr<Book>& book, const std::string& path,
                      const std::vector<OCFNavPoint>* tocOverride) {
    if (!g_host.toc || !book) return;
    const auto tTocBuild = std::chrono::steady_clock::now();
    struct TocBuildTimer {
        std::chrono::steady_clock::time_point t0;
        ~TocBuildTimer() {
            g_tocModelBuildMs = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - t0).count();
        }
    } tocBuildTimer{tTocBuild};
    // A2：切书前冲刷上一本书的目录展开状态（脏写节流：只在切书/退出落盘）。
    if (!g_host.tocStateBookPath.empty() && g_host.tocStateBookPath != path)
        flush_toc_state();
    g_host.tocStateBookPath = path;

    const auto& spine = book->get_spine();
    // A2三来源共用层级化构建：EPUB(递归 level)/MOBI(INDX tag4)/DjVu(NAVM
    // 嵌套配额)/PDF 书签/漫画标题 的 OCFNavPoint.order 均为真实深度，
    // 经 toctree::build_parents 还原父子（跳跃钳制防孤儿），按 href 反查 spine。
    toc_model::Model model;
    bool tocTreeBuilt = false;
    {
        const auto& pkg = book->get_ocf_package();
        // B4：冷缓存命中的目录直接使用，避免再次遍历解析器 TOC 结构。
        const std::vector<OCFNavPoint>& tocPts = tocOverride ? *tocOverride : pkg.toc;
        if (!tocPts.empty()) {
            std::vector<int> depths, spines;
            std::vector<std::string> labels, keys, hrefs;
            depths.reserve(tocPts.size());
            spines.reserve(tocPts.size());
            labels.reserve(tocPts.size());
            keys.reserve(tocPts.size());
            hrefs.reserve(tocPts.size());
            const auto tFlatten = std::chrono::steady_clock::now();
            for (const auto& np : tocPts) {
                depths.push_back(np.order);
                spines.push_back(np.spine);
                labels.push_back(np.label);
                keys.push_back(toc_node_key(np.label, np.href));
                hrefs.push_back(np.href);
            }
            g_tocPhase.flatten = ms_since(tFlatten);
            // SIMP-15：CHM 的 .hhk 关键字索引附在目录末尾，一个可折叠分组
            //（顶级一行 + 关键字行）。索引由解析器重建（便宜），不进 book_cache。
            const auto& keyword_index = book->get_topic_index();
            if (!keyword_index.empty() && keyword_index.front().spine >= 0) {
                constexpr size_t kMaxIndexRows = 1500;
                const size_t rows = std::min(keyword_index.size(), kMaxIndexRows);
                const int header_spine = keyword_index.front().spine;
                const std::string fmt_utf8 =
                    std::string(tr_label("ui.toc.chm.index").utf8_str());
                const wxString header = wxString::Format(
                    wxString::FromUTF8(fmt_utf8.c_str()), static_cast<int>(rows));
                depths.push_back(0);
                spines.push_back(header_spine);
                labels.push_back(std::string(header.utf8_str()));
                keys.push_back("chm-index");
                hrefs.push_back(spine[static_cast<size_t>(header_spine)].href);
                for (size_t i = 0; i < rows; ++i) {
                    const auto& entry = keyword_index[i];
                    if (entry.spine < 0 || static_cast<size_t>(entry.spine) >= spine.size())
                        continue;
                    depths.push_back(1);
                    spines.push_back(entry.spine);
                    labels.push_back(entry.keyword);
                    keys.push_back("chm-index:" + entry.keyword);
                    hrefs.push_back(spine[static_cast<size_t>(entry.spine)].href);
                }
            }
            const auto tParents = std::chrono::steady_clock::now();
            const std::vector<int> parents = toctree::build_parents(depths);
            g_tocPhase.parents = ms_since(tParents);
            // B3：目标已在解析期归一化（href→spine/fragment），App 不再建映射。
            const auto tBuild = std::chrono::steady_clock::now();
            toc_model::build(model, parents, spines, labels, keys, hrefs,
                             static_cast<int>(spine.size()));
            g_tocPhase.build = ms_since(tBuild);
            tocTreeBuilt = !model.nodes.empty();
        }
    }
    if (!tocTreeBuilt) {
        // 无目录点（或全部未命中 spine）：逐章回退为顶级行。
        model.clear();
        for (size_t i = 0; i < spine.size(); ++i) {
            std::string label = book->get_chapter_name_by_id(static_cast<int>(i));
            if (label.empty()) label = "Chapter " + std::to_string(i + 1);
            toc_model::add_root(model, static_cast<int>(i), label,
                                toc_node_key(label, ""), spine[i].href);
        }
    }
    // C 批：DjVu 无 NAVM/OUTL 大纲时目录为逐页索引回退，面板首项插入说明行
    //（不可导航、无编号；文案走两份 lang）。
    if (book->toc_is_page_index())
        toc_model::add_note(model, std::string(tr_label("ui.toc.djvu.page_index").utf8_str()));
    const auto tFinalize = std::chrono::steady_clock::now();
    toc_model::finalize(model);
    g_tocPhase.finalize = ms_since(tFinalize);

    // A2 增量：默认全折叠；有 [toc_state] 记忆则按 id 恢复；
    // 当前阅读章节路径强制展开，保证选中项可见。
    std::vector<std::string> saved;
    if (const auto it = g_cfg.toc_state.find(toc_state_key(path));
        it != g_cfg.toc_state.end())
        saved = it->second;
    // 标题收集撞上限：显式在**末尾**留一行说明，用户读到最后一章就知道「还有没进来的」，
    // 而不是以为目录就这么长（2000 上限时代的静默截断）。
    if (book->toc_heading_truncated()) {
        std::string msg(tr_label("ui.toc.truncated").utf8_str());
        const std::size_t capN = book->toc_heading_cap() > 0 ? book->toc_heading_cap()
                                                            : toc_model::kHeadingCapShown;
        const std::string cap = std::to_string(capN);
        if (const std::size_t pos = msg.find("%1"); pos != std::string::npos)
            msg.replace(pos, 2, cap);
        toc_model::add_tail_note(model, msg);
    }
    const int current = toc_model::first_for_spine(model, g_host.active->cur_spine);
    const auto tExpand = std::chrono::steady_clock::now();
    toc_model::apply_expanded_keys(model, saved, kTocStateMaxKeys, current);
    g_tocPhase.expand = ms_since(tExpand);

    obs::crumb("toc", "nodes=" + std::to_string(model.nodes.size()) +
                      " roots=" + std::to_string(model.roots.size()));
    g_host.toc->SetModel(std::move(model));
}

static void apply_open_book(std::shared_ptr<OpenBookJob> job) {
    const std::string& path = job->path;
    const std::string bookKey = book_identity_key(path);
    // A-2：代际/目标标签判定收敛到纯状态机；代际过期（被更新请求取代或宿主
    // 已销毁）在此（UI 线程）析构其 Book，不触碰任何 wx 控件。
    const auto plan = uitabs::plan_apply(make_tab_view(), job->gen, bookKey);
    if (plan.kind == uitabs::ApplyKind::Stale) {
        job->book.reset();
        return;
    }
    // S-2：多标签开关门控——单标签模式（默认）开新书=替换当前标签槽（全局只留一个
    // 阅读视图，标签栏隐藏）；多标签模式沿用「同身份键复用 / 否则新增（上限 8）」。
    const bool multiTabs = g_cfg.enable_tabs;
    const auto openPlan = uitabs::plan_open_target(make_tab_view(), bookKey, multiTabs);
    struct BusyGuard {
        uint64_t gen;
        ~BusyGuard() {
            if (g_host.openGeneration.current() == gen) {
                g_host.openBookBusy = false;
                g_host.openPendingPath.clear();
            }
        }
    } busyGuard{job->gen};
    const auto tApply = std::chrono::steady_clock::now();
    // ③ apply 细分打点：把冷/热之间那 300+ ms 分到 tab / recorder / setup 三件事上。
    // 关闭态只剩 2 次 steady_clock::now()（约 40 ns），不改变任何行为。
    auto tMarkTab = tApply;
    auto tMarkRecorder = tApply;
    try {
    if (!job->ok || !job->book) {
        // B5：失败文案经契约 on_book_load_error 通道落错误页（Payload.message）。
        open_trace_stage(*job, "apply", elapsed_ms(tApply),
                         "fail kind=" + std::to_string(job->errorKind));
        notify::Payload p;
        p.message = job->error.empty() ? std::string("load failed") : job->error;
        p.loadErrorKind = job->errorKind;
        p.loadFailure   = job->failure;
        p.loadFailure.message = p.message;
        obs::crumb("book", "load failed: " + p.message);
        if (g_recorder)
            g_recorder->recordOpenEvent(-1, path, static_cast<int>(job->loadMs),
                                        10 + job->errorKind);
        host::on_book_load_error(p);
        return;
    }
    auto b = job->book;
    // 换书清空后端位图缓存：image_cache 的键只有 "base|src"，两本书同相对路径的
    // 图片会互相命中上一本留下的像素。
    if (g_host.active && g_host.active->target) g_host.active->target->clear_device_caches();
    obs::crumb("book", (job->cached ? "warm " : "parsed ") +
               std::to_string(b->get_spine().size()) + " chapters");
    // A3：开书结果落到「该路径对应的标签」的 TabState，而非当前 active——
    // 异步开书期间用户可能已切标签，active 已指向别的书。先按路径定位标签
    // 并重指 active/预排版池，再走后续登记/排版（与 tabs_switch 同口径）。
    {
        // 新建标签时 openPlan.target 是「即将创建」的下标（此刻尚不存在），
        // 不能按已有标签处理——登记分支会在下方创建它并重指 active。
        const int targetTab = openPlan.create ? -1 : openPlan.target;
        if (targetTab >= 0) {
            // S-2：单标签模式复用槽位装入新书——先改写身份/标题并置 loaded=false，
            // 让下方换书重置与「按书重载阅读偏好」照常发生（否则旧书偏好串到新书）。
            if (!multiTabs) {
                TabState* reuse = g_host.tabStates[static_cast<size_t>(targetTab)].get();
                if (reuse && reuse->identityKey != bookKey) {
                    reuse->path = path;
                    reuse->title = fs_filename_u8(path);
                    reuse->identityKey = bookKey;
                    reuse->loaded = false;
                }
            }
            g_host.active = g_host.tabStates[static_cast<size_t>(targetTab)].get();
            rebind_pl_globals(pl_pool_for(targetTab));
            // A3：未加载标签强制重载阅读偏好（防 defaultTab/旧标签内存快照串给新书）；
            // 已加载标签保留其快照并重镜像 g_cfg。
            if (!g_host.active->loaded) {
                g_host.active->viewPrefsLoaded = false;
            } else if (g_host.active->viewPrefsLoaded) {
                const auto& vp = g_host.active->viewPrefs;
                g_cfg.reading_layout_mode = vp.layout_mode;
                g_cfg.reading_two_page = vp.two_page;
                g_cfg.reading_vertical = vp.vertical;
                g_cfg.reading_fxl_dual = vp.fxl_dual;
                g_cfg.reading_continuous = vp.continuous;
                g_cfg.page_mode = vp.continuous ? 0 : 1;
            }
        }
    }
    g_host.active->lastError.clear();
    g_host.active->lastErrorKind = 0;
    g_host.active->homeActive = false;
    g_host.startupOpening = false;   // SIMP-72：书已落地，骨架态结束
    g_host.startupOpeningTitle.clear();

    // batch25：登记标签（快照语义）。同一身份键只登记一次；程序性页切换不重入。
    if (g_host.tabs)
    {
        int existing = openPlan.target;
        if (openPlan.create)
        {
            auto ts = std::make_unique<TabState>();
            ts->path = path;
            ts->title = fs_filename_u8(path);
            ts->identityKey = bookKey;
            g_host.tabStates.push_back(std::move(ts));
            // AddPage 首页会把选择从 -1 切到 0 并触发 PAGE_CHANGED；抑制重入，
            // 避免事件回调内再次 open_book 形成递归开书路径。
            g_host.suppressTabEvent = true;
            g_host.tabs->AddPage(new wxPanel(g_host.tabs),
                wxString::FromUTF8(g_host.tabStates.back()->title), false);
            g_host.suppressTabEvent = false;
            existing = static_cast<int>(g_host.tabStates.size()) - 1;
        }
        else if (!multiTabs && existing >= 0 &&
                 g_host.tabs->GetPageCount() > existing)
        {
            // S-2：单标签模式复用槽位——标签标题同步为新书名（标签条一并更新）。
            g_host.suppressTabEvent = true;
            g_host.tabs->SetPageText(existing, wxString::FromUTF8(fs_filename_u8(path)));
            g_host.suppressTabEvent = false;
            g_host.tabStates[static_cast<size_t>(existing)]->title = fs_filename_u8(path);
        }
        if (existing >= 0) {
            if (g_host.tabs->GetSelection() != existing) {
                g_host.suppressTabEvent = true;
                g_host.tabs->SetSelection(existing);
                g_host.suppressTabEvent = false;
            }
            // 方案 A：active 重指到该标签的 TabState（开书路径同书缓存命中）。
            g_host.active = g_host.tabStates[static_cast<size_t>(existing)].get();
            rebind_pl_globals(pl_pool_for(existing));
            // A3：新标签强制重载阅读偏好（defaultTab 的内存快照不得串给新书）；
            // 已加载标签保留其快照（tab_state_activate 已重镜像）。
            if (!g_host.active->loaded) g_host.active->viewPrefsLoaded = false;
        }
        // 标签条显隐/标题/高亮统一走单一真源投影（多标签才显示）。
        tabs_sync_strip();
    }
    if (open_trace_enabled()) tMarkTab = std::chrono::steady_clock::now();
    // 无标签壳（defaultTab）也写全身份，保证 path/identityKey 单一真源。
    g_host.active->path = path;
    g_host.active->identityKey = bookKey;
    if (g_host.active->title.empty()) g_host.active->title = fs_filename_u8(path);
    // C：登记本次激活（保活池 LRU 驱逐据此判定最久未激活标签）。
    tab_mark_activated(g_host.active);

    // batch25 验证探针：SR_SETTINGS_DIR 存在时写标签数 + load_global 后的字号，
    // 供 xvfb 自动化断言"标签栏接线 + 设置保留生效"。
    if (const char* dir = std::getenv("SR_SETTINGS_DIR")) {
        const std::string probe = std::string(dir) + "/sr_linux_tabs.txt";
        if (FILE* f = std::fopen(probe.c_str(), "w")) {
            std::fprintf(f, "tabs=%zu font_size=%d active=%s\n",
                         g_host.tabStates.size(), static_cast<int>(g_cfg.font_size),
                         g_host.active ? g_host.active->title.c_str() : "");
            std::fclose(f);
        }
    }

    metrics_save_now();   // 换书前落盘上一书高度表（实测章）
    // A4：旧书留驻热切换缓存（最多 2 本），切回时跳过解析/统计。
    tab_book_cache_put(g_host.active->book, g_host.active->bookMetricChars);
    // 先释放旧书文档/worker 容器（worker 文档由独立容器支撑），再换书；
    // 否则 g_prelaidAlive 会把旧书 shared_ptr 及字体/图片缓存一直持有到退出。
    g_host.active->doc.reset();
    g_host.active->contNextDoc.reset();
    g_host.active->contNextSpine = -1;
    g_host.active->contPrevDoc.reset();
    g_host.active->contPrevSpine = -1;
    prelayout_clear_all();
    // SIMP-81：换书窗口内先解绑阅读会话，防旧会话把新书的章名写进旧 id。
    reading_session_clear();
    g_host.active->book = b;
    book_metrics_reset_for_book(b.get(), job->chapterChars);
    if (g_host.active->container) g_host.active->container->clear_svg_cache();   // 换书释放 SVG 文档/位图
    cancel_fullbook_impl();  // A1-1：换书终止旧书在扫的全书扫描，防悬空回调
    // 换书后先清排版缓存身份键（cacheBook 指针比较兜底，此处显式失效防串章）。
    g_host.active->cacheBook = nullptr;
    g_host.active->cacheSpine = -1;
    g_host.active->cacheHtml.clear();
    g_host.active->cacheFontSize = -1;
    g_host.active->cacheLineHeight = -1.0f;
    g_host.active->cacheDocWidth = -1;
    g_host.active->cacheLayoutW = -1;
    g_host.active->cacheFontFamily.clear();
    g_host.active->cacheFamilyOverride = false;
    // B-P1-3：换书同步失效预处理缓存（preBook 指针比较兜底，此处显式清空防串章）。
    g_host.active->preBook = nullptr;
    g_host.active->preSpine = -1;
    g_host.active->preFp = 0;
    g_host.active->preRaw.clear();
    g_host.active->preHtml.clear();
    g_host.active->prePlain.clear();
    // 换书清零上一书残留的章节内状态（查找命中 / 图片表下标），防越界引用旧书数据。
    g_host.active->hitOffsets.clear();
    g_host.active->findSel = -1;
    // 全书会话（fbsHits）也属于上一本书：浮层关闭后命中集不再被清（v7 保留会话），
    // 所以换书必须显式清掉，否则 n/N 会拿旧书的 spine/offset 去跳新书。
    cancel_fullbook_impl();
    // 跨章命中偏移属于上一本书：切书/切标签后不得套用到新书首帧。
    g_host.active->pendingHit = false;
    g_host.active->pendingHitOffset = 0;
    // L1-b：换书清空选区与待定位锚点，防旧书坐标残留。
    clear_selection();
    g_host.active->pendingFragment.clear();
    // SIMP-9：换书/重载同一标签，旧书的返回栈一律作废（点返回不能跳进上一本书）。
    g_host.active->navHistory.clear();
    // R3/B-3：重载同一标签时先取会话快照（TabState 是唯一真源，下面会清零重算）。
    const BookSessionState memSess = book_session_capture(*g_host.active);
    g_host.active->cur_spine = 0;
    g_host.active->scroll_y = 0.0f;
    g_host.active->loaded = true;
    int recSpine = 0;
    int recOffset = 0;
    if (g_recorder) {
        // B-2：同时传身份键，同一本书不同路径写法复用同一条记录（旧行惰性回填）。
        g_recorder->openBook(b->get_book_path(), bookKey);
        // S2：成功打开记一行 open_event（解析耗时用于「打开速度」统计）。
        g_recorder->recordOpenEvent(g_recorder->m_book_record.id, b->get_book_path(),
                                    static_cast<int>(job->loadMs), 0);
        BookRecord& rec = g_recorder->m_book_record;
        // 新书元信息补缺（标题/作者/字数），供统计与孤儿快照列使用。
        if (rec.title.empty()) rec.title = b->get_title();
        if (rec.author.empty()) rec.author = b->get_author();
        if (rec.totalWords == 0) {
            if (b->defer_word_count())
                start_deferred_word_count(job->gen, b, b->get_book_path());
            else
                rec.totalWords = job->totalWords;
        }
        // SIMP-30 §2：结构版本变了（分块/章节识别口径升级过）→ 用上下文指纹在新
        // 结构里找回位置，误差 ≤1 段；找回失败落章首并留痕。旧记录（版本 0）与
        // 本会话已有内存位置快照的场合都不参与，恢复观感与迁移前完全一致。
        if (!memSess.posKnown && rec.structureVersion > 0 &&
            static_cast<uint32_t>(rec.structureVersion) != b->structure_version()) {
            bookpos::Position previous;
            previous.structureVersion = static_cast<uint32_t>(rec.structureVersion);
            previous.spine = rec.lastSpineId;
            previous.spineCount = rec.spineCount;      // 旧口径的章节总数（尚未覆盖）
            previous.chapterOffset = rec.chapterCharOffset;
            previous.ratio = rec.anchorRatio;
            previous.context = rec.anchorSnippet;
            AnchorChapters chapters(*b);
            const bookpos::Resolved moved =
                bookpos::resolve(previous, chapters, b->structure_version());
            const std::string plain = moved.located ? chapters.chapter_plain(moved.spine)
                                                    : std::string();
            rec.lastSpineId = moved.spine;
            rec.chapterCharOffset = moved.chapterOffset;
            rec.structureVersion = static_cast<int>(b->structure_version());
            if (moved.located) {
                rec.anchorRatio = plain.empty()
                    ? 0.0f
                    : static_cast<float>(moved.chapterOffset) / static_cast<float>(plain.size());
                open_trace_line("[pos] migrated " + std::to_string(previous.spine) + "->" +
                                std::to_string(moved.spine) + " offset=" +
                                std::to_string(moved.chapterOffset));
            } else {
                // 落章首：清掉旧像素偏移与锚点，避免下一级降级把位置又拉回旧章。
                rec.anchorRatio = 0.0f;
                rec.anchorSnippet.clear();
                rec.anchorFingerprint.clear();
                rec.lastOffset = 0;
                // 不静默：这条是一次性的（解析器版本变更后每人每书一次）。
                std::fprintf(stderr, "[pos] 位置找回失败，已落到章首：%s\n",
                             moved.note.c_str());
                std::fflush(stderr);
                open_trace_line("[pos] fallback spine=" + std::to_string(moved.spine) +
                                " note=" + moved.note);
            }
        }
        rec.spineCount = static_cast<int>(b->get_spine().size());
        recSpine = rec.lastSpineId;
        recOffset = rec.lastOffset;
        // R3：登记待应用锚点；像素偏移先作三级兜底，首帧排版后按三级降级定位。
        g_host.active->pendingAnchor = true;
        g_host.active->pendingRatio = rec.anchorRatio;
        g_host.active->pendingDocH = rec.anchorDocH;
        g_host.active->pendingSnippet = rec.anchorSnippet;
        g_host.active->pendingFingerprint = rec.anchorFingerprint;
        g_host.active->pendingLastOffset = rec.lastOffset;
    }
    if (open_trace_enabled()) tMarkRecorder = std::chrono::steady_clock::now();
    // B-3：位置恢复单一规则——本会话内存快照优先（比 recorder 异步落库新），
    // 否则用记录库；章节钳制与负偏移归零统一在 resolve_session_restore。
    const int max_sp = std::max(0, static_cast<int>(b->get_spine().size()) - 1);
    const SessionRestore restored =
        resolve_session_restore({memSess.posKnown, memSess.spine, memSess.scroll,
                                 recSpine, recOffset, max_sp});
    g_host.active->cur_spine = restored.spine;
    g_host.active->scroll_y = restored.scroll;
    // SIMP-83：开书中挂起的跳转必须在这一次恢复**之后**应用（顺序就是判据：
    // 先按记录库落上次位置，再由挂起目标覆盖一次）。反臂 SR_NAVJUMP_OLD=1 跳过这里。
    if (g_host.pendingNavJump.valid) {
        const HostState::PendingNavJump jump = g_host.pendingNavJump;
        g_host.pendingNavJump.valid = false;   // 一次消费：开失败/被取代的场合不会再落到别的书
        if (open_trace_enabled()) {
            open_trace_line("[nav] restore spine=" + std::to_string(restored.spine) +
                            " recSpine=" + std::to_string(recSpine) +
                            " memKnown=" + (memSess.posKnown ? "1" : "0") +
                            " pending=" + std::to_string(jump.spine) + " t=" +
                            std::to_string(nav_trace_ms()));
        }
        if (navjump_old()) {
            if (open_trace_enabled())
                open_trace_line("[nav] pending jump dropped (SR_NAVJUMP_OLD) t=" +
                                std::to_string(nav_trace_ms()));
        } else if (!jump.path.empty() &&
                   book_identity_key(jump.path) != book_identity_key(b->get_book_path())) {
            if (open_trace_enabled())
                open_trace_line("[nav] pending jump dropped (other book) t=" +
                                std::to_string(nav_trace_ms()));
        } else if (jump.spine < 0 || jump.spine >= static_cast<int>(b->get_spine().size())) {
            // 记录里的章在当前结构里不存在：落回上次位置，并给与统计页同一句话的提示。
            if (open_trace_enabled())
                open_trace_line("[nav] pending jump rejected spine=" + std::to_string(jump.spine) +
                                " spineCount=" + std::to_string(b->get_spine().size()) +
                                " restore=" + std::to_string(restored.spine) + " t=" +
                                std::to_string(nav_trace_ms()));
            status_text(std::string(lang::tr_or("stats.chapters.unlocatable",
                                                "该书记录的章节与当前结构不一致，无法定位")));
        } else {
            // 本次点击比「上次位置」新：目标章优先，记录库的章内锚点（比例/片段/像素）撤掉。
            g_host.active->pendingAnchor = false;
            g_host.active->pendingRatio = -1.0f;
            g_host.active->pendingDocH = -1.0f;
            g_host.active->pendingSnippet.clear();
            g_host.active->pendingFingerprint.clear();
            g_host.active->pendingLastOffset = 0;
            g_host.active->cur_spine = jump.spine;
            g_host.active->scroll_y = static_cast<float>(jump.local);
            g_host.active->navTargetValid = true;
            g_host.active->navTargetSpine = jump.spine;
            g_host.active->navTargetLocal = jump.local;
            if (open_trace_enabled())
                open_trace_line("[nav] jump applied spine=" + std::to_string(jump.spine) +
                                " local=" + std::to_string(jump.local) +
                                " restore_was=" + std::to_string(restored.spine) + " t=" +
                                std::to_string(nav_trace_ms()));
            obs::crumb("nav", "open-jump spine=" + std::to_string(jump.spine));
        }
    }
    // SIMP-15：包外引用（../ 越出包根）只统计不失败；SR_TRACE=open 下打一行提示。
    {
        const BookFormatInfo info = b->format_info();
        const auto it = info.raw_info.find("escaped_refs");
        if (it != info.raw_info.end() && !it->second.empty())
            open_trace_line("[open] escaped refs rejected=" + it->second);
    }
    if (memSess.posKnown) {
        g_host.active->pendingAnchor = false;
        g_host.active->pendingRatio = -1.0f;
        g_host.active->pendingDocH = -1.0f;
        g_host.active->pendingSnippet.clear();
        g_host.active->pendingFingerprint.clear();
        g_host.active->pendingLastOffset = 0;
    }
    if (g_host.active->container) g_host.active->container->set_book(b);
    // SIMP-81：位置已恢复（cur_spine/scroll），把阅读会话绑到这本书上
    // （记录行已由上面的 openBook() 装载，这里不再重读，避免覆盖位置迁移结果）。
    reading_session_bind_loaded();
    // C：新标签已完成 open_book；若保活标签数超上限，驱逐最久未激活的后台标签
    // （释放 doc/容器/渲染对象，保留位置/偏好快照；切回走冷启动重载）。
    tabs_evict_lru_if_needed();

    double tocMs = 0.0;
    std::chrono::steady_clock::time_point tToc{};
    if (g_host.toc) {
        tToc = std::chrono::steady_clock::now();
        toc_rebuild_tree(b, path,
                         (job->tocCached && !job->toc.empty()) ? &job->toc : nullptr);
        tocMs = elapsed_ms(tToc);
    } else {
        tToc = std::chrono::steady_clock::now();
    }
    open_span_mark_apply(*job);
    render_current_chapter();
    // batch17：立即冲刷挂起的重绘（gdk_window_process_updates）。wxGTK 下
    // Refresh 排队的 damage 若并入 GTK 首轮全量绘制周期，实测可能被裁剪
    // 丢弃，画布停留在未绘制状态；Update() 强制同步出图，三种开书入口
    // （argv/菜单/拖放）统一受益。
    // 首章下放 worker 时 doc 仍为空：此处 Update() 只会把旧主页/空白同步重绘一次
    //（SDL 兼容层 Update 是真正的整帧绘制），白耗一次出图并可能闪旧帧；等 worker
    // 文档落地后的刷新负责首帧即可。已有 doc（页族书同步渲染/换章）仍立即出图。
    // 排版段先闭合再出图：Update() 是同步整帧绘制，若把打点放在它之后，
    // 这一帧会被判成「画的还是旧内容」而被跳过，首帧段永远等不到下一帧。
    if (g_host.active->doc) {
        open_trace_layout_done();
        open_first_frame_content_ready();
    }   // 页族书同步出文档 → 排版段闭合
    if (g_host.canvas && g_host.active->doc) g_host.canvas->Update();
    // batch16 遗留-3：窗口标题随书名更新（沿父链找 wxFrame；argv/菜单/拖放
    // 三种入口统一在此生效）。D6：走唯一出口（与状态更新同一份截断/清理规则）。
    apply_window_title(window_book_title(b.get(), path), std::string());
    if (open_trace_enabled()) {
        // tab=新建标签页/切页；recorder=记录库建行+open_event（UI 线程 SQLite）；
        // setup=高度表重建/缓存清空/换书重置/set_book/驱逐；toc=目录树重建；
        // tail=toc 之后到 apply 结束（含 render_current_chapter 派发、标题设置等），
        // 冷开时这一栏曾是 435 ms 的「首次建渲染对象」所在处，由 render_objects /
        // current_chapter 两行细分。
        char bd[224];
        std::snprintf(bd, sizeof(bd), "tab=%lld recorder=%lld setup=%lld toc=%lld tail=%lld",
                      static_cast<long long>(elapsed_ms(tApply, tMarkTab)),
                      static_cast<long long>(elapsed_ms(tMarkTab, tMarkRecorder)),
                      static_cast<long long>(elapsed_ms(tMarkRecorder, tToc)),
                      static_cast<long long>(tocMs),
                      static_cast<long long>(elapsed_ms(tToc)));
        open_trace_line("[open#" + std::to_string(job->gen) + "] apply_split " + bd);
    }
    open_trace_stage(*job, "toc_build", tocMs);
    open_trace_stage(*job, "apply", elapsed_ms(tApply),
                     std::string("first_doc=") + (g_host.active->doc ? "1" : "0"));
    return;
    } catch (const std::exception& e) {
        notify::Payload pe;
        const std::string why = (e.what() && e.what()[0]) ? e.what() : job->error;
        pe.message = std::string("open book failed: ") + job->path +
                     (why.empty() ? std::string() : " (" + why + ")");
        pe.loadFailure.stage   = static_cast<int>(bookfail::LoadErrorStage::Render);
        pe.loadFailure.code    = "OPEN-01";
        pe.loadFailure.file    = job->path;
        pe.loadFailure.message = pe.message;
        pe.loadFailure.detail  = why;
        host::on_book_load_error(pe);
    } catch (...) {
        // 开书链路任何逃逸异常统一落 B5 错误页通道，不再冒泡到 wx 主循环弹
        // 模态异常框（旧版该模态框消息泵会重入开书/排版，叠加成栈溢出）。
        notify::Payload pe;
        pe.message = std::string("open book failed: ") + job->path;
        pe.loadFailure.stage   = static_cast<int>(bookfail::LoadErrorStage::Render);
        pe.loadFailure.code    = "OPEN-01";
        pe.loadFailure.file    = job->path;
        pe.loadFailure.message = pe.message;
        host::on_book_load_error(pe);
    }
}


} // namespace ui_portable
