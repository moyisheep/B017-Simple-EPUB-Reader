// C1：从 HostContract.cpp 机械搬迁的开书控制器（纯搬迁，行为不变）。
// C2：开书加载/延迟字数改投统一 JobQueue（Background 优先级）。
#include "HostInternal.h"
#include "JobQueue.h"
#include "BookCache.h"   // B4：冷启动 TOC/字符数/字数缓存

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
    int totalWords = 0;
    std::vector<uint32_t> chapterChars;   // 阶段 2：每 spine 纯文本字节数（估高）
    std::vector<OCFNavPoint> toc;         // B4：冷启动缓存命中的目录（省解析）
    bool tocCached = false;
    // C4：SR_TRACE=open 阶段计时（提交/解析/统计/建树/首帧）。
    std::chrono::steady_clock::time_point tSubmit{};
    double loadMs = -1.0;
    double statsMs = -1.0;
    bool wordsDeferred = false;
};

// ---- C4：开书阶段 trace（SR_TRACE=open → stderr + settings 目录 sr_open_trace.txt）----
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
    std::ofstream f(dir + "sr_open_trace.txt", std::ios::app);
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
// 首帧只记一次：apply 后同步有文档则立即记；连续模式由 worker 采纳时记。
static bool g_openTraceFirstFramePending = false;
static uint64_t g_openTraceGen = 0;
static std::chrono::steady_clock::time_point g_openTraceSubmit{};
static void open_trace_mark_apply(uint64_t gen, std::chrono::steady_clock::time_point submit) {
    g_openTraceFirstFramePending = open_trace_enabled();
    g_openTraceGen = gen;
    g_openTraceSubmit = submit;
}
void open_trace_first_frame() {
    if (!g_openTraceFirstFramePending) return;
    g_openTraceFirstFramePending = false;
    OpenBookJob j;
    j.gen = g_openTraceGen;
    open_trace_stage(j, "first_frame", elapsed_ms(g_openTraceSubmit),
                     "total=1");
}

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
    // B-P1-1：create+load 重活移到后台线程，本函数仅派发并立即返回（请求已接受）。
    // 快速连续开书：每次递增 generation，旧任务完成回调因代际过期被丢弃（last-wins）；
    // 开书中关窗：destroy_host 递增代际，在途回调不再触碰任何控件。
    const uint64_t gen = g_host.openGeneration.next();
    g_host.openBookBusy = true;
    g_host.openPendingPath = path;
    const std::string path8 = path;
    {
        const std::string leaf = fs_filename_u8(path8);
        obs::crumb("book", "open " + leaf);
    }
    auto job = std::make_shared<OpenBookJob>();
    job->gen = gen;
    job->path = path8;
    job->tSubmit = std::chrono::steady_clock::now();
    // A4：热切换命中驻留 Book（同路径且 size/mtime 未变）——跳过解析与统计。
    if (auto cached = tab_book_cache_take(path8, job->chapterChars)) {
        job->book = std::move(cached);
        job->ok = true;
        job->cached = true;
        job->loadMs = 0.0;
        job->statsMs = 0.0;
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
            auto b = BookFactory::create(job->path);
            if (!b || !b->load(job->path)) {
                job->ok = false;
                // B6：格式不支持由工厂判定；其余类别由解析器在失败点标注。
                job->errorKind = b ? static_cast<int>(b->load_error_kind())
                                   : static_cast<int>(LoadErrorKind::Unsupported);
                job->error = b ? b->get_error() : std::string("unsupported format");
                if (job->error.empty()) job->error = "load failed";
            } else {
                job->ok = true;
                job->book = std::move(b);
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
            job->loadMs = elapsed_ms(tLoad);
        } catch (const std::exception& e) {
            job->ok = false;
            job->error = e.what() ? e.what() : "open book failed";
        } catch (...) {
            job->ok = false;
            job->error = "open book failed";
        }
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

static void apply_open_book(std::shared_ptr<OpenBookJob> job) {
    // 代际过期：被更新的开书请求取代，或宿主已销毁（destroy_host 递增代际）。
    // 旧结果在此（UI 线程）析构其 Book，不触碰任何 wx 控件。
    if (g_host.openGeneration.is_stale(job->gen)) {
        job->book.reset();
        return;
    }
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
    try {
    if (!job->ok || !job->book) {
        // B5：失败文案经契约 on_book_load_error 通道落错误页（Payload.message）。
        open_trace_stage(*job, "apply", elapsed_ms(tApply),
                         "fail kind=" + std::to_string(job->errorKind));
        notify::Payload p;
        p.message = job->error.empty() ? std::string("load failed") : job->error;
        p.loadErrorKind = job->errorKind;
        obs::crumb("book", "load failed: " + p.message);
        host::on_book_load_error(p);
        return;
    }
    auto b = job->book;
    const std::string& path = job->path;
    obs::crumb("book", (job->cached ? "warm " : "parsed ") +
               std::to_string(b->get_spine().size()) + " chapters");
    // A3：开书结果落到「该路径对应的标签」的 TabState，而非当前 active——
    // 异步开书期间用户可能已切标签，active 已指向别的书。先按路径定位标签
    // 并重指 active/预排版池，再走后续登记/排版（与 tabs_switch 同口径）。
    {
        int targetTab = -1;
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == path) { targetTab = static_cast<int>(i); break; }
        if (targetTab < 0 && static_cast<int>(g_host.tabPaths.size()) < 8) {
            // 尚未登记（首本/命令行开书）：下方登记块会补建；此处先确保池存在。
        }
        if (targetTab >= 0) {
            while (static_cast<int>(g_host.tabStates.size()) <= targetTab)
                g_host.tabStates.push_back(std::make_unique<TabState>());
            g_host.active = g_host.tabStates[static_cast<size_t>(targetTab)].get();
            rebind_pl_globals(pl_pool_for(targetTab));
            // A3：未加载标签强制重载阅读偏好（防 defaultTab/旧标签内存快照串给新书）；
            // 已加载标签保留其快照并重镜像 g_cfg。
            if (targetTab < static_cast<int>(g_host.tabLoaded.size()) &&
                !g_host.tabLoaded[targetTab]) {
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
            // 方案 A：新标签同步建 TabState（与 tabPaths 同下标）。
            while (static_cast<int>(g_host.tabStates.size()) <
                   static_cast<int>(g_host.tabPaths.size()))
                g_host.tabStates.push_back(std::make_unique<TabState>());
            const wxString leaf = wxFileName(path).GetFullName();
            // AddPage 首页会把选择从 -1 切到 0 并触发 PAGE_CHANGED；抑制重入，
            // 避免事件回调内再次 open_book 形成递归开书路径。
            g_host.suppressTabEvent = true;
            g_host.tabs->AddPage(new wxPanel(g_host.tabs), leaf, false);
            g_host.suppressTabEvent = false;
            existing = static_cast<int>(g_host.tabPaths.size()) - 1;
        }
        if (existing >= 0) {
            if (g_host.tabs->GetSelection() != existing) {
                g_host.suppressTabEvent = true;
                g_host.tabs->SetSelection(existing);
                g_host.suppressTabEvent = false;
            }
            // 选中页已一致时也必须置位：首本打开走 AddPage（选择已是 0），
            // activeTab 若停在 -1，位置快照与 recorder 写入都会被跳过。
            g_host.activeTab = existing;
            // 方案 A：active 重指到该标签的 TabState（开书路径同书缓存命中）。
            if (existing < static_cast<int>(g_host.tabStates.size()))
                g_host.active = g_host.tabStates[static_cast<size_t>(existing)].get();
            rebind_pl_globals(pl_pool_for(existing));
            // A3：新标签强制重载阅读偏好（defaultTab 的内存快照不得串给新书）；
            // 已加载标签保留其快照（tab_state_activate 已重镜像）。
            if (existing >= 0 && existing < static_cast<int>(g_host.tabLoaded.size()) &&
                !g_host.tabLoaded[existing] && g_host.active) {
                g_host.active->viewPrefsLoaded = false;
            }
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

    metrics_save_now();   // 换书前落盘上一书高度表（实测章）
    // A4：旧书留驻热切换缓存（最多 2 本），切回时跳过解析/统计。
    tab_book_cache_put(g_host.active->book, g_host.active->bookMetricChars);
    // 先释放旧书文档/worker 容器（worker 文档由独立容器支撑），再换书；
    // 否则 g_prelaidAlive 会把旧书 shared_ptr 及字体/图片缓存一直持有到退出。
    srjs2::drop(g_host.active->doc.get());
    g_host.active->doc.reset();
    g_host.active->contNextDoc.reset();
    g_host.active->contNextSpine = -1;
    g_host.active->contPrevDoc.reset();
    g_host.active->contPrevSpine = -1;
    prelayout_clear_all();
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
    g_host.active->imageKeys.clear();
    g_host.active->imageIndex = -1;
    // 跨章命中偏移属于上一本书：切书/切标签后不得套用到新书首帧。
    g_host.active->pendingHit = false;
    g_host.active->pendingHitOffset = 0;
    // L1-b：换书清空选区与待定位锚点，防旧书坐标残留。
    clear_selection();
    g_host.active->pendingFragment.clear();
    g_host.active->cur_spine = 0;
    g_host.active->scroll_y = 0.0f;
    for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
        if (g_host.tabPaths[i] == path && i < g_host.tabLoaded.size())
            g_host.tabLoaded[i] = true;
    if (g_recorder) {
        g_recorder->openBook(b->get_book_path());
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
        rec.spineCount = static_cast<int>(b->get_spine().size());
        const int max_sp = std::max(0, static_cast<int>(b->get_spine().size()) - 1);
        g_host.active->cur_spine = std::clamp(rec.lastSpineId, 0, max_sp);
        // R3：登记待应用锚点；像素偏移先作三级兜底，首帧排版后按三级降级定位。
        g_host.active->pendingAnchor = true;
        g_host.active->pendingRatio = rec.anchorRatio;
        g_host.active->pendingSnippet = rec.anchorSnippet;
        g_host.active->pendingFingerprint = rec.anchorFingerprint;
        g_host.active->pendingLastOffset = rec.lastOffset;
        g_host.active->scroll_y = static_cast<float>(std::max(0, rec.lastOffset));
    }
    // 标签内存快照优先：本会话已写过位置快照的标签（tabPosKnown）切回时，
    // tabSpine/tabScroll 是即时值，而 recorder 落库异步（flushAsync）可能落后于
    // 最近一次滚动。首次开书/会话恢复的标签仍走 recorder 记录。
    for (size_t i = 0; i < g_host.tabPaths.size(); ++i) {
        if (g_host.tabPaths[i] != path) continue;
        if (g_host.tabPosKnown.count(path) > 0 &&
            i < g_host.tabSpine.size() && i < g_host.tabScroll.size()) {
            const int max_sp = std::max(0, static_cast<int>(b->get_spine().size()) - 1);
            g_host.active->cur_spine = std::clamp(g_host.tabSpine[i], 0, max_sp);
            g_host.active->scroll_y = std::max(0.0f, g_host.tabScroll[i]);
            g_host.active->pendingAnchor = false;
            g_host.active->pendingRatio = -1.0f;
            g_host.active->pendingSnippet.clear();
            g_host.active->pendingFingerprint.clear();
            g_host.active->pendingLastOffset = 0;
        }
        break;
    }
    if (g_host.active->container) g_host.active->container->set_book(b);

    double tocMs = 0.0;
    std::chrono::steady_clock::time_point tToc{};
    if (g_host.toc) {
        tToc = std::chrono::steady_clock::now();
        // A2：切书前冲刷上一本书的目录展开状态（脏写节流：只在切书/退出落盘）。
        if (!g_host.tocStateBookPath.empty() && g_host.tocStateBookPath != path)
            flush_toc_state();
        g_host.tocStateBookPath = path;

        // A3：整树构建/恢复期间冻结重绘；懒模型随书清空。
        struct TocFrozen {
            explicit TocFrozen(wxTreeCtrl* t) : t(t) { if (t) t->Freeze(); }
            ~TocFrozen() { if (t) t->Thaw(); }
            wxTreeCtrl* t;
        } tocFrozen(g_host.toc);
        g_tocLazy.clear();

        g_host.toc->DeleteAllItems();
        g_host.active->tocIds.clear();
        g_host.active->tocBySpine.clear();
        wxTreeItemId root = g_host.toc->AddRoot(L"TOC");
        const auto& spine = b->get_spine();
        // A2三来源共用层级化构建：EPUB(递归 level)/MOBI(INDX tag4)/DjVu(NAVM
        // 嵌套配额)/PDF 书签/漫画标题 的 OCFNavPoint.order 均为真实深度，
        // 经 toctree::build_parents 还原父子（跳跃钳制防孤儿），按 href 反查 spine。
        bool tocTreeBuilt = false;
        {
            const auto& pkg = b->get_ocf_package();
            // B4：冷缓存命中的目录直接使用，避免再次遍历解析器 TOC 结构。
            const std::vector<OCFNavPoint>& tocPts =
                (job->tocCached && !job->toc.empty()) ? job->toc : pkg.toc;
            // C 批：DjVu 无 NAVM/OUTL 大纲时目录为逐页索引回退，面板首项插入
            // 说明行（无 TocItemData，点击无动作；文案走两份 lang）。
            if (b->toc_is_page_index()) {
                g_host.toc->AppendItem(root, tr_label("ui.toc.djvu.page_index"),
                                       -1, -1, nullptr);
            }
            if (!tocPts.empty()) {
                std::vector<int> depths;
                std::vector<std::string> keys, hrefs;
                depths.reserve(tocPts.size());
                keys.reserve(tocPts.size());
                hrefs.reserve(tocPts.size());
                for (const auto& np : tocPts) {
                    depths.push_back(np.order);
                    keys.push_back(toc_node_key(np.label, np.href));
                    hrefs.push_back(np.href);
                }
                const std::vector<int> parents = toctree::build_parents(depths);

                // B3：目标已在解析期归一化（href→spine/fragment），App 不再建映射。
                std::unordered_set<std::string> saved;
                if (const auto it = g_cfg.toc_state.find(toc_state_key(path));
                    it != g_cfg.toc_state.end())
                    saved.insert(it->second.begin(), it->second.end());

                if (tocPts.size() > toc_lazy_threshold()) {
                    // A3：大目录懒加载——只建根/已展开/当前章路径，其余首次展开补建。
                    std::vector<int> orig2node(tocPts.size(), -1);
                    g_tocLazy.spineFirst.assign(spine.size(), -1);
                    for (size_t i = 0; i < tocPts.size(); ++i) {
                        const auto& np = tocPts[i];
                        if (np.spine < 0) continue;   // 解析期未命中 spine，不入树
                        TocLazyNode n;
                        const int p = parents[i];
                        n.parent = (p >= 0) ? orig2node[static_cast<size_t>(p)] : -1;
                        n.spine = np.spine;
                        n.toc_index = static_cast<int>(i);
                        n.label = np.label;
                        n.key = keys[i];
                        n.href = hrefs[i];
                        const int ni = static_cast<int>(g_tocLazy.nodes.size());
                        orig2node[i] = ni;
                        if (n.parent >= 0)
                            g_tocLazy.nodes[static_cast<size_t>(n.parent)].children.push_back(ni);
                        else
                            g_tocLazy.roots.push_back(ni);
                        g_tocLazy.keyFirst.emplace(n.key, ni);
                        if (n.spine >= 0 &&
                            n.spine < static_cast<int>(g_tocLazy.spineFirst.size()) &&
                            g_tocLazy.spineFirst[static_cast<size_t>(n.spine)] < 0)
                            g_tocLazy.spineFirst[static_cast<size_t>(n.spine)] = ni;
                        g_tocLazy.nodes.push_back(std::move(n));
                        tocTreeBuilt = true;
                    }
                    if (tocTreeBuilt) {
                        obs::crumb("toc", "lazy nodes=" +
                            std::to_string(g_tocLazy.nodes.size()) + " roots=" +
                            std::to_string(g_tocLazy.roots.size()));
                        g_tocLazy.active = true;
                        g_tocLazy.building = true;
                        for (int ri : g_tocLazy.roots) toc_lazy_append(ri);
                        size_t restored = 0;
                        for (const auto& k : saved) {
                            if (restored++ >= kTocStateMaxKeys) break;
                            const auto kit = g_tocLazy.keyFirst.find(k);
                            if (kit != g_tocLazy.keyFirst.end())
                                toc_lazy_reveal(kit->second, true);
                        }
                        toc_lazy_ensure_spine(g_host.active->cur_spine);
                        g_tocLazy.building = false;
                    }
                } else {
                std::vector<wxTreeItemId> ids(tocPts.size());
                std::map<int, int> spine2toc;
                for (size_t i = 0; i < tocPts.size(); ++i) {
                    const auto& np = tocPts[i];
                    if (np.spine < 0) continue;   // 解析期未命中 spine，不入树
                    const int sid = np.spine;
                    wxTreeItemId parent = parents[i] < 0 ? root : ids[static_cast<size_t>(parents[i])];
                    if (!parent.IsOk()) parent = root;       // 父条目被跳过时兜底挂根
                    ids[i] = g_host.toc->AppendItem(parent,
                        wxString::FromUTF8(np.label.c_str()), -1, -1,
                        new TocItemData(sid, keys[i], hrefs[i], static_cast<int>(i)));
                    spine2toc.emplace(sid, static_cast<int>(i));
                    if (static_cast<int>(g_host.active->tocBySpine.size()) <= sid)
                        g_host.active->tocBySpine.resize(static_cast<size_t>(sid) + 1);
                    g_host.active->tocBySpine[static_cast<size_t>(sid)] = ids[i];
                    tocTreeBuilt = true;
                }
                // A2 增量：默认全折叠；有 [toc_state] 记忆则按 id 恢复；
                // 当前阅读章节路径强制展开，保证选中项可见。
                int currentIndex = -1;
                if (const auto cit = spine2toc.find(g_host.active->cur_spine);
                    cit != spine2toc.end()) currentIndex = cit->second;
                const std::vector<char> flags =
                    toctree::expansion_states(keys, saved, currentIndex, parents);
                for (size_t i = 0; i < ids.size(); ++i)
                    if (ids[i].IsOk() && flags[i]) g_host.toc->Expand(ids[i]);
                }
            }
        }
        if (!tocTreeBuilt) {
        for (size_t i = 0; i < spine.size(); ++i) {
            std::string label = b->get_chapter_name_by_id(static_cast<int>(i));
            if (label.empty()) label = "Chapter " + std::to_string(i + 1);
            wxTreeItemId item = g_host.toc->AppendItem(root, wxString::FromUTF8(label.c_str()),
                                   -1, -1, new TocItemData(static_cast<int>(i),
                                       toc_node_key(label, ""), spine[i].href));
            g_host.active->tocIds.push_back(item);
        }
        }
    }
    if (g_host.toc) tocMs = elapsed_ms(tToc);
    open_trace_mark_apply(job->gen, job->tSubmit);
    render_current_chapter();
    // batch17：立即冲刷挂起的重绘（gdk_window_process_updates）。wxGTK 下
    // Refresh 排队的 damage 若并入 GTK 首轮全量绘制周期，实测可能被裁剪
    // 丢弃，画布停留在未绘制状态；Update() 强制同步出图，三种开书入口
    // （argv/菜单/拖放）统一受益。
    if (g_host.canvas) g_host.canvas->Update();
    if (g_host.active->doc) open_trace_first_frame();
    // batch16 遗留-3：窗口标题随书名更新（沿父链找 wxFrame；argv/菜单/拖放
    // 三种入口统一在此生效）
    for (wxWindow* w = g_host.canvas; w; w = w->GetParent()) {
        if (auto* frame = dynamic_cast<wxFrame*>(w)) {
            frame->SetTitle(L"SimpleReader - " +
                wxString::FromUTF8(window_book_title(b.get(), path)));
            break;
        }
    }
    open_trace_stage(*job, "toc_build", tocMs);
    open_trace_stage(*job, "apply", elapsed_ms(tApply),
                     std::string("first_doc=") + (g_host.active->doc ? "1" : "0"));
    return;
    } catch (const std::exception&) {
        notify::Payload pe;
        pe.message = std::string("open book failed: ") + job->path;
        host::on_book_load_error(pe);
    } catch (...) {
        // 开书链路任何逃逸异常统一落 B5 错误页通道，不再冒泡到 wx 主循环弹
        // 模态异常框（旧版该模态框消息泵会重入开书/排版，叠加成栈溢出）。
        notify::Payload pe;
        pe.message = std::string("open book failed: ") + job->path;
        host::on_book_load_error(pe);
    }
}


} // namespace ui_portable
