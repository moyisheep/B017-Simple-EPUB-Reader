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
    void load_book();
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
    // V-1：原 m_isReloading/m_isAnchor 原子标志已删除——重排/锚点意图改为
    // 随 WM_EPUB_CACHE_UPDATED 的 WPARAM 标志位传递（per-task，无跨消息误消费）
    float m_percent = 0.0;
    float  m_height = 0.0f;
    std::string m_anchor_id = "";
    std::atomic<bool>        m_workerBusy{ false }; // 是否正在干活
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
    };
    std::queue<Task>         m_taskQueue;       // 待处理任务

    std::condition_variable m_cvFinish;
    std::atomic<bool> m_cancelFlag{ false };
    std::atomic<bool> m_stopping{ false };
    // M4：已排队但尚未开工的切章目标；-1 = 无。-用于 reload 判断是否会顶替用户切换意图
    std::atomic<int>  m_pendingSwitch{ -1 };
};

