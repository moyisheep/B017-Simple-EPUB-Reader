#include "Lang.h"
#include "VirtualDoc.h"

#include <string>
#include <chrono>
#include <cstdio>
#include <share.h>
#include <regex>
#include <functional>
#include <cwctype>
#include <algorithm>
#include <cmath>

#include "SimpleContainer.h"
#include "ToolsWin.h"      // E2：SetStatus/LogToFile/PreprocessHTML 平台件
#include "TocPanel.h"
#include "ScrollBar.h"
#include "Platform.h"      // B4：worker → UI 投递走中性 plat::post_to_ui
#ifdef SIMPLEADER_HAS_JS
#include "JsChapter.h"
#endif

// VirtualDoc 状态锁（审计 B-01）：保护 m_blocks 与 m_height 的跨线程读写。
// VirtualDoc 全进程单例（g_vd），故用全局锁覆盖；锁内只做容器遍历与标量读写，
// 禁止在持锁区间做渲染、IO 或耗时释放（clear() 的块析构先换出到锁外完成）。
// ViewWindow.cpp 经 extern 声明复用本锁保护对 g_vd->m_height 的直读。
std::mutex g_vdStateMtx;

// batch10：VD_DEBUG 日志通道。此环境的 GUI 子进程 CWD 可能为空，freopen("stderr.txt")
// 静默失败会丢掉全部诊断输出；这里改为 exe 目录绝对路径落盘，VD_DEBUG=1 时生效。
static FILE* vd_dbg_file()
{
    static FILE* f = nullptr;
    static bool init = false;
    if (!init) {
        init = true;
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe);
        const size_t slash = dir.find_last_of(L"/\\");
        if (slash != std::wstring::npos) dir = dir.substr(0, slash + 1);
        _wfopen_s(&f, (dir + L"vd_bat10.log").c_str(), L"w");
    }
    return f;
}
static bool vd_dbg_on()
{
    static const bool on = [] {
        char b[8] = {};
        return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
    }();
    return on;
}
#define VDLOG(...) do { if (vd_dbg_on()) { FILE* f_ = vd_dbg_file(); if (f_) { fprintf(f_, __VA_ARGS__); fflush(f_); } } } while (0)

// ---------- 点击目录跳转 ----------
void VirtualDoc::OnTreeSelChanged(std::string href, std::string anchor)
{
    if (href.empty()) return;

    // D4：跳转前压栈当前位置（目录/链接跳转的回退点；回退本身不再压栈）
    {
        const float curY = g_offsetY.load(std::memory_order_relaxed);
        if (m_navHistory.empty() || m_navHistory.back().first != href) {
            m_navHistory.emplace_back(href, curY);
            if (m_navHistory.size() > 50) m_navHistory.erase(m_navHistory.begin());
        }
    }

    // 清除高亮选区
    m_container->clear_selection();

    /* 1. 分离文件路径与锚点 */

    size_t pos = href.find('#');
    std::string file_path = (pos == std::string::npos) ? href : href.substr(0, pos);
    int spine_id = get_id_by_href(file_path);
    m_anchor_id = (pos == std::string::npos) ? "" :
        href.substr(pos + 1);

    // 纯锚点格式（DjVu/TXT）：spine 项本身以 '#' 开头，整体匹配
    if (spine_id < 0 && pos == 0) {
        spine_id = get_id_by_href(href);
        if (spine_id >= 0) m_anchor_id.clear();
    }

    // DjVu 页面目录：href 本身即 spine 项（"#page=N"），按页码解析
    if (spine_id < 0 && pos == 0 &&
        href.compare(0, 6, "#page=") == 0) {
        const std::string num = href.substr(6);
        if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos) {
            spine_id = std::atoi(num.c_str()) - 1;
            if (spine_id < 0 || spine_id >= (int)m_spine.size()) spine_id = -1;
        }
        if (anchor.empty()) m_anchor_id.clear();
    }
    // 搜索等调用方可显式指定锚点（如文字层 span 的 id），跳转后滚动定位
    if (!anchor.empty()) m_anchor_id = anchor;
    if (spine_id < 0) return;

    if (spine_id != get_scroll_position().spine_id)
    {
        // M4：请求式切章——UI 线程只投递任务立即返回，clear+load 由 worker 完成
        // （原实现同步 clear() 会等 worker 空闲，大章渲染时目录点击卡死数秒）
        request_switch(spine_id, false);
    }
    else
    {
        if (!m_anchor_id.empty())
        {
            std::wstring cssSel = a2w(m_anchor_id);   // 转成宽字符
            // WM_APP + 3 约定为“跳转到锚点选择器”；B4：投递经 plat::post_to_ui。
            plat::post_to_ui(g_hView, WM_EPUB_ANCHOR,
                reinterpret_cast<std::uintptr_t>(_wcsdup(cssSel.c_str())), 0);
        }
    }



    /* 3. 跳转到锚点 */

        //InvalidateRect(g_hView, nullptr, true);
        //UpdateWindow(g_hWnd);
}




// 页面族导航：跳到指定 spine 块的起始位置；成功返回 true
bool VirtualDoc::jump_to_page(int spine_id)
{
    std::lock_guard<std::mutex> lk(g_vdStateMtx);
    float top = 0.0f;
    for (const auto& b : m_blocks)
    {
        if (b.spine_id == spine_id)
        {
            float desired = std::clamp(top, 0.0f, std::max(0.0f, m_height - 1.0f));
            g_offsetY.store(desired, std::memory_order_relaxed);
            return true;
        }
        top += b.height;
    }
    return false;
}

// 当前滚动位置所在页（spine 块序号）
int VirtualDoc::current_page()
{
    const float y = g_offsetY.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(g_vdStateMtx);
    float acc = 0.0f;
    for (const auto& b : m_blocks)
    {
        if (y < acc + b.height) return b.spine_id;
        acc += b.height;
    }
    return m_blocks.empty() ? -1 : m_blocks.back().spine_id;
}

VirtualDoc::VirtualDoc()
{
    m_worker = std::thread(&VirtualDoc::workerLoop, this);
}

VirtualDoc::~VirtualDoc()
{
    // The worker owns no independent lifetime: stop it before destroying this.
    m_stopping.store(true, std::memory_order_release);
    // F2.2：终止在跑的搜索（run_search 逐章间检查 m_stopping/m_searchCancel）
    m_searchCancel.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_taskMtx);
        while (!m_taskQueue.empty()) m_taskQueue.pop();
    }
    m_taskCv.notify_all();
    if (m_worker.joinable()) {
        // QA P1-2：等待不能持有 m_taskMtx——worker 结束前需要拿它写 doc_cache/
        // 入队预取，持锁等待会让 busy 永不回落（挂死）。改为锁外有界自旋。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool done = !m_workerBusy.load(std::memory_order_acquire);
        while (!done && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
            done = !m_workerBusy.load(std::memory_order_acquire);
        }
        if (done) m_worker.join();
        else
        {
            // 超时分离：worker 可能仍在访问成员，此后不得再触碰任何状态
            //（含 clear()），残留由进程退出回收。
            m_worker.detach();
            return;
        }
    }
    clear();
}



void VirtualDoc::load_book(std::shared_ptr<Book> book)
{
    m_book = book ? book : g_book;
    m_container = g_cMain;
    if (!m_book) return;
    m_spine = m_book->get_spine();

    auto font_path = m_container->get_font_path();
    for (auto& path : font_path)
    {
        bool result = m_container->AddPrivateFont(a2w(path).c_str());
        std::string txt = std::string(result ? "[成功]" : "[失败]") + " 加载字体：" + path + "\n";
        OutputDebugStringA(txt.c_str());
    }
    m_container->BuildFontCollection();

}


// ---------- 分页 ----------
std::string VirtualDoc::get_href_by_id(int id)
{

    if (id < m_spine.size() && id >= 0)
    {
        return m_spine[id].href;
    }
    return "";
}

int VirtualDoc::get_id_by_href(std::string& href)
{
    for (int i = 0; i < m_spine.size(); i++)
    {
        if (m_spine[i].href == href) {
            return i;
        }
    }
    return -1;
}

void VirtualDoc::merge_block(HtmlBlock& dst, HtmlBlock& src, bool isAddToBottom)
{

    dst.head = src.head;
    // 2. 把新的 body_blocks 追加到尾部
    if (isAddToBottom)
    {

        dst.body_blocks.insert(
            dst.body_blocks.end(),
            src.body_blocks.begin(),
            src.body_blocks.end());

    }
    // 追加到顶部
    else
    {
        dst.body_blocks.insert(
            dst.body_blocks.begin(),
            src.body_blocks.begin(),
            src.body_blocks.end());
    }
}


HtmlBlock VirtualDoc::get_html_block(const std::string& html, int spine_id)
{
    HtmlBlock block;
    block.spine_id = spine_id;
    block.head = get_head(html);
    block.body_blocks = get_body_blocks(html, spine_id);



    BodyBlock bi;
    bi.spine_id = spine_id;
    bi.height = 0;
    bi.html = "<div style = \"height:" + std::to_string(g_cfg.split_space_height) + "px; \"></div>";
    if (!block.body_blocks.empty())
    {
        bi.block_id = block.body_blocks.back().block_id + 1;
    }

    block.body_blocks.push_back(std::move(bi));



    return block;
}


// ---------- 工具：节点序列化 ----------
bool VirtualDoc::gumbo_tag_is_void(GumboTag tag)
{
    switch (tag)
    {
    case GUMBO_TAG_AREA:
    case GUMBO_TAG_BASE:
    case GUMBO_TAG_BR:
    case GUMBO_TAG_COL:
    case GUMBO_TAG_EMBED:
    case GUMBO_TAG_HR:
    case GUMBO_TAG_IMG:
    case GUMBO_TAG_INPUT:
    case GUMBO_TAG_LINK:
    case GUMBO_TAG_META:
    case GUMBO_TAG_PARAM:
    case GUMBO_TAG_SOURCE:
    case GUMBO_TAG_TRACK:
    case GUMBO_TAG_WBR:
        return true;
    default:
        return false;
    }
}

void VirtualDoc::serialize_element(const GumboElement& el, std::ostream& out) {
    out << '<' << gumbo_normalized_tagname(el.tag);
    for (unsigned int i = 0; i < el.attributes.length; ++i) {
        auto* attr = static_cast<GumboAttribute*>(el.attributes.data[i]);
        out << ' ' << attr->name << "=\"" << attr->value << '"';
    }
    if (el.children.length == 0 && gumbo_tag_is_void(el.tag)) {
        out << " />";
        return;
    }
    out << '>';
    for (unsigned int i = 0; i < el.children.length; ++i)
        serialize_node(static_cast<GumboNode*>(el.children.data[i]), out);
    out << "</" << gumbo_normalized_tagname(el.tag) << '>';
}

void VirtualDoc::serialize_node(const GumboNode* node, std::ostream& out) {
    if (!node) return;
    switch (node->type) {
    case GUMBO_NODE_TEXT:
    case GUMBO_NODE_CDATA:
        out << node->v.text.text;
        break;
    case GUMBO_NODE_WHITESPACE:
        out << node->v.text.text;
        break;
    case GUMBO_NODE_ELEMENT:
        serialize_element(node->v.element, out);
        break;
    default: break;
    }
}

// ---------- 1. 提取 <head> ----------
std::string VirtualDoc::get_head(const std::string& html) {
    GumboOutput* out = gumbo_parse(html.c_str());
    std::string result;
    if (out->root->type == GUMBO_NODE_ELEMENT) {
        for (unsigned int i = 0; i < out->root->v.element.children.length; ++i) {
            auto* node = static_cast<GumboNode*>(out->root->v.element.children.data[i]);
            if (node->type == GUMBO_NODE_ELEMENT &&
                node->v.element.tag == GUMBO_TAG_HEAD) {
                std::ostringstream oss;
                serialize_element(node->v.element, oss);
                result = oss.str();
                break;
            }
        }
    }
    gumbo_destroy_output(&kGumboDefaultOptions, out);
    return result;
}

std::vector<BodyBlock>
VirtualDoc::get_body_blocks(const std::string& html,
    int spine_id,
    size_t max_chunk_bytes)
{
    // 1. 用 string_view 避免拷贝
    std::string_view sv(html);

    // 2. 找到 <body ...> 和 </body>（大小写无关；无 <body 的片段回退整段内容，
    //    修复 testdata/test.html 这类无 body 片段全白的缺陷）
    auto findIcaseSv = [](std::string_view hay, size_t from, std::string_view needle) -> size_t {
        if (needle.empty() || hay.size() < needle.size()) return std::string_view::npos;
        for (size_t i = from; i + needle.size() <= hay.size(); ++i) {
            size_t j = 0;
            while (j < needle.size() &&
                std::tolower(static_cast<unsigned char>(hay[i + j])) ==
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                ++j;
            }
            if (j == needle.size()) return i;
        }
        return std::string_view::npos;
    };

    const std::string_view body_tag = "<body";
    const std::string_view body_end = "</body>";

    size_t body_open = findIcaseSv(sv, 0, body_tag);
    if (body_open == std::string_view::npos) {
        // 无 <body>：把整段内容当作正文块（片段 HTML 直接可渲染）
        if (sv.empty()) return {};
        return { BodyBlock{0, 0, std::string(sv)} };
    }

    body_open = sv.find('>', body_open);          // 跳过属性
    if (body_open == std::string_view::npos) return {};
    ++body_open;                                  // 指向 '>' 之后

    size_t body_close = findIcaseSv(sv, body_open, body_end);
    if (body_close == std::string_view::npos) {
        // 有 <body 无 </body>：取 <body> 之后全部
        if (body_open >= sv.size()) return {};
        return { BodyBlock{0, 0, std::string(sv.substr(body_open))} };
    }

    // 3. 直接取子串（零拷贝）
    std::string_view body_content = sv.substr(body_open, body_close - body_open);

    // 4. 构造唯一块
    return { BodyBlock{0, 0, std::string(body_content)} };
}
// ---------- 2. 切 <body> ----------
//std::vector<BodyBlock> VirtualDoc::get_body_blocks(const std::string& html,
//    int spine_id,
//    size_t max_chunk_bytes) {
//    std::vector<BodyBlock> blocks;
//    GumboOutput* out = gumbo_parse(html.c_str());
//    GumboNode* body = nullptr;
//
//    // 找到 body
//    if (out->root->type == GUMBO_NODE_ELEMENT) {
//        for (unsigned int i = 0; i < out->root->v.element.children.length; ++i) {
//            auto* node = static_cast<GumboNode*>(out->root->v.element.children.data[i]);
//            if (node->type == GUMBO_NODE_ELEMENT &&
//                node->v.element.tag == GUMBO_TAG_BODY) {
//                body = node;
//                break;
//            }
//        }
//    }
//    if (!body) { gumbo_destroy_output(&kGumboDefaultOptions, out); return blocks; }
//
//    // 收集 body 的直接子节点
//    std::vector<const GumboNode*> nodes;
//    auto& children = body->v.element.children;
//    for (unsigned int i = 0; i < children.length; ++i)
//        nodes.emplace_back(static_cast<GumboNode*>(children.data[i]));
//
//    // 分块
//    std::ostringstream current;
//    size_t current_bytes = 0;
//    int block_id = 0;
//
//    auto flush = [&]() {
//        if (current.str().empty()) return;
//        BodyBlock bb;
//        bb.spine_id = spine_id;
//        bb.block_id = block_id++;
//        bb.html = current.str();
//        blocks.emplace_back(std::move(bb));
//        current.str("");
//        current.clear();
//        current_bytes = 0;
//        };
//
//    for (const GumboNode* n : nodes) {
//        std::ostringstream tmp;
//        serialize_node(n, tmp);
//        std::string frag = tmp.str();
//        if (current_bytes + frag.size() > max_chunk_bytes && !current.str().empty())
//            flush();
//        current << frag;
//        current_bytes += frag.size();
//    }
//    flush(); // 最后一块
//    gumbo_destroy_output(&kGumboDefaultOptions, out);
//    return blocks;
//}

void VirtualDoc::load_html(std::string& href)
{

    auto id = get_id_by_href(href);
    if (id < 0)
    {
        OutputDebugStringA(href.c_str());
        OutputDebugStringA(" 未找到\n");
        return;
    }

    insert_chapter(id);


}

float VirtualDoc::get_height_by_id(int spine_id)
{
    std::lock_guard<std::mutex> lk(g_vdStateMtx);
    for (const auto& b : m_blocks)
    {
        if (b.spine_id == spine_id)
        {
            return b.height;
        }
    }
    return 0;
}
// D4：回退到上一次跳转前的位置
void VirtualDoc::nav_back()
{
    if (m_navHistory.empty()) return;
    auto nav = std::move(m_navHistory.back());
    m_navHistory.pop_back();
    g_offsetY.store(nav.second, std::memory_order_relaxed);
    OnTreeSelChanged(nav.first);
}

void VirtualDoc::reload()
{
    if (g_cMain) { g_cMain->clear_selection(); }
    bool blocks_empty;
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        blocks_empty = m_blocks.empty();
    }
    if (blocks_empty)
    {
        // 初始加载进行中（块尚未生成）：不重复入队，加载完成即会渲染
        if (m_workerBusy.load(std::memory_order_relaxed)) return;
        request_switch(0, false);   // 首章尚未入块：同样走请求式切换
        return;
    }

    // 1. 记录当前滚动百分比（排版变更后按比例回到原位置）
    ScrollPosition old = get_scroll_position();
    if (old.height > 0.0f)          // 旧文档高度
        m_percent = double(old.offset) / old.height;

    // 2. 重排意图入队：worker 内清空并重新加载当前章；is_reload 标志随
    //    WM_EPUB_CACHE_UPDATED 的 WPARAM（EPUB_CACHE_F_RELOAD）传给 UI 消费，
    //    避免被预取任务误消费。
    //    若已有切章任务在排队，则不再顶替它——该章尚未渲染，会直接读取最新的 g_globalCSS。
    if (m_pendingSwitch.load(std::memory_order_acquire) >= 0) return;
    request_switch(old.spine_id, true);
}

// M4：请求式切章。UI 线程只投递任务，不等待 worker；队列里只保留最新的用户意图
// （预取任务被顶替，旧的切换/重排任务被替换为目标章）。
void VirtualDoc::request_switch(int spine_id, bool isReload)
{
    if (spine_id < 0 || spine_id >= static_cast<int>(m_spine.size())) return;

    Task task;
    task.chapterId = spine_id;
    task.insertAtFront = false;
    task.is_prefetch = false;
    task.is_switch = true;
    task.is_reload = isReload;
    task.has_anchor = !isReload && !m_anchor_id.empty();

    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        std::queue<Task> empty;
        std::swap(m_taskQueue, empty);   // 顶替预取任务；旧切换任务按最新目标替换
        m_taskQueue.push(task);
        // QA P1-1：pending 置位必须在同一临界区内——否则 worker 可能在
        // store 前取走任务并把 pending 清成 -1，此后 reload() 因 pending>=0
        // 恒被吞（陈旧值竞态）。锁内 push+store 使 worker 不可能插队。
        if (!isReload) m_pendingSwitch.store(spine_id, std::memory_order_release);
        else           m_pendingSwitch.store(-1, std::memory_order_release);
    }
    m_taskCv.notify_one();
}

// 清空章节数据。UI 线程仅在 clear() 等到 worker 空闲后调用；
// worker 内由切换任务自行调用（此时不存在并发写 m_blocks 的另一方）。
void VirtualDoc::reset_chapters()
{
    std::vector<HtmlBlock> dead_blocks;   // 块析构在锁外完成，持锁只含 swap
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        dead_blocks.swap(m_blocks);
        m_height = 0.0f;
    }
    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        m_doc_cache.clear();
        m_doc_cache_h.clear();
        m_chapter_page_tops.clear();
        m_page_ch.clear();
        m_page_top.clear();
    }
    m_pendingSwitch.store(-1, std::memory_order_release);
    g_offsetY.store(0.0f, std::memory_order_relaxed);
}

// ================= B6 章节缓存窗口化 =================
// 设计（docs/analysis/01-render-perf.md §7）：m_doc_cache/m_blocks 仅保留当前章
// ±N，其余只留 (spine_id, height) 元数据。约束：槽位一一对应关系不可破坏
// （get_scroll_position/jump_to_page/页表前缀全依赖槽位高度），故淘汰=原地清空
// 内容、回填=原地重解析，槽位数量与高度记账恒定。回滚 = 不调用 trim 即可。

// 前置声明：定义在本文件后部匿名命名空间（P1 分页节），回填时按章重建章内页起点
namespace { std::vector<float> p1_break_chapter_pages(litehtml::document* doc, float page_h); }

namespace {
    // F6 FXL：从章 head 提取 <meta name="viewport" content="width=W, height=H">
    //（属性顺序不敏感；宽高任一缺失视为无效）
    bool fxl_parse_viewport(const std::string& head_html, float& vw, float& vh)
    {
        static const std::regex reTag(R"(<meta\b[^>]*viewport[^>]*>)",
            std::regex::icase | std::regex::optimize);
        std::smatch m;
        if (!std::regex_search(head_html, m, reTag)) return false;
        const std::string tag = m.str();
        static const std::regex reDim(R"((width|height)\s*=\s*([\d.]+))",
            std::regex::icase | std::regex::optimize);
        float w = 0.0f, h = 0.0f;
        for (auto it = std::sregex_iterator(tag.begin(), tag.end(), reDim);
            it != std::sregex_iterator(); ++it) {
            const std::string& key = (*it)[1].str();
            const bool isW = key.size() == 5 &&   // "width"（size 全等即排除 height，无需大小写转换库）
                std::tolower((unsigned char)key[0]) == 'w';
            const float v = (float)atof((*it)[2].str().c_str());
            if (isW) w = v; else h = v;
        }
        if (w <= 1.0f || h <= 1.0f) return false;
        vw = w; vh = h;
        return true;
    }
}

// worker 专用：以视口所在章为中心裁剪窗口。doc 与 HTML 源淘汰，高度/页起点保留
//（页表只依赖高度，无需重建）；容器侧 m_docs 为 shared_ptr 副本，本任务完成点的
// WM_EPUB_CACHE_UPDATED adopt 后自然释放。
void VirtualDoc::trim_cache_window()
{
    const ScrollPosition pos = get_scroll_position();
    int center = -1;
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        for (size_t i = 0; i < m_blocks.size(); ++i)
            if (m_blocks[i].spine_id == pos.spine_id) { center = (int)i; break; }
    }
    if (center < 0) return;

    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        for (int i = 0; i < (int)m_doc_cache.size(); ++i)
            if (std::abs(i - center) > B6_WINDOW && m_doc_cache[i])
                m_doc_cache[i].reset();
    }
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        for (int i = 0; i < (int)m_blocks.size(); ++i) {
            if (std::abs(i - center) <= B6_WINDOW) continue;
            auto& b = m_blocks[i];
            if (b.head.empty() && b.body_blocks.empty()) continue;
            std::string().swap(b.head);
            b.body_blocks.clear();
            b.body_blocks.shrink_to_fit();
        }
    }
}

// worker 专用：回填被淘汰的章——槽位原地替换（不增删槽、不动其余槽高度）。
// 排版确定性（同 CSS/缩放 → 同高度）前提下 delta≈0；若漂移，更新 m_height/页表，
// 且当回填章位于视口之前时 g_offsetY 需随 delta 平移——经 WM_EPUB_CACHE_UPDATED
// 的 delta 通道交 RenderHost 消费（与前置插入章同源，worker 不直接改 offsetY）。
bool VirtualDoc::fill_evicted(int spine_id)
{
    if (!m_book || !m_container) return false;

    // 取回填意图（防重复入队记账）+ 幂等检查
    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        m_fillQueued.erase(std::remove(m_fillQueued.begin(), m_fillQueued.end(), spine_id),
            m_fillQueued.end());
    }
    int slot = -1;
    float old_h = 0.0f;
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        for (size_t i = 0; i < m_blocks.size(); ++i)
            if (m_blocks[i].spine_id == spine_id) { slot = (int)i; old_h = m_blocks[i].height; break; }
    }
    if (slot < 0) return false;   // 槽不存在：非常规淘汰场景，忽略
    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        if (slot < (int)m_doc_cache.size() && m_doc_cache[slot]) return true;   // 已回填，幂等跳过
    }

    std::string href = get_href_by_id(spine_id);
    if (href.empty()) return false;
    std::string html = m_book->get_string(href);
    if (html.empty()) return false;
    try { PreprocessHTML(html); } catch (...) { return false; }
    auto block = get_html_block(html, spine_id);

    // F6 FXL：与 worker 主路径同口径——viewport meta 刷新 + 定渲染宽度
    {
        float fxl_w = 0.0f, fxl_h = 0.0f;
        if (m_book->is_fxl() && fxl_parse_viewport(block.head, fxl_w, fxl_h)) {
            m_fxlVW.store(fxl_w, std::memory_order_relaxed);
            m_fxlVH.store(fxl_h, std::memory_order_relaxed);
        }
    }
    const bool fxl = m_book->is_fxl() && m_fxlVW.load(std::memory_order_relaxed) > 1.0f;

    // 组装/CSS/JS 与 worker 主路径同口径（保证高度确定性）
    std::string full;
    {
        size_t total = 64 + block.head.size() + 32;
        for (auto& b : block.body_blocks) total += b.html.size();
        full.reserve(total);
        full += "<html>";
        full += block.head;
        full += "<body>";
        for (auto& b : block.body_blocks) full += b.html;
        full += "</body></html>";
    }
#ifdef SIMPLEADER_HAS_JS
    if (g_cfg.enableJS) {
        srjs::ChapterResult jr = srjs::run_chapter_scripts(full, true);
        if (!jr.error.empty()) VDLOG("[JS] %s\n", jr.error.c_str());
        full = std::move(jr.html);
    }
#endif
    std::string css = g_globalCSS;
    css += ":root,body,p,li,div,h1,h2,h3,h4,h5,h6,span, ul{line-height:" + std::to_string(g_cfg.line_height) + ";}\n";
    if (g_cfg.body_font_override)
        css += "body,p,li,div,span,h1,h2,h3,h4,h5,h6{font-size:" +
               std::to_string(g_cfg.font_size) + "px !important;}\n";
    if (g_cfg.body_font_family_override && !g_cfg.font_name.empty())
        css += "body,p,li,div,span{font-family:'" + g_cfg.font_name + "' !important;}\n";
    if (!g_cfg.page_mode && !(m_book && m_book->is_fxl()))
        css += "html,body{height:auto !important;min-height:0 !important;}\n";

    auto doc = litehtml::document::createFromString(
        { full.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);
    if (!doc) return false;
    doc->render(fxl ? m_fxlVW.load(std::memory_order_relaxed)
                    : (g_cfg.page_mode ? g_cfg.page_content_w() : g_cfg.document_width));

    const float h = static_cast<float>(doc->height());
    std::vector<float> cuts;
    if (g_cfg.page_mode)
        cuts = p1_break_chapter_pages(doc.get(),
            fxl ? m_fxlVH.load(std::memory_order_relaxed)
                : (float)g_cfg.page_content_h());

    const float delta = h - old_h;
    float delta_msg = 0.0f;
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        block.height = h;
        m_blocks[slot] = std::move(block);
        if (std::fabs(delta) > 0.5f) m_height += delta;
    }
    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        if (slot < (int)m_doc_cache.size()) {
            m_doc_cache[slot] = std::move(doc);
            m_doc_cache_h[slot] = h;
            if (slot < (int)m_chapter_page_tops.size()) m_chapter_page_tops[slot] = std::move(cuts);
            if (std::fabs(delta) > 0.5f) rebuild_page_table();
        }
    }
    if (std::fabs(delta) > 0.5f) {
        const ScrollPosition pos = get_scroll_position();
        if (spine_id < pos.spine_id) delta_msg = delta;   // 视口之前的章长高/变矮 → 全局偏移平移
    }
    plat::post_to_ui(g_hWnd, WM_EPUB_CACHE_UPDATED,
        vd_pack_cache_msg(m_ownerTag, 0), vd_encode_cache_delta(delta_msg));
    return true;
}

// UI 线程（update_doc 调用）：视口邻域存在空槽（已淘汰）时入队回填。
// worker 侧幂等消化；m_fillQueued 防重复入队。
void VirtualDoc::ensure_window_docs()
{
    if (!m_book) return;
    const ScrollPosition pos = get_scroll_position();
    std::vector<std::pair<int, int>> need;   // (slot, spine_id)
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        int center = -1;
        for (size_t i = 0; i < m_blocks.size(); ++i)
            if (m_blocks[i].spine_id == pos.spine_id) { center = (int)i; break; }
        if (center < 0) return;
        for (int di = -B6_FILL_RADIUS; di <= B6_FILL_RADIUS; ++di) {
            const int idx = center + di;
            if (idx < 0 || idx >= (int)m_blocks.size()) continue;
            need.emplace_back(idx, m_blocks[idx].spine_id);
        }
    }
    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        for (const auto& [idx, spine] : need) {
            if (idx < (int)m_doc_cache.size() && m_doc_cache[idx]) continue;   // 在窗内
            if (std::find(m_fillQueued.begin(), m_fillQueued.end(), spine) != m_fillQueued.end())
                continue;                                                       // 已入队
            Task t{};
            t.chapterId = spine;
            t.insertAtFront = false;
            t.is_fill = true;
            m_taskQueue.push(t);
            m_fillQueued.push_back(spine);
        }
        if (!m_fillQueued.empty()) m_taskCv.notify_one();
    }
}
bool VirtualDoc::load_by_id(int spine_id, bool isPushBack)
{
    try
    {
        // 诊断开关（VD_DEBUG=1 时输出到 stderr，定位章节内容在哪一环丢失）
        static const bool s_vdDbg = [] {
            char b[8] = {};
            return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
        }();

        std::string href = get_href_by_id(spine_id);
        if (href.empty()) { if (s_vdDbg) VDLOG("[VD] id=%d href EMPTY\n", spine_id); return false; }


        std::string html = m_book->get_string(href);
        //std::cout << html << std::endl;

        if (html.empty()) {
            if (s_vdDbg) VDLOG("[VD] id=%d href=%s html EMPTY\n", spine_id, href.c_str());
            // 占位页：章节加载失败可见化，而非静默空白
            HtmlBlock block;
            block.spine_id = spine_id;
            BodyBlock bi;
            bi.spine_id = spine_id;
            bi.block_id = 0;
            bi.height = 0;
            bi.html = "<h2>本章内容加载失败</h2><p>文件损坏、内容缺失或格式不受支持。</p>";
            block.body_blocks.push_back(std::move(bi));
            {
                std::lock_guard<std::mutex> lk(g_vdStateMtx);
                if (isPushBack) m_blocks.push_back(std::move(block));
                else m_blocks.emplace(m_blocks.begin(), std::move(block));
            }
            return true;
        }
        if (s_vdDbg) VDLOG("[VD] id=%d href=%s html=%zu\n", spine_id, href.c_str(), html.size());


        PreprocessHTML(html);          // 可能抛异常
        if (s_vdDbg) VDLOG("[VD] id=%d after preprocess html=%zu\n", spine_id, html.size());


        auto block = get_html_block(html, spine_id);
        if (s_vdDbg) {
            size_t bytes = 0;
            for (const auto& b : block.body_blocks) bytes += b.html.size();
            VDLOG("[VD] id=%d body_blocks=%zu bytes=%zu\n",
                spine_id, block.body_blocks.size(), bytes);
        }

        {
            std::lock_guard<std::mutex> lk(g_vdStateMtx);
            if (isPushBack)
                m_blocks.push_back(std::move(block));
            else
                m_blocks.emplace(m_blocks.begin(), std::move(block));
        }

        return true;
    }
    catch (const std::exception& e)
    {
        OutputDebugStringA(("load_by_id exception: " +
            std::string(e.what()) + "\n").c_str());
    }
    catch (...)
    {
        OutputDebugStringA("load_by_id unknown exception\n");
    }
    return false;
}
ScrollPosition VirtualDoc::get_scroll_position()
{

    ScrollPosition pos{};
    std::lock_guard<std::mutex> lk(g_vdStateMtx);
    if (m_blocks.empty()) { return pos; }

    pos.offset = g_offsetY.load(std::memory_order_relaxed);
    for (const auto& hb : m_blocks)
    {
        pos.spine_id = hb.spine_id;
        pos.height = hb.height;

        if ((pos.offset - hb.height) < 0.0f) { break; }
        pos.offset -= hb.height;
    }

    return pos;

}
void VirtualDoc::set_scroll_position(ScrollPosition sp)
{
    std::lock_guard<std::mutex> lk(g_vdStateMtx);
    float offset = 0.0f;
    for (const auto& bk : m_blocks)
    {
        if (bk.spine_id == sp.spine_id) break;   // 原：自比较恒真，导致高度从不累计
        offset += bk.height;
    }
    offset += sp.offset;
    g_offsetY.store(offset, std::memory_order_relaxed);
}


void VirtualDoc::update_doc(int client_h)
{
    if (!m_book || !m_container) { return; }

    float offsetY = g_offsetY.load(std::memory_order_relaxed);

    //OutputDebugStringA("[before] ");
    //OutputDebugStringA(std::to_string(offsetY).c_str());
    //OutputDebugStringA("\n");


    if (offsetY < 0)
    {
        insert_prev_chapter();

    }

    float total_height = 0.0f;
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        total_height = m_height;
    }
    if (offsetY > total_height - static_cast<float>(client_h) * 3.0f)
    {
        insert_next_chapter();

    }


    ScrollPosition p = get_scroll_position();

    g_toc->SetHighlight(p);

    if (g_cfg.page_mode)
    {
        // P1 分页：状态栏显示页码，滚动条映射到页（文案走多语言包）
        const int total = page_count();
        const int cur = paged_current_page();
        SetStatus(STATUSBAR_SPINE_INFO,
            (lang::tr_or("status.paged_prefix", L"分页：第 ") + std::to_wstring(cur + 1) + L" / "
                + std::to_wstring(total) + lang::tr_or("status.page_unit", L" 页")).c_str());
        SetStatus(STATUSBAR_OFFSET_INFO,
            (lang::tr_or("status.chapter_prefix", L"章：第 ") + std::to_wstring(p.spine_id + 1) + L" / "
                + std::to_wstring(m_spine.size()) + lang::tr_or("status.chapter_unit", L" 章")).c_str());
        g_scrollbar->SetPosition(0, (float)total, (float)cur);
    }
    else
    {
        std::wstring spine_info = lang::tr_or("status.total_progress", L"总进度：")
            + std::to_wstring(p.spine_id + 1) + L" / " + std::to_wstring(m_spine.size());
        std::wstring offset_info = lang::tr_or("status.current_progress", L"当前进度：")
            + std::to_wstring((int)p.offset) + L" / " + std::to_wstring((int)p.height);
        SetStatus(STATUSBAR_SPINE_INFO, spine_info.c_str());
        SetStatus(STATUSBAR_OFFSET_INFO, offset_info.c_str());
    }

    auto time_string = seconds2string(g_recorder->getBookTotalTime());
    SetStatus(STATUSBAR_TOTAL_TIME, (lang::tr_or("status.reading_time", L"阅读时长：") + time_string).c_str());
    SetStatus(STATUSBAR_FONT_NAME, (lang::tr_or("status.font_name", L"自定义字体：") + a2w(g_cfg.font_name)).c_str());
    SetStatus(STATUSBAR_FONT_SIZE, (lang::tr_or("status.font_size", L"字体大小：") + std::to_wstring(g_cfg.font_size)).c_str());
    SetStatus(STATUSBAR_LINE_HEIGHT, (lang::tr_or("status.line_height", L"行间距：") + std::to_wstring(g_cfg.line_height)).c_str());
    SetStatus(STATUSBAR_DOC_WIDTH, (lang::tr_or("status.doc_width", L"文档宽度：") + std::to_wstring(g_cfg.document_width)).c_str());
    SetStatus(STATUSBAR_DOC_ZOOM, (lang::tr_or("status.doc_zoom", L"文档缩放倍数：") + std::to_wstring(g_cMain->m_zoom_factor)).c_str());

    g_scrollbar->SetPosition(p.spine_id, p.height, p.offset);

    // B6：滚动位置更新后检查邻域空槽（已淘汰章），异步回填；防滚动回退观感空白
    ensure_window_docs();

}


float VirtualDoc::get_height()
{
    std::lock_guard<std::mutex> lk(g_vdStateMtx);
    float height = 0.0f;
    if (m_blocks.empty()) { return height; }
    for (const auto& b : m_blocks)
    {
        height += b.height;
    }
    return height;
}
//bool VirtualDoc::insert_chapter(int spine_id, bool isPushBack)
//{
//    int id = spine_id;
//    if (id < 0 || id >= static_cast<int>(m_spine.size()) || exists(id)) return false;
//    auto start_load_time = nowUs();
//
//    if (!load_by_id(id, isPushBack))
//    {
//        return false;
//    }
//
//
//    // 2. 组装 HTML
//    float height = 0.0f;
//    HtmlBlock& target = isPushBack ? m_blocks.front() : m_blocks.back();
//
//
//    std::string html = "";
//    for (auto& hb : m_blocks)
//    {
//        html += "<html>" + hb.head + "<body>";
//        for (auto& b : hb.body_blocks) html += b.html;
//        html += "</body></html>";
//    }
//
//    /* ---------- 4. render ---------- */
//
//    std::string css = g_globalCSS;
//    css += ":root,body,p,li,div,h1,h2,h3,h4,h5,h6,span, ul{line-height:" + std::to_string(g_cfg.line_height) + ";}\n";
//
//
//    auto end_load_time = nowUs();
//    auto start_create_time = nowUs();
//
//    m_doc = litehtml::document::createFromString(
//        { html.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);
//
//    auto end_create_time = nowUs();
//    auto start_render_time = nowUs();
//
//    m_doc->render(g_cfg.document_width);
//
//    auto end_render_time = nowUs();
//
//    /* ---------- 5. 计算高度 ---------- */
//
//
//    height = m_doc->height() - m_height;
//
//    target.height = height;
//    m_height = m_doc->height();
//    float delta = isPushBack ? height : 0.0f;
//
//    std::string txt = "=========" + g_book->get_title() + "==========\n";
//    txt += "加载耗时（s）：" + std::to_string((end_load_time - start_load_time) / 1000000.0f) + "\n";
//    txt += "创建耗时（s）：" + std::to_string((end_create_time - start_create_time) / 1000000.0f) + "\n";
//    txt += "渲染耗时（s）：" + std::to_string((end_render_time - start_render_time) / 1000000.0f) + "\n";
//    OutputDebugStringA(txt.c_str());
//
//    PostMessage(g_hWnd, WM_EPUB_CACHE_UPDATED, 0, static_cast<LPARAM>(delta));
//    return true;
//}
//bool VirtualDoc::insert_prev_chapter() 
//{
//      int id = m_blocks.empty()? 0:m_blocks.front().spine_id - 1;
//      return insert_chapter(id, false);
//}
//bool VirtualDoc::insert_next_chapter() 
//{
//     int id = m_blocks.empty() ? 0 : m_blocks.back().spine_id + 1;
//     return insert_chapter(id, true);
//}
bool VirtualDoc::insert_chapter(int spine_id, bool isPushBack)
{
    if (m_workerBusy.load(std::memory_order_relaxed)) return false;
    int id = spine_id;
    if (id < 0 || id >= static_cast<int>(m_spine.size()) || exists(id)) return false;

    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        if (!m_taskQueue.empty()) {
            if (!m_taskQueue.front().is_prefetch) return false;   // 已有用户任务在排队
            std::queue<Task> empty;
            std::swap(m_taskQueue, empty);                        // 顶替预取任务
        }
        m_taskQueue.push({ id, false, false });
    }
    m_taskCv.notify_one();
    return false;
}

bool VirtualDoc::insert_prev_chapter()
{
    // batch10（E2）：worker 忙时不再静默丢弃——快速滚轮跨章边界时 update_doc 反复
    // 触发本函数，旧实现 m_workerBusy 直接 return false 导致插入被吞且无重试，
    // 章尾/章首出现持续空白。改为照常入队（worker 顺序消化）；同一边界的重复
    // 入队由 worker 侧 exists() 幂等守卫跳过（workerLoop 开头）。
    int id;
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        id = m_blocks.empty() ? 0 : m_blocks.front().spine_id - 1;
    }
    if (id < 0 || exists(id)) return false;

    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        if (!m_taskQueue.empty()) {
            if (!m_taskQueue.front().is_prefetch) return false;   // 已有用户任务在排队
            std::queue<Task> empty;
            std::swap(m_taskQueue, empty);                        // 顶替预取任务
        }
        m_taskQueue.push({ id, true, false });
    }
    m_taskCv.notify_one();
    return false;
}

bool VirtualDoc::insert_next_chapter()
{

    // batch10（E2）：同 insert_prev_chapter——忙时入队代替静默丢弃
    int id;
    {
        std::lock_guard<std::mutex> lk(g_vdStateMtx);
        id = m_blocks.empty() ? 0 : m_blocks.back().spine_id + 1;
    }
    if (id >= static_cast<int>(m_spine.size()) || exists(id)) return false;


    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        if (!m_taskQueue.empty()) {
            if (!m_taskQueue.front().is_prefetch) return false;   // 已有用户任务在排队
            std::queue<Task> empty;
            std::swap(m_taskQueue, empty);                        // 顶替预取任务
        }
        m_taskQueue.push({ id, false, false });
    }
    m_taskCv.notify_one();
    return false;
}
// ================= P1 分页：块边界吸附切页 =================
namespace {

    // 块级标签集合（用于页起点的边界吸附候选）
    bool p1_is_block_tag(const char* tag)
    {
        static const char* kBlocks[] = {
            "div","p","h1","h2","h3","h4","h5","h6","ul","ol","li","dl","dt","dd",
            "table","tr","td","th","thead","tbody","blockquote","pre","figure",
            "section","article","aside","header","footer","img","svg","hr","br"
        };
        if (!tag || !*tag) return false;
        for (const char* b : kBlocks)
            if (_stricmp(tag, b) == 0) return true;
        return false;
    }

    // 递归收集块级元素的 (top, height)
    void p1_collect_blocks(const std::list<std::shared_ptr<litehtml::element>>& kids,
                           std::vector<std::pair<float, float>>& out)
    {
        for (const auto& c : kids)
        {
            if (!c) continue;
            p1_collect_blocks(c->children(), out);
            if (p1_is_block_tag(c->get_tagName()))
            {
                litehtml::position plc = c->get_placement();
                if ((float)plc.height > 0.0f)
                    out.push_back({ (float)plc.y, (float)plc.height });
            }
        }
    }

    // 章内切页：贪心扫描，页起点优先吸附到"完全落在本页内"的块边界；超高块硬切
    std::vector<float> p1_break_chapter_pages(litehtml::document* doc, float page_h)
    {
        std::vector<float> pages;
        if (!doc || !doc->root() || page_h <= 1.0f) return pages;
        std::vector<std::pair<float, float>> blocks;
        p1_collect_blocks(doc->root()->children(), blocks);
        std::sort(blocks.begin(), blocks.end(),
            [](const std::pair<float, float>& a, const std::pair<float, float>& b) { return a.first < b.first; });
        const float total = (float)doc->height();
        float start = 0.0f;
        size_t i = 0;
        while (start < total - 0.5f)
        {
            pages.push_back(start);
            const float page_end = start + page_h;
            float cut = page_end;
            bool snapped = false;
            for (size_t k = i; k < blocks.size() && blocks[k].first < page_end; ++k)
            {
                if (blocks[k].first > start && blocks[k].first + blocks[k].second <= page_end)
                {
                    cut = blocks[k].first;
                    snapped = true;
                }
            }
            start = (snapped && cut > start) ? cut : page_end;
            while (i < blocks.size() && blocks[i].first < start) ++i;
        }
        return pages;
    }

} // anonymous namespace

// ================= F2.2 全书后台搜索 =================
namespace {

    // 宽字符偏移 → 文本节点源字节偏移（实体 &..; 折算 1 字符、UTF-8 按字符推进；
    // 偏移越界/解码异常时回退 span 起点，保证插入点永不落在字符/实体中间）
    size_t srch_map_woff_to_byte(const char* src, size_t spanLen, size_t woff)
    {
        size_t i = 0, w = 0;
        while (i < spanLen && w < woff) {
            if (src[i] == '&') {
                size_t j = i + 1;
                while (j < spanLen && j - i <= 10 && src[j] != ';') ++j;
                if (j < spanLen && src[j] == ';' && j - i <= 10) i = j + 1;   // 实体 → 1 字符
                else i += 1;                                                  // 孤立 '&' → 1 字符
            } else {
                const unsigned char c = static_cast<unsigned char>(src[i]);
                int L = (c < 0x80) ? 1 : ((c >> 5) == 0x6) ? 2
                      : ((c >> 4) == 0xE) ? 3 : ((c >> 3) == 0x1E) ? 4 : 1;
                if (i + static_cast<size_t>(L) > spanLen) L = 1;
                i += static_cast<size_t>(L);                                  // UTF-8 单字符
            }
            ++w;
        }
        return (w == woff) ? i : 0;   // 未走满 woff（节点内容与计数不符）→ 回退节点起点
    }

    // 命中上下文摘要：命中前后各取 ~40 字符，块折行转空格
    std::wstring srch_make_context(const std::wstring& text, size_t off, size_t len,
                                  size_t& hitOffInCtx)
    {
        constexpr size_t kCtx = 40;
        const size_t start = (off > kCtx) ? off - kCtx : 0;
        const size_t end = std::min(text.size(), off + len + kCtx);
        std::wstring ctx = text.substr(start, end - start);
        for (auto& c : ctx) if (c == L'\n' || c == L'\r' || c == L'\t') c = L' ';
        hitOffInCtx = off - start;
        return ctx;
    }

    std::wstring srch_trim_label(const std::wstring& s, size_t cap = 48)
    {
        std::wstring t = s;
        while (!t.empty() && (t.back() == L'\n' || t.back() == L'\r' || t.back() == L' ')) t.pop_back();
        size_t b = 0;
        while (b < t.size() && (t[b] == L'\n' || t[b] == L'\r' || t[b] == L' ')) ++b;
        t = t.substr(b);
        if (t.size() > cap) t = t.substr(0, cap) + L"…";
        return t;
    }

} // anonymous namespace

// 抽取章正文纯文本 + 文本节点表（walk body 子树，跳过 script/style 等；
// 块级元素后折行仅服务结果摘要可读性，命中定位走节点表不受影响）
void VirtualDoc::search_extract_text(const std::string& html, std::wstring& text,
                                     std::vector<SrchNode>& nodes) const
{
    text.clear();
    nodes.clear();
    GumboOutput* out = gumbo_parse(html.c_str());
    const GumboNode* body = nullptr;
    if (out->root && out->root->type == GUMBO_NODE_ELEMENT) {
        if (out->root->v.element.tag == GUMBO_TAG_HTML) {
            for (unsigned i = 0; i < out->root->v.element.children.length; ++i) {
                auto* c = static_cast<GumboNode*>(out->root->v.element.children.data[i]);
                if (c->type == GUMBO_NODE_ELEMENT && c->v.element.tag == GUMBO_TAG_BODY) {
                    body = c;
                    break;
                }
            }
        }
        if (!body) body = out->root;   // 无 body 片段：整棵树
    }
    std::function<void(const GumboNode*)> walk = [&](const GumboNode* n) {
        if (!n) return;
        switch (n->type) {
        case GUMBO_NODE_TEXT:
        case GUMBO_NODE_WHITESPACE:
        case GUMBO_NODE_CDATA: {
            SrchNode nd;
            nd.woff = text.size();
            std::wstring w = a2w(n->v.text.text ? n->v.text.text : "");
            text += w;
            nd.wlen = w.size();
            nd.probe = w.substr(0, std::min<size_t>(w.size(), 32));
            nodes.push_back(std::move(nd));
            break;
        }
        case GUMBO_NODE_ELEMENT: {
            const GumboTag tag = n->v.element.tag;
            if (tag == GUMBO_TAG_SCRIPT || tag == GUMBO_TAG_STYLE || tag == GUMBO_TAG_HEAD ||
                tag == GUMBO_TAG_TITLE || tag == GUMBO_TAG_TEMPLATE)
                return;
            for (unsigned i = 0; i < n->v.element.children.length; ++i)
                walk(static_cast<GumboNode*>(n->v.element.children.data[i]));
            if (tag == GUMBO_TAG_P || tag == GUMBO_TAG_DIV || tag == GUMBO_TAG_BR ||
                (tag >= GUMBO_TAG_H1 && tag <= GUMBO_TAG_H6) || tag == GUMBO_TAG_LI ||
                tag == GUMBO_TAG_TR || tag == GUMBO_TAG_BLOCKQUOTE || tag == GUMBO_TAG_PRE ||
                tag == GUMBO_TAG_SECTION || tag == GUMBO_TAG_ARTICLE)
                text += L'\n';
            break;
        }
        default: break;
        }
    };
    walk(body);
    gumbo_destroy_output(&kGumboDefaultOptions, out);
}

// 锚点注入：本次装配为搜索命中章时，在命中文本节点命中位置插入零宽锚点。
// 渲染后 F_ANCHOR 链 doc_of_id("srh") 命中行精确落到视口顶部（m_pending_highlight
// 只能高亮当帧可见文本，命中必须先进入视口才能高亮——见 SimpleContainer::present）。
// PreprocessHTML/JS 可能改变文本节点结构：用节点序号 + 前缀探针双重核对，不匹配
// 放弃注入（回退章首定位，命中不高亮，不影响功能可用性）。
std::string VirtualDoc::search_inject_anchor(std::string html, int spine_id)
{
    int expect = spine_id;
    if (!m_jumpSpine.compare_exchange_strong(expect, -1, std::memory_order_acq_rel))
        return html;   // 非本次跳转目标章：顺手消费陈旧意图
    const int nodeIdx = m_jumpNode.exchange(-1, std::memory_order_acq_rel);
    const int nodeOff = m_jumpOff.exchange(0, std::memory_order_acq_rel);
    std::wstring probe;
    {
        std::lock_guard<std::mutex> lk(m_jumpProbeMtx);
        probe = m_jumpProbe;
    }
    if (nodeIdx < 0 || probe.empty() || html.size() > (size_t)128 * 1024 * 1024)
        return html;

    // 重数装配后 html 的 body 文本节点，取目标节点的源 span 与解码文本
    GumboOutput* out = gumbo_parse(html.c_str());
    const GumboNode* body = nullptr;
    if (out->root && out->root->type == GUMBO_NODE_ELEMENT &&
        out->root->v.element.tag == GUMBO_TAG_HTML) {
        for (unsigned i = 0; i < out->root->v.element.children.length; ++i) {
            auto* c = static_cast<GumboNode*>(out->root->v.element.children.data[i]);
            if (c->type == GUMBO_NODE_ELEMENT && c->v.element.tag == GUMBO_TAG_BODY) {
                body = c;
                break;
            }
        }
        if (!body) body = out->root;
    }
    int idx = -1;
    size_t spanStart = std::string::npos, spanLen = 0;
    std::wstring decodedProbe;
    std::function<void(const GumboNode*)> walk = [&](const GumboNode* n) {
        if (!n || spanStart != std::string::npos) return;   // 已命中目标节点：剪枝
        switch (n->type) {
        case GUMBO_NODE_TEXT:
        case GUMBO_NODE_WHITESPACE:
        case GUMBO_NODE_CDATA: {
            ++idx;
            if (idx == nodeIdx) {
                const GumboText& t = n->v.text;
                if (t.original_text.data && t.original_text.length > 0 &&
                    t.original_text.data >= html.data() &&
                    t.original_text.data + t.original_text.length <= html.data() + html.size()) {
                    spanStart = static_cast<size_t>(t.original_text.data - html.data());
                    spanLen = t.original_text.length;
                    decodedProbe = a2w(t.text ? t.text : "")
                                       .substr(0, std::min<size_t>(probe.size(), 32));
                }
            }
            break;
        }
        case GUMBO_NODE_ELEMENT: {
            const GumboTag tag = n->v.element.tag;
            if (tag == GUMBO_TAG_SCRIPT || tag == GUMBO_TAG_STYLE || tag == GUMBO_TAG_HEAD ||
                tag == GUMBO_TAG_TITLE || tag == GUMBO_TAG_TEMPLATE)
                return;
            for (unsigned i = 0; i < n->v.element.children.length; ++i)
                walk(static_cast<GumboNode*>(n->v.element.children.data[i]));
            break;
        }
        default: break;
        }
    };
    walk(body);
    gumbo_destroy_output(&kGumboDefaultOptions, out);

    if (spanStart == std::string::npos || decodedProbe != probe)
        return html;   // 节点表漂移/越界：放弃注入
    const char* spanPtr = html.data() + spanStart;
    const size_t offBytes = srch_map_woff_to_byte(spanPtr, spanLen,
        static_cast<size_t>(std::max(0, nodeOff)));
    const size_t insertPos = spanStart + offBytes;
    static const char kAnchor[] = "<span id=\"srh\">&#8203;</span>";
    html.insert(insertPos, kAnchor);
    return html;
}

void VirtualDoc::request_search(const std::wstring& query, bool isRegex, bool caseSensitive)
{
    if (!m_book || m_spine.empty() || query.empty()) return;

    // 打断进行中的旧搜索（run_search 逐章间检查，下一章边界即退出）
    m_searchCancel.store(true, std::memory_order_release);

    // 缓存：同键（词 + 开关 + 书）且已有完成结果 → 仅回放，不重扫（验收 3 右半）
    const std::wstring key = query + L"\x1F" + (isRegex ? L"R" : L"") +
                             (caseSensitive ? L"C" : L"") + L"#" +
                             std::to_wstring(m_spine.size());
    bool cacheHit = false;
    {
        std::lock_guard<std::mutex> lk(m_searchReqMtx);
        if (!m_searchPending.load(std::memory_order_acquire) &&
            m_searchCacheValid && key == m_searchCacheKey)
            cacheHit = true;
        else {
            m_searchCacheKey = key;
            m_searchCacheValid = false;
            m_searchReq = { query, isRegex, caseSensitive };
        }
    }
    if (!cacheHit) {
        {
            std::lock_guard<std::mutex> lk(m_searchResMtx);
            m_searchResults.clear();
            m_searchError.clear();
        }
        m_searchDone.store(0, std::memory_order_release);
        m_searchHits.store(0, std::memory_order_release);
        m_searchTruncated.store(false, std::memory_order_release);
        m_searchPending.store(true, std::memory_order_release);
    }
    m_taskCv.notify_one();
    if (cacheHit && g_hView)
        plat::post_to_ui(g_hView, WM_SEARCH_UPDATE,
            static_cast<std::uintptr_t>(m_searchDone.load(std::memory_order_acquire)),
            static_cast<std::uintptr_t>(m_searchTotal.load(std::memory_order_acquire)));
}

void VirtualDoc::cancel_search()
{
    m_searchCancel.store(true, std::memory_order_release);
    m_searchPending.store(false, std::memory_order_release);
}

bool VirtualDoc::consume_search_page_snap()
{
    return m_searchPageSnap.exchange(false, std::memory_order_acq_rel);
}

void VirtualDoc::jump_to_search_hit(const SearchHit& hit)
{
    if (!m_container || hit.spine_id < 0 || hit.spine_id >= static_cast<int>(m_spine.size()))
        return;

    // 登记锚点注入意图（worker 装配命中章 html 时消费，见 search_inject_anchor）
    m_jumpSpine.store(hit.spine_id, std::memory_order_release);
    m_jumpNode.store(hit.node_index, std::memory_order_release);
    m_jumpOff.store(hit.node_offset, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(m_jumpProbeMtx);
        m_jumpProbe = hit.node_probe;
    }
    m_searchPageSnap.store(g_cfg.page_mode, std::memory_order_release);

    const std::string href = "#page=" + std::to_string(hit.spine_id + 1);
    if (hit.spine_id == get_scroll_position().spine_id) {
        // 同章命中：OnTreeSelChanged 会走"仅锚点"分支（锚点元素尚不存在，无定位效果），
        // 复刻其跳转前动作后直接请求重载本章，worker 注入锚点 → F_ANCHOR 精确定位
        const float curY = g_offsetY.load(std::memory_order_relaxed);
        if (m_navHistory.empty() || m_navHistory.back().first != href) {
            m_navHistory.emplace_back(href, curY);
            if (m_navHistory.size() > 50) m_navHistory.erase(m_navHistory.begin());
        }
        m_container->clear_selection();
        m_anchor_id = "srh";
        request_switch(hit.spine_id, false);
    } else {
        OnTreeSelChanged(href, "srh");   // 跨章：现有跳转链（D4 压栈 + request_switch）
    }
}

VirtualDoc::SearchProgress VirtualDoc::search_progress() const
{
    SearchProgress p;
    p.done = m_searchDone.load(std::memory_order_acquire);
    p.total = m_searchTotal.load(std::memory_order_acquire);
    p.hits = m_searchHits.load(std::memory_order_acquire);
    p.running = m_searchRunning.load(std::memory_order_acquire);
    p.truncated = m_searchTruncated.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lk(m_searchResMtx);
    p.error = m_searchError;
    return p;
}

std::vector<SearchHit> VirtualDoc::search_results_snapshot() const
{
    std::lock_guard<std::mutex> lk(m_searchResMtx);
    return m_searchResults;
}

// worker 空闲槽位：逐章扫描全书（get_string 原文 → 纯文本 → 匹配），
// 不进入渲染管线（无需加载章节，内存峰值=单章文本，"全书"语义完整覆盖）。
// 章间检查用户任务让位（切章/翻页优先）、检查取消/停止；结果上限 500 防爆炸。
void VirtualDoc::run_search()
{
    SearchReq req;
    {
        std::lock_guard<std::mutex> lk(m_searchReqMtx);
        req = m_searchReq;
    }
    if (req.query.empty() || !m_book || m_spine.empty()) return;

    // 置忙由 workerLoop 调用方管理（BusyGuard 作用域覆盖整次搜索）
    m_searchRunning.store(true, std::memory_order_release);
    m_searchCancel.store(false, std::memory_order_release);
    m_searchTotal.store(static_cast<int>(m_spine.size()), std::memory_order_release);

    // 正则预编译（UI 已校验，此处防御兜底）：编译失败回退普通模式并置提示
    std::wregex re;
    bool useRegex = req.isRegex;
    if (useRegex) {
        try {
            auto flags = std::regex_constants::ECMAScript;
            if (!req.caseSensitive) flags |= std::regex_constants::icase;
            re.assign(req.query, flags);
        } catch (const std::regex_error&) {
            useRegex = false;
            std::lock_guard<std::mutex> lk(m_searchResMtx);
            m_searchError = lang::tr_or("search.regex_invalid",
                L"正则表达式无效，已回退普通查找");
        }
    }
    // 普通模式词形（大小写开关，验收 3）
    std::wstring needle = req.query;
    if (!req.caseSensitive)
        for (auto& c : needle) c = static_cast<wchar_t>(towlower(c));

    constexpr size_t kMaxResults = 500;          // 结果上限（防爆炸护栏）
    const int total = static_cast<int>(m_spine.size());
    bool yielded = false;                        // 因用户任务让位而暂停（区别于取消/完成）

    for (int i = m_searchDone.load(std::memory_order_acquire); i < total; ++i) {
        if (m_searchCancel.load(std::memory_order_acquire) ||
            m_stopping.load(std::memory_order_acquire))
            break;
        // 让位：用户任务（切章/边界插入/预取）优先，搜索挂起待续
        {
            std::lock_guard<std::mutex> lk(m_taskMtx);
            if (!m_taskQueue.empty()) { yielded = true; break; }
        }

        const std::string href = m_spine[i].href;
        if (href.empty()) { m_searchDone.store(i + 1, std::memory_order_release); continue; }
        std::string html;
        try { html = m_book->get_string(href); } catch (...) { html.clear(); }
        if (html.empty() || html.size() > (size_t)256 * 1024 * 1024) {
            m_searchDone.store(i + 1, std::memory_order_release);
            continue;
        }

        std::wstring text;
        std::vector<SrchNode> nodes;
        search_extract_text(html, text, nodes);
        html.clear();   // 逐章处理即得内存峰值受控（验收 4）：原文即刻释放

        // 匹配（含命中节点定位信息，供点击跳转锚点注入）
        struct RawMatch { size_t off, len; int node; int nodeOff; std::wstring probe; };
        std::vector<RawMatch> raws;
        try {
            if (useRegex) {
                const std::wsregex_iterator end;
                for (std::wsregex_iterator it(text.begin(), text.end(), re); it != end; ++it) {
                    const auto& m = *it;
                    if (m.length() == 0) continue;   // 零宽匹配跳过防死循环
                    RawMatch rm;
                    rm.off = static_cast<size_t>(m.position());
                    rm.len = static_cast<size_t>(m.length());
                    raws.push_back(std::move(rm));
                    if (raws.size() >= kMaxResults) break;
                }
            } else {
                std::wstring hay = text;
                if (!req.caseSensitive)
                    for (auto& c : hay) c = static_cast<wchar_t>(towlower(c));
                size_t pos = hay.find(needle);
                while (pos != std::wstring::npos && raws.size() < kMaxResults) {
                    RawMatch rm;
                    rm.off = pos;
                    rm.len = needle.size();
                    raws.push_back(std::move(rm));
                    pos = hay.find(needle, pos + (needle.empty() ? 1 : needle.size()));
                }
            }
        } catch (...) { /* 匹配异常按章跳过，不中断全书扫描 */ }

        if (!raws.empty()) {
            std::wstring chapter = a2w(m_book->get_chapter_name_by_id(i));
            if (chapter.empty()) chapter = a2w(href);
            chapter = srch_trim_label(chapter);
            std::vector<SearchHit> batch;
            batch.reserve(raws.size());
            for (const auto& rm : raws) {
                // 命中 → 所在文本节点（二分：nodes 按 woff 递增）
                auto itNode = std::upper_bound(nodes.begin(), nodes.end(), rm.off,
                    [](size_t v, const SrchNode& n) { return v < n.woff; });
                if (itNode == nodes.begin()) continue;
                --itNode;
                if (rm.off >= itNode->woff + itNode->wlen) continue;   // 落在块折行处：跳过
                SearchHit h;
                h.spine_id = i;
                h.chapter = chapter;
                h.match = text.substr(rm.off, rm.len);
                h.context = srch_make_context(text, rm.off, rm.len, h.ctx_hit_off);
                h.ctx_hit_len = rm.len;
                h.node_index = static_cast<int>(itNode - nodes.begin());
                h.node_offset = static_cast<int>(rm.off - itNode->woff);
                h.node_probe = itNode->probe;
                batch.push_back(std::move(h));
            }
            if (!batch.empty()) {
                std::lock_guard<std::mutex> lk(m_searchResMtx);
                m_searchResults.insert(m_searchResults.end(),
                    batch.begin(), batch.end());
            }
            m_searchHits.fetch_add(static_cast<int>(batch.size()), std::memory_order_acq_rel);
        }

        m_searchDone.store(i + 1, std::memory_order_release);
        if (m_searchHits.load(std::memory_order_acquire) >= static_cast<int>(kMaxResults))
            m_searchTruncated.store(true, std::memory_order_release);
        if (g_hView)
            plat::post_to_ui(g_hView, WM_SEARCH_UPDATE,
                static_cast<std::uintptr_t>(i + 1), static_cast<std::uintptr_t>(total));
        if (m_searchTruncated.load(std::memory_order_acquire)) break;
    }

    const bool finished = !m_searchCancel.load(std::memory_order_acquire) &&
                          !m_stopping.load(std::memory_order_acquire);
    if (yielded) {
        // 让位挂起：保持待续标记，章任务消化后 worker 空闲槽位续扫（从 m_searchDone 续）
        m_searchPending.store(true, std::memory_order_release);
    } else if (finished) {
        m_searchCacheValid = true;   // 正常完成（含截断）结果入缓存键
        m_searchPending.store(false, std::memory_order_release);
    }
    m_searchRunning.store(false, std::memory_order_release);
    if (g_hView)
        plat::post_to_ui(g_hView, WM_SEARCH_UPDATE,
            static_cast<std::uintptr_t>(m_searchDone.load(std::memory_order_acquire)),
            static_cast<std::uintptr_t>(m_searchTotal.load(std::memory_order_acquire)));
}

void VirtualDoc::workerLoop()
{
    while (true)
    {

        Task task;
        bool doSearch = false;
        {
            std::unique_lock<std::mutex> lk(m_taskMtx);
            // F2.2：等待条件加入搜索待办槽位——章任务队列优先（用户操作零让位），
            // 队列空且搜索待办置位时 worker 空闲执行全书搜索（run_search 内部逐章让位）
            m_taskCv.wait(lk, [this] {
                return m_stopping.load(std::memory_order_acquire) || !m_taskQueue.empty() ||
                       m_searchPending.load(std::memory_order_acquire);
            });

            if (m_stopping.load(std::memory_order_acquire))
                return;
            if (!m_taskQueue.empty()) {
                task = std::move(m_taskQueue.front());
                m_taskQueue.pop();
                m_workerBusy.store(true, std::memory_order_release);
            } else if (m_searchPending.exchange(false, std::memory_order_acq_rel)) {
                doSearch = true;
                m_workerBusy.store(true, std::memory_order_release);
            } else {
                continue;
            }
        }
        BusyGuard bg(m_workerBusy, &m_cvFinish);   // 从这里开始置忙，析构时自动清 0
        if (doSearch) {
            run_search();
            continue;
        }
        // batch10（E2）：非切换任务的幂等守卫——E2 允许 worker 忙时入队边界插入，
        // 同一边界可能重复入队（或 in-flight 任务刚补齐同一章），加载前重查，
        // 已存在直接跳过，杜绝重复块与陈旧任务。
        // B6：is_fill 走独立回填分支（槽位已存在，exists() 恒真，守卫需豁免）。
        if (task.is_fill) {
            fill_evicted(task.chapterId);
            continue;
        }
        if (!task.is_switch && exists(task.chapterId))
            continue;
        TimerOutput::Instance().start("【总耗时】");
        //OutputDebugStringA("[VirtualDod thread] 开始更新\n");
        // 1. 耗时 IO
                /* ---------- 2. 耗时 IO ---------- */

        // M4：用户切章/重排在 worker 内先清空旧章（UI 线程不再同步 clear() 等忙）
        if (task.is_switch)
            reset_chapters();



        //// ********************测试开始**********************
        //LogToFile(m_book->get_title());
        //auto start = nowUs();
        //for (int i = 0; i<m_spine.size(); i++)
        //{
        //    auto now = nowUs();
        //    if (!load_by_id(i, true))
        //    {
        //        continue;
        //    }
        //    // 2. 组装 HTML
        //    float height = 0.0f;
        //    HtmlBlock& target = m_blocks.back();


        //    std::string html = "";

        //        html += "<html>" + target.head + "<body>";
        //        for (auto& b : target.body_blocks) html += b.html;
        //        html += "</body></html>";


        //    /* ---------- 4. render ---------- */

        //    std::string css = g_globalCSS;
        //    css += ":root,body,p,li,div,h1,h2,h3,h4,h5,h6,span, ul{line-height:" + std::to_string(g_cfg.line_height) + ";}\n";

        //    m_doc = litehtml::document::createFromString(
        //        { html.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);
        //    m_doc->render(g_cfg.document_width);
        //    std::string message = std::to_string(i) + " " + "height=" + std::to_string(m_doc->height()) + " ";
        //    message += "time=" + std::to_string((nowUs() - now) / 1000) + "ms";
        //    LogToFile(message);

        //}
        //std::string total_time = "total_time=" + std::to_string((nowUs() - start) / 1000) + "ms";
        //LogToFile(total_time);
        //LogToFile(" ");
        //// ********************测试结束**********************

        if (m_stopping.load(std::memory_order_acquire)) return;
        const auto book = m_book;
        std::string txt = "=========" + (book ? book->get_title() : std::string("(no book)")) + "==========\n";
        OutputDebugStringA(txt.c_str());
        std::unique_ptr<Timer> timer = std::make_unique<Timer>("【加载耗时】");

        if (m_stopping.load(std::memory_order_acquire)) return;
        if (!load_by_id(task.chapterId, !task.insertAtFront))
        {
            // M4：加载失败不再静默丢弃任务（UI 会永久空白），改为可见占位页，
            // 后续渲染/入缓存链路照常走，至少让用户看到失败原因
            HtmlBlock block;
            block.spine_id = task.chapterId;
            BodyBlock bi;
            bi.spine_id = task.chapterId;
            bi.block_id = 0;
            bi.height = 0;
            bi.html = "<h2>本章内容加载失败</h2><p>文件损坏、内容缺失或格式不受支持。</p>";
            block.body_blocks.push_back(std::move(bi));
            std::lock_guard<std::mutex> lk(g_vdStateMtx);
            if (task.insertAtFront) m_blocks.emplace(m_blocks.begin(), std::move(block));
            else m_blocks.push_back(std::move(block));
        }
        if (m_stopping.load(std::memory_order_acquire)) return;


        // 2. 仅构建新章 HTML（分章渲染：不再全书拼接重排，O(n²) 根治）
        // 仅在锁内取 m_blocks 元素指针；worker 忙碌期间该元素不会被结构性
        // 修改（切换任务在 worker 内先 reset_chapters() 再入块），故渲染期间无需持锁。
        HtmlBlock* target = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_vdStateMtx);
            target = task.insertAtFront ? &m_blocks.front() : &m_blocks.back();
        }

        std::string html;
        {
            size_t total = 64 + target->head.size() + 32;
            for (auto& b : target->body_blocks) total += b.html.size();
            html.reserve(total);
            html += "<html>";
            html += target->head;   // 每章文档需自带 head（CSS 随章解析）
            html += "<body>";
            for (auto& b : target->body_blocks) html += b.html;
            html += "</body></html>";
        }

#ifdef SIMPLEADER_HAS_JS
        // JS 章节脚本：在排版前于 quickjs-ng 沙箱内执行，DOM 修改回写 HTML。
        // 无脚本时该函数零解析开销；脚本错误/超时不致命，继续渲染章节。
        if (g_cfg.enableJS) {
            srjs::ChapterResult jr = srjs::run_chapter_scripts(html, true);
            if (!jr.error.empty())
                VDLOG("[JS] %s\n", jr.error.c_str());
            html = std::move(jr.html);
        }
#endif

        // F2.2：搜索跳转锚点注入——JS 执行后、创建文档前（以最终 html 重数文本节点，
        // 探针核对防 PreprocessHTML/JS 漂移），命中处 <span id="srh"> 供 F_ANCHOR 定位
        if (task.is_switch)
            html = search_inject_anchor(std::move(html), task.chapterId);

        // F6 FXL：固定版式书按章 viewport meta 定渲染宽度/分页高度；某章缺 meta 时
        // 沿用上一章值（同书尺寸一致）。非 FXL 书零开销（仅一次 is_fxl 虚调用）。
        const bool book_fxl = book && book->is_fxl();
        {
            float fxl_w = 0.0f, fxl_h = 0.0f;
            if (book_fxl && fxl_parse_viewport(target->head, fxl_w, fxl_h)) {
                m_fxlVW.store(fxl_w, std::memory_order_relaxed);
                m_fxlVH.store(fxl_h, std::memory_order_relaxed);
            }
        }
        const bool fxl = book_fxl && m_fxlVW.load(std::memory_order_relaxed) > 1.0f;

        /* ---------- 4. 渲染本章 ---------- */

        std::string css = g_globalCSS;
        css += ":root,body,p,li,div,h1,h2,h3,h4,h5,h6,span, ul{line-height:" + std::to_string(g_cfg.line_height) + ";}\n";
        // QA P1-4：字号/字体覆盖按当前 g_cfg 现算。g_globalCSS 是启动快照，
        // 排版菜单/字体面板改值后不重建，烤进快照的覆盖值会"冻结"用户调节
        // （Ctrl+= 与换字体失效）；后追加的同权重 !important 规则在级联中胜出。
        if (g_cfg.body_font_override)
            css += "body,p,li,div,span,h1,h2,h3,h4,h5,h6{font-size:" +
                   std::to_string(g_cfg.font_size) + "px !important;}\n";
        if (g_cfg.body_font_family_override && !g_cfg.font_name.empty())
            css += "body,p,li,div,span{font-family:'" + g_cfg.font_name + "' !important;}\n";
        // batch10（E3）连续模式章间缝：部分书 CSS（如 kobo-android.css）带
        // html,body{height:100% !important}——分章模式下每章文档都被垫高到
        // 视口高度（短章尤甚），连续滚动时章间出现大面积空白（内容不连续）。
        // 连续模式追加 height:auto 覆盖，章高回归内容高度；分页模式保持 100%
        //（每页即视口高度，语义正确）。F6 FXL：固定版式依赖作者声明的定尺寸
        //（body height 100% + 绝对定位），覆盖会塌陷，同样跳过。
        if (!g_cfg.page_mode && !fxl)
            css += "html,body{height:auto !important;min-height:0 !important;}\n";

        {
            // 诊断（VD_DEBUG=1 → stderr；原 _fsopen("") 空文件名恒失败，已删除）
            static const bool s_dbg = [] {
                char b[8] = {};
                return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
            }();
            if (s_dbg) VDLOG("[VDW] html=%zu w=%d paged=%d\n",
                html.size(), g_cfg.document_width, g_cfg.page_mode ? 1 : 0);
        }

        timer.reset();
        TimerOutput::Instance().print();
        timer = std::make_unique<Timer>("【创建耗时】");

        auto doc = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);

        {
            static const bool s_dbg = [] {
                char b[8] = {};
                return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
            }();
            if (s_dbg) {
                if (doc)
                    VDLOG("[VDW] doc created h=%.1f children=%zu\n",
                        static_cast<float>(doc->height()),
                        doc->root() ? doc->root()->children().size() : size_t(0));
                else
                    VDLOG("[VDW] doc created FAILED\n");
            }
        }

        timer.reset();
        TimerOutput::Instance().print();
        timer = std::make_unique<Timer>("【渲染耗时】");

        // F6 FXL：按章声明的 viewport 宽渲染（doc 坐标 = 视口元数据），非 FXL 不变
        doc->render(fxl ? m_fxlVW.load(std::memory_order_relaxed)
                        : (g_cfg.page_mode ? g_cfg.page_content_w() : g_cfg.document_width));

        {
            static const bool s_dbg = [] {
                char b[8] = {};
                return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
            }();
            if (s_dbg) {
                auto root = doc->root();
                VDLOG("[VDW] doc rendered h=%.1f root(x=%.1f y=%.1f w=%.1f h=%.1f)\n",
                    static_cast<float>(doc->height()),
                    static_cast<float>(root->get_placement().x),
                    static_cast<float>(root->get_placement().y),
                    static_cast<float>(root->get_placement().width),
                    static_cast<float>(root->get_placement().height));
                // batch10 诊断：高度异常时逐层展开超高元素，定位爆炸源
                std::function<void(const litehtml::element::ptr&, int, float)> dumpHuge =
                    [&](const litehtml::element::ptr& el, int depth, float huge) {
                    if (!el || depth > 12) return;
                    for (const auto& c : el->children()) {
                        if (!c) continue;
                        const auto plc = c->get_placement();
                        const float ch = static_cast<float>(plc.height);
                        if (ch > huge) {
                            std::string id = c->get_attr("id") ? c->get_attr("id") : "";
                            std::string cls = c->get_attr("class") ? c->get_attr("class") : "";
                            VDLOG("[VDW]   huge lvl=%d tag=%s id=%s cls=%s "
                                "(x=%.1f y=%.1f w=%.1f h=%.1f)\n",
                                depth, c->get_tagName(), id.c_str(), cls.c_str(),
                                static_cast<float>(plc.x), static_cast<float>(plc.y),
                                static_cast<float>(plc.width), ch);
                            dumpHuge(c, depth + 1, huge);
                        }
                    }
                };
                const float pageH = g_cfg.page_mode ? (float)g_cfg.page_content_h() : 2000.0f;
                if (static_cast<float>(doc->height()) > pageH * 5.0f) {
                    dumpHuge(root, 0, pageH * 2.0f);
                    // 兜底：爆炸时打印 body 的计算 CSS（高度相关）与视口
                    for (const auto& c : root->children()) {
                        if (!c) continue;
                        if (strcmp(c->get_tagName(), "body") != 0) continue;
                        const auto& css = c->css();
                        const auto& hgt = css.get_height();
                        const auto& minh = css.get_min_height();
                        const auto& lh = css.line_height();
                        VDLOG("[VDW]   body css: height(val=%.1f predef=%d units=%d) "
                            "min_h(val=%.1f predef=%d units=%d) line_h(val=%.1f predef=%d units=%d) "
                            "font_size=%.1f\n",
                            (float)hgt.val(), (int)hgt.is_predefined(), (int)hgt.units(),
                            (float)minh.val(), (int)minh.is_predefined(), (int)minh.units(),
                            (float)lh.css_value.val(), (int)lh.css_value.is_predefined(), (int)lh.css_value.units(),
                            (float)css.get_font_size().value());
                    }
                    litehtml::position vp;
                    m_container->get_viewport(vp);
                    VDLOG("[VDW]   viewport w=%d h=%d\n", vp.width, vp.height);
                }
            }
        }

        /* ---------- 5. 高度记账 ---------- */

        const float h = doc->height();
        {
            std::lock_guard<std::mutex> lk(g_vdStateMtx);
            target->height = h;
        }
        // P1 分页：本章切页（在 move 前计算），随后与缓存一起入表并重建全局页表。
        // F6 FXL：分页高度用章声明的 viewport 高（固定版式一页=一屏）。
        std::vector<float> cuts;
        if (g_cfg.page_mode)
            cuts = p1_break_chapter_pages(doc.get(),
                fxl ? m_fxlVH.load(std::memory_order_relaxed)
                    : (float)g_cfg.page_content_h());
        {
            std::lock_guard<std::mutex> lk(m_taskMtx);
            if (task.insertAtFront) {
                m_doc_cache.insert(m_doc_cache.begin(), std::move(doc));
                m_doc_cache_h.insert(m_doc_cache_h.begin(), h);
                m_chapter_page_tops.insert(m_chapter_page_tops.begin(), std::move(cuts));
            } else {
                m_doc_cache.push_back(std::move(doc));
                m_doc_cache_h.push_back(h);
                m_chapter_page_tops.push_back(std::move(cuts));
            }
            rebuild_page_table();
        }
        {
            std::lock_guard<std::mutex> lk(g_vdStateMtx);
            m_height += h;
        }
        // B6：任务完成点按当前视口中心裁剪缓存窗口（先裁剪再发 adopt 消息，
        // 容器持有的被淘汰章引用随本次 adopt 释放）
        trim_cache_window();
        const float delta = task.insertAtFront ? h : 0.0f;
        timer.reset();
        TimerOutput::Instance().print();

        // V-1：标志随消息走——is_reload/has_anchor 编入 WPARAM，delta 以 float
        // 位模式编入 LPARAM。原先 worker 侧原子标志在 UI 滞后消费预取任务的
        // 排队消息时被误 exchange，真正的重排/锚点消息丢失滚动恢复。
        WPARAM flags = 0;
        if (task.is_switch)
        {
            if (task.has_anchor) flags |= EPUB_CACHE_F_ANCHOR;
            if (task.is_reload)  flags |= EPUB_CACHE_F_RELOAD;
        }

        // S-1 阶段 2：ownerTag 编入 WPARAM 高 16 位，渲染宿主据此过滤非激活实例的
        // 后台装配消息（避免后台标签 worker 的文档集污染激活视图）。
        plat::post_to_ui(g_hWnd, WM_EPUB_CACHE_UPDATED,
            vd_pack_cache_msg(m_ownerTag, flags), vd_encode_cache_delta(delta));

        // 章节预取：用户驱动的向后插入完成后，空闲预渲染下一章（链深 1，翻页感知延迟趋近于零）
        if (!task.insertAtFront && !task.is_prefetch)
        {
            const int next = target->spine_id + 1;
            bool user_pending = false;
            {
                std::lock_guard<std::mutex> lk(m_taskMtx);
                user_pending = !m_taskQueue.empty() && !m_taskQueue.front().is_prefetch;
            }
            if (!user_pending && next < static_cast<int>(m_spine.size()) && !exists(next))
            {
                std::lock_guard<std::mutex> lk(m_taskMtx);
                m_taskQueue.push({ next, false, true });
                m_taskCv.notify_one();
            }
        }
        //OutputDebugStringA("[VirtualDod thread] 更新结束\n");
    }
}

bool VirtualDoc::exists(int spine_id)
{
    std::lock_guard<std::mutex> lk(g_vdStateMtx);
    if (m_blocks.empty()) return false;
    for (const auto& b : m_blocks)
    {
        if (b.spine_id == spine_id) { return true; }
    }
    return false;
}

// UI 线程取分章文档快照（锁保护下浅拷贝，避免与 worker 的 push 竞争）
void VirtualDoc::snapshot_docs(std::vector<litehtml::document::ptr>& outDocs, std::vector<float>& outHeights)
{
    std::lock_guard<std::mutex> lk(m_taskMtx);
    outDocs = m_doc_cache;
    outHeights = m_doc_cache_h;
}



void VirtualDoc::rebuild_page_table()
{
    m_page_ch.clear();
    m_page_top.clear();
    float prefix = 0.0f;
    for (size_t i = 0; i < m_doc_cache.size(); ++i)
    {
        for (float tp : m_chapter_page_tops[i])
        {
            m_page_ch.push_back((int)i);
            m_page_top.push_back(prefix + tp);
        }
        prefix += m_doc_cache_h[i];
    }
}

int VirtualDoc::page_count()
{
    std::lock_guard<std::mutex> lk(m_taskMtx);
    return (int)m_page_top.size();
}

int VirtualDoc::paged_current_page()
{
    const float y = g_offsetY.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(m_taskMtx);
    for (int i = (int)m_page_top.size() - 1; i >= 0; --i)
        if (m_page_top[i] <= y + 0.5f) return i;
    return 0;
}

bool VirtualDoc::goto_page(int n)
{
    bool beyond_end = false;
    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        if (n < 0 || n >= (int)m_page_top.size())
        {
            // batch32 D4：翻过页表末端时也要触发下一章加载（异步入队），
            // 否则末页连按 PgDn 只能等 update_doc 的邻近度检查兜底，观感"卡死"。
            // 注意 insert_next_chapter 内部也锁 m_taskMtx，必须在释放本锁后调用。
            if (g_cfg.page_mode && n > 0) beyond_end = true;
            return false;
        }
        g_offsetY.store(m_page_top[n], std::memory_order_relaxed);
    }
    if (beyond_end) insert_next_chapter();
    if (g_cfg.page_mode)
    {
        // 页表末端/开头触发相邻章加载
        if (n >= page_count() - 1) insert_next_chapter();
        if (n <= 0) insert_prev_chapter();
    }
    return true;
}

void VirtualDoc::clear()
{
    // Prevent the UI thread from clearing chapter storage while the worker is
    // parsing/rendering into it. Also discard queued work for the old book.
    // 保留同步等待：仅用于析构与换书路径（目录跳转已改为 request_switch 入队）。
    // QA P1-2：先在锁内清队列、随即释放锁，再等 worker 空闲——worker 收尾
    // （写 doc_cache/预取入队/reset_chapters）需要 m_taskMtx，持锁等待会死锁。
    {
        std::lock_guard<std::mutex> lock(m_taskMtx);
        while (!m_taskQueue.empty()) m_taskQueue.pop();
        m_taskCv.notify_all();   // 让 sleep 中的 worker 尽快醒来取 m_stopping
    }
    // F2.2：关书/换书终止搜索并作废缓存/跳转意图——必须在忙等前置位，
    // 否则 run_search 逐章扫描期间 clear() 的 m_workerBusy 等待会挂到扫完全书
    m_searchCancel.store(true, std::memory_order_release);
    m_searchPending.store(false, std::memory_order_release);
    m_jumpSpine.store(-1, std::memory_order_release);
    m_searchPageSnap.store(false, std::memory_order_release);
    m_searchDone.store(0, std::memory_order_release);
    m_searchTotal.store(0, std::memory_order_release);
    m_searchHits.store(0, std::memory_order_release);
    m_searchRunning.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(m_searchResMtx);
        m_searchResults.clear();
    }
    {
        std::lock_guard<std::mutex> lk(m_searchReqMtx);
        m_searchCacheValid = false;
    }
    // 不再忙等自旋：直接睡在原子变量上，由 BusyGuard 析构 notify_all 唤醒。
    // 不能持 m_taskMtx 等待（worker 收尾需要它，会死锁），atomic::wait 不涉及锁。
    while (m_workerBusy.load(std::memory_order_acquire))
        m_workerBusy.wait(true, std::memory_order_acquire);

    reset_chapters();
}




