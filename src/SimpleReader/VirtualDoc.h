#pragma once

#include <queue>
#include <atomic>
#include <mutex>
#include <vector>
#include <thread>
#include <condition_variable>

#include <litehtml.h>
#include <gumbo.h>


#include "Constants.h"
#include "Book.h"

// F2.2 全书后台搜索：worker 搜索进度通知（WPARAM=已搜章数，LPARAM=总章数）。
// B1：消息族为 Windows 投递层概念，Guard 在 _WIN32；中性事件见 notify::Event。
#ifdef _WIN32
constexpr UINT WM_SEARCH_UPDATE = WM_APP + 8;
#endif

// 单条搜索命中：结果列表展示 + 点击跳转锚点注入所需信息
struct SearchHit {
    int          spine_id = -1;
    std::wstring chapter;        // 章名（get_chapter_name_by_id，空则 href）
    std::wstring match;          // 命中文本（正则模式 = 实际匹配串）
    std::wstring context;        // 命中上下文摘要（块边界折行，展示用）
    size_t       ctx_hit_off = 0;   // 命中在 context 内的偏移（浮窗命中词高亮）
    size_t       ctx_hit_len = 0;   // 命中长度
    int          node_index = -1;   // 锚点注入：body 内第 N 个文本节点（gumbo 序）
    int          node_offset = 0;   // 命中在该文本节点内的字符偏移
    std::wstring node_probe;     // 该文本节点前缀校验串（注入前防漂移核对）
};

class BusyGuard {
public:
    explicit BusyGuard(std::atomic<bool>& flag, std::condition_variable* finished = nullptr)
        : m_flag(flag), m_finished(finished) {
        m_flag.store(true, std::memory_order_release);
    }
    ~BusyGuard() {
        m_flag.store(false, std::memory_order_release);
        if (m_finished) m_finished->notify_all();
        m_flag.notify_all();   // 唤醒 clear() 里的 atomic::wait（不占 CPU、不持锁）
    }
    BusyGuard(const BusyGuard&) = delete;
    BusyGuard& operator=(const BusyGuard&) = delete;
private:
    std::atomic<bool>& m_flag;
    std::condition_variable* m_finished;
};


class VirtualDoc {
public:
    VirtualDoc();
    ~VirtualDoc();
    // S-1 阶段 2：实例归属标记（TabManager 分配，0=未标记单例）。
    // B1：归属标记进入中性回调载荷 ownerTag（旧路径：WM_EPUB_CACHE_UPDATED WPARAM 高 16 位），
    // UI 侧据此过滤非激活实例的后台装配消息。
    int m_ownerTag = 0;
    // S-1 阶段 2：book 可由调用方显式传入（实例隔离）；默认 nullptr 时回退到全局 g_book。
    void load_book(std::shared_ptr<Book> book = nullptr);
    void OnTreeSelChanged(std::string href, std::string anchor = "");
    // 页面族导航（DjVu/CBZ）：跳到指定页起点；当前页序号
    bool jump_to_page(int spine_id);
    int  current_page();
    void update_doc(int client_h);
    void load_html(std::string& href);
    void clear();
    ScrollPosition get_scroll_position();
    void set_scroll_position(ScrollPosition sp);
    std::vector<HtmlBlock> m_blocks;
    float get_height_by_id(int spine_id);
    void reload();
    // D4：跳转历史回退（Alt+Left）——目录/链接跳转前压栈当前位置
    void nav_back();
    bool exists(int spine_id);
    // UI 线程取分章文档快照（锁保护下浅拷贝 shared_ptr，开销可忽略）
    void snapshot_docs(std::vector<litehtml::document::ptr>& outDocs, std::vector<float>& outHeights);
    // P1 分页：页表访问（锁保护）
    int  page_count();
    int  paged_current_page();
    bool goto_page(int n);   // 跳到第 n 页（0 基），页首边界处触发相邻章加载
    //void draw(int x, int y, int w, int h, float offsetY);
    litehtml::document::ptr m_doc;
    // 分章渲染（P0）：每章独立 litehtml 文档，与 m_blocks 一一对应；m_doc 主阅读路径不再使用（保留兼容）
    std::vector<litehtml::document::ptr> m_doc_cache;
    std::vector<float>                   m_doc_cache_h;
    // P1 分页：每章章内页起点（与 m_doc_cache 对齐）+ 全局页表
    std::vector<std::vector<float>> m_chapter_page_tops;
    std::vector<int>                m_page_ch;
    std::vector<float>              m_page_top;
    void rebuild_page_table();
    // F6 FXL：固定版式书当前章 viewport meta 尺寸（doc 单位，0=未就绪/非 FXL）。
    // UI 侧 UpdateCache / SimpleContainer::resize 据此计算 min(w/vw,h/vh) 整页适配 zoom。
    bool fxl_viewport(float& vw, float& vh) const
    {
        vw = m_fxlVW.load(std::memory_order_relaxed);
        vh = m_fxlVH.load(std::memory_order_relaxed);
        return vw > 1.0f && vh > 1.0f;
    }
    // V-1：原 m_isReloading/m_isAnchor 原子标志已删除——重排/锚点意图改为
    // 随 WM_EPUB_CACHE_UPDATED 的 WPARAM 标志位传递（per-task，无跨消息误消费）
    float m_percent = 0.0;
    float  m_height = 0.0f;
    std::string m_anchor_id = "";
    std::atomic<bool>        m_workerBusy{ false }; // 是否正在干活

    // ---------- F2.2 全书后台搜索 ----------
    // UI 入口：入队搜索意图（worker 空闲即执行；同键重复请求直接回放缓存结果）
    void request_search(const std::wstring& query, bool isRegex, bool caseSensitive);
    // 取消进行中的搜索（新搜索/关书/收起查找条时调用）
    void cancel_search();
    // 点击结果跳转：登记锚点注入意图并复用 F_ANCHOR 精确定位链（同章触发重载）
    void jump_to_search_hit(const SearchHit& hit);
    // 搜索状态/结果快照（UI 线程取用；结果为空快照时 error 非空表示回退提示）
    struct SearchProgress {
        int done = 0, total = 0, hits = 0;
        bool running = false, truncated = false;
        std::wstring error;      // 非空 = 正则编译失败回退提示
    };
    SearchProgress search_progress() const;
    std::vector<SearchHit> search_results_snapshot() const;
    // 分页模式吸附标志消费（on_cache_updated 锚点定位后吸附命中所在页页首）
    bool consume_search_page_snap();
private:
    HtmlBlock get_html_block(const std::string& html, int spine_id);
    void merge_block(HtmlBlock& dst, HtmlBlock& src, bool isAddToBottom = true);
    int get_id_by_href(std::string& href);
    std::string get_href_by_id(int spine_id);
    std::string get_head(const std::string& html);
    std::vector<BodyBlock> get_body_blocks(const std::string& html, int spine_id = 0, size_t max_chunk_bytes = 4 * 1024);
    void serialize_node(const GumboNode* node, std::ostream& out);
    bool gumbo_tag_is_void(GumboTag tag);
    void serialize_element(const GumboElement& el, std::ostream& out);




    bool insert_next_chapter();

    void workerLoop();

    // M4：请求式切章——UI 线程只入队立即返回；清空旧章+加载新章由 worker 完成
    // isReload=true：加载完成后按 m_percent 恢复滚动位置（原 reload 语义）
    void request_switch(int spine_id, bool isReload);
    // 清空块/文档缓存/页表（调用方保证 worker 空闲或自身即 worker 线程）
    void reset_chapters();

    // ---------- B6 章节缓存窗口化 ----------
    // 以视口所在章为中心，仅保留 ±B6_WINDOW 章的渲染文档与 HTML 源；槽位数量、
    // spine_id、章高、章内页起点全部保留——偏移/页表数学不受影响，长读内存有界。
    static constexpr int B6_WINDOW = 3;        // 保留半径（含视口章）
    static constexpr int B6_FILL_RADIUS = 2;   // 滚动时邻域回填半径（小于窗口，留异步余量）
    void trim_cache_window();                  // worker 专用：任务完成点裁剪窗口
    bool fill_evicted(int spine_id);           // worker 专用：槽位原地重解析被淘汰的章
    void ensure_window_docs();                 // UI 线程（update_doc）：邻域空槽入队回填

    // worker 专用（F6）：章 head 解析 viewport meta 后写入
    std::atomic<float> m_fxlVW{ 0.0f };
    std::atomic<float> m_fxlVH{ 0.0f };


    float get_height();
    bool insert_chapter(int spine_id, bool isPushBack = true);
    //bool insert_chapter(int spine_id);
    bool insert_prev_chapter();


    bool load_by_id(int spine_id, bool isPushBack);

    std::vector<OCFRef> m_spine;
    std::shared_ptr<Book> m_book;
    std::shared_ptr<SimpleContainer> m_container;


    // 放在 VirtualDoc 内，仅这 5 个
    std::thread              m_worker;          // 后台线程
    // D4：导航历史（href + 全局偏移），上限 50
    std::vector<std::pair<std::string, float>> m_navHistory;
    std::mutex               m_taskMtx;         // 任务队列锁
    std::condition_variable  m_taskCv;          // 任务通知
    struct Task {
        int  chapterId;
        bool insertAtFront;        // true=prev, false=next
        bool is_prefetch{ false };// 空闲预取任务，可被用户操作顶替
        bool is_switch{ false };  // M4：用户切章（worker 内先清空旧章再加载，UI 不阻塞）
        bool is_reload{ false };  // M4：重排（完成后按 m_percent 恢复滚动位置）
        bool has_anchor{ false }; // M4：切章完成后需按 m_anchor_id 定位（随 CACHE_UPDATED 的 F_ANCHOR 传递）
        bool is_fill{ false };    // B6：窗口回填——槽位原地重解析被淘汰的章
    };
    std::queue<Task>         m_taskQueue;       // 待处理任务
    std::vector<int>         m_fillQueued;      // B6：已入队未开工的回填章（m_taskMtx 保护，防重复入队）

    std::condition_variable m_cvFinish;
    std::atomic<bool> m_cancelFlag{ false };
    std::atomic<bool> m_stopping{ false };
    // M4：已排队但尚未开工的切章目标；-1 = 无。-用于 reload 判断是否会顶替用户切换意图
    std::atomic<int>  m_pendingSwitch{ -1 };

    // ---------- F2.2 全书后台搜索（worker 空闲槽位，不入章任务队列） ----------
    // 搜索不作为 Task 入队：request_switch 会整队顶替（swap），入队的搜索会被
    // 吞掉且会让 insert_next/prev 的"已有用户任务"守卫误判。改为独立待办槽位：
    // worker 在任务队列空且 m_searchPending 置位时执行，逐章间让位给章任务。
    struct SearchReq { std::wstring query; bool isRegex = false; bool caseSensitive = false; };
    void run_search();
    mutable std::mutex      m_searchReqMtx;        // 保护请求参数 + 缓存键
    SearchReq               m_searchReq;
    std::wstring            m_searchCacheKey;      // 上次完成搜索的键（query+开关+书）
    bool                    m_searchCacheValid = false;
    mutable std::mutex      m_searchResMtx;        // 保护结果列表
    std::vector<SearchHit>  m_searchResults;
    std::atomic<bool>  m_searchPending{ false };   // 有待执行/待续扫的搜索
    std::atomic<bool>  m_searchRunning{ false };
    std::atomic<bool>  m_searchCancel{ false };    // 新搜索/关书置位，逐章间检查
    std::atomic<int>   m_searchDone{ 0 };
    std::atomic<int>   m_searchTotal{ 0 };
    std::atomic<int>   m_searchHits{ 0 };
    std::atomic<bool>  m_searchTruncated{ false }; // 达结果上限截断
    std::wstring       m_searchError;              // 正则回退提示（run_search 独占写）
    // 锚点注入意图（jump_to_search_hit 写，worker 装配命中章 html 时消费）
    std::atomic<int>   m_jumpSpine{ -1 };
    std::atomic<int>   m_jumpNode{ -1 };
    std::atomic<int>   m_jumpOff{ 0 };
    std::mutex         m_jumpProbeMtx;
    std::wstring       m_jumpProbe;
    // 分页模式吸附标志（on_cache_updated 锚点定位后消费，吸附到命中所在页页首）
    std::atomic<bool>  m_searchPageSnap{ false };
    // worker 专用：抽取章正文纯文本 + 文本节点表（供命中定位/锚点注入）
    struct SrchNode { size_t woff = 0; size_t wlen = 0; std::wstring probe; };
    void search_extract_text(const std::string& html, std::wstring& text,
                             std::vector<SrchNode>& nodes) const;
    // worker 专用：装配命中章 html 时在命中文本节点处注入零宽锚点
    // <span id="srh">&#8203;</span>（F_ANCHOR 链 doc_of_id 精确定位的前提）；
    // 节点表漂移（PreprocessHTML/JS 改结构）时放弃注入回退章首
    std::string search_inject_anchor(std::string html, int spine_id);
};

