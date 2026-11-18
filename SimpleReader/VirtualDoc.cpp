#include "VirtualDoc.h"

#include <string>

#include "SimpleContainer.h"
#include "TocPanel.h"
#include "ScrollBar.h"

// ---------- 点击目录跳转 ----------
void VirtualDoc::OnTreeSelChanged(std::string href, std::string anchor)
{
    if (href.empty()) return;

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
        clear();
        insert_chapter(spine_id);

        m_isAnchor.store(m_anchor_id.empty() ? false : true);

    }
    else
    {
        if (!m_anchor_id.empty())
        {
            std::wstring cssSel = a2w(m_anchor_id);   // 转成宽字符
            // WM_APP + 3 约定为“跳转到锚点选择器”
            PostMessageW(g_hView, WM_EPUB_ANCHOR,
                reinterpret_cast<WPARAM>(_wcsdup(cssSel.c_str())), 0);
        }
    }



    /* 3. 跳转到锚点 */

        //InvalidateRect(g_hView, nullptr, true);
        //UpdateWindow(g_hWnd);
}




// 页面族导航：跳到指定 spine 块的起始位置；成功返回 true
bool VirtualDoc::jump_to_page(int spine_id)
{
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
    {
        std::lock_guard<std::mutex> lock(m_taskMtx);
        while (!m_taskQueue.empty()) m_taskQueue.pop();
    }
    m_taskCv.notify_all();
    if (m_worker.joinable()) m_worker.join();
    clear();
}



void VirtualDoc::load_book()
{
    m_book = g_book;
    m_container = g_cMain;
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

    // 2. 找到 <body ...> 和 </body>
    static const std::string_view body_tag = "<body";
    static const std::string_view body_end = "</body>";

    size_t body_open = sv.find(body_tag);
    if (body_open == std::string_view::npos) return {};

    body_open = sv.find('>', body_open);          // 跳过属性
    if (body_open == std::string_view::npos) return {};
    ++body_open;                                  // 指向 '>' 之后

    size_t body_close = sv.find(body_end, body_open);
    if (body_close == std::string_view::npos) return {};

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
    for (const auto& b : m_blocks)
    {
        if (b.spine_id == spine_id)
        {
            return b.height;
        }
    }
    return 0;
}
void VirtualDoc::reload()
{
    if (m_workerBusy) return;
    if (g_cMain) { g_cMain->clear_selection(); }
    if (m_blocks.empty())
    {
        insert_chapter(0);
    }
    else
    {
        // 1. 记录当前滚动百分比
        ScrollPosition old = get_scroll_position();
        double percent = 0.0;
        if (old.height > 0.0f)          // 旧文档高度
            m_percent = double(old.offset) / old.height;


        clear();
        insert_chapter(old.spine_id);

        m_isReloading.store(true);
    }


    // 3. 把百分比换算成新的像素值

}
bool VirtualDoc::load_by_id(int spine_id, bool isPushBack)
{
    try
    {

        std::string href = get_href_by_id(spine_id);
        if (href.empty()) return false;


        std::string html = m_book->get_string(href);
        //std::cout << html << std::endl;

        if (html.empty()) return false;


        PreprocessHTML(html);          // 可能抛异常


        auto block = get_html_block(html, spine_id);

        if (isPushBack)
            m_blocks.push_back(std::move(block));
        else
            m_blocks.emplace(m_blocks.begin(), std::move(block));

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

    if (offsetY > m_height - static_cast<float>(client_h) * 3.0f)
    {
        insert_next_chapter();

    }


    ScrollPosition p = get_scroll_position();

    g_toc->SetHighlight(p);

    std::wstring spine_info = L"总进度：" + std::to_wstring(p.spine_id + 1) + L" / " + std::to_wstring(m_spine.size());
    std::wstring offset_info = L"当前进度：" + std::to_wstring((int)p.offset) + L" / " + std::to_wstring((int)p.height);
    SetStatus(STATUSBAR_SPINE_INFO, spine_info.c_str());
    SetStatus(STATUSBAR_OFFSET_INFO, offset_info.c_str());

    auto time_string = seconds2string(g_recorder->getBookTotalTime());
    SetStatus(STATUSBAR_TOTAL_TIME, (L"阅读时长：" + time_string).c_str());
    SetStatus(STATUSBAR_FONT_NAME, (L"自定义字体：" + a2w(g_cfg.font_name)).c_str());
    SetStatus(STATUSBAR_FONT_SIZE, (L"字体大小：" + std::to_wstring(g_cfg.font_size)).c_str());
    SetStatus(STATUSBAR_LINE_HEIGHT, (L"行间距：" + std::to_wstring(g_cfg.line_height)).c_str());
    SetStatus(STATUSBAR_DOC_WIDTH, (L"文档宽度：" + std::to_wstring(g_cfg.document_width)).c_str());
    SetStatus(STATUSBAR_DOC_ZOOM, (L"文档缩放倍数：" + std::to_wstring(g_cMain->m_zoom_factor)).c_str());

    g_scrollbar->SetPosition(p.spine_id, p.height, p.offset);

}


float VirtualDoc::get_height()
{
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
        if (!m_taskQueue.empty()) return false;
        m_taskQueue.push({ id, false });
    }
    m_taskCv.notify_one();
    return false;
}

bool VirtualDoc::insert_prev_chapter()
{
    if (m_workerBusy.load(std::memory_order_relaxed)) return false;
    int id = m_blocks.empty() ? 0 : m_blocks.front().spine_id - 1;
    if (id < 0 || exists(id)) return false;

    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        if (!m_taskQueue.empty()) return false;
        m_taskQueue.push({ id, true });
    }
    m_taskCv.notify_one();
    return false;
}

bool VirtualDoc::insert_next_chapter()
{

    if (m_workerBusy.load(std::memory_order_relaxed)) return false;
    int id = m_blocks.empty() ? 0 : m_blocks.back().spine_id + 1;
    if (id >= static_cast<int>(m_spine.size()) || exists(id)) return false;


    {
        std::lock_guard<std::mutex> lk(m_taskMtx);
        if (!m_taskQueue.empty()) return false;
        m_taskQueue.push({ id, false });
    }
    m_taskCv.notify_one();
    return false;
}
void VirtualDoc::workerLoop()
{
    while (true)
    {

        Task task;
        {
            std::unique_lock<std::mutex> lk(m_taskMtx);
            m_taskCv.wait(lk, [this] {
                return m_stopping.load(std::memory_order_acquire) || !m_taskQueue.empty();
            });

            if (m_stopping.load(std::memory_order_acquire))
                return;
            if (m_taskQueue.empty())
                continue;
            task = std::move(m_taskQueue.front());
            m_taskQueue.pop();
            m_workerBusy.store(true, std::memory_order_release);
        }
        BusyGuard bg(m_workerBusy, &m_cvFinish);   // 从这里开始置忙，析构时自动清 0
        TimerOutput::Instance().start("【总耗时】");
        //OutputDebugStringA("[VirtualDod thread] 开始更新\n");
        // 1. 耗时 IO
                /* ---------- 2. 耗时 IO ---------- */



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
            continue;
        }
        if (m_stopping.load(std::memory_order_acquire)) return;


        // 2. 组装 HTML
        float height = 0.0f;
        HtmlBlock& target = task.insertAtFront ? m_blocks.front() : m_blocks.back();


        // 拼接前先 reserve 总量；head 全书一致，只注入首章一份，避免 CSS 重复解析
        std::string html;
        {
            size_t total = 64;
            for (auto& hb : m_blocks) {
                total += hb.head.size() + 32;
                for (auto& b : hb.body_blocks) total += b.html.size();
            }
            html.reserve(total);
            bool head_done = false;
            for (auto& hb : m_blocks) {
                html += "<html>";
                if (!head_done) { html += hb.head; head_done = true; }
                html += "<body>";
                for (auto& b : hb.body_blocks) html += b.html;
                html += "</body></html>";
            }
        }

        /* ---------- 4. render ---------- */

        std::string css = g_globalCSS;
        css += ":root,body,p,li,div,h1,h2,h3,h4,h5,h6,span, ul{line-height:" + std::to_string(g_cfg.line_height) + ";}\n";


        timer.reset();
        TimerOutput::Instance().print();
        timer = std::make_unique<Timer>("【创建耗时】");



        m_doc = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);

        timer.reset();
        TimerOutput::Instance().print();
        timer = std::make_unique<Timer>("【渲染耗时】");

        m_doc->render(g_cfg.document_width);



        /* ---------- 5. 计算高度 ---------- */


        height = m_doc->height() - m_height;

        target.height = height;
        m_height = m_doc->height();
        float delta = task.insertAtFront ? height : 0.0f;

        timer.reset();
        TimerOutput::Instance().print();


        PostMessage(g_hWnd, WM_EPUB_CACHE_UPDATED, 0, static_cast<LPARAM>(delta));
        //OutputDebugStringA("[VirtualDod thread] 更新结束\n");
    }
}

bool VirtualDoc::exists(int spine_id)
{
    if (m_blocks.empty()) return false;
    for (const auto& b : m_blocks)
    {
        if (b.spine_id == spine_id) { return true; }
    }
    return false;
}

void VirtualDoc::clear()
{
    // Prevent the UI thread from clearing chapter storage while the worker is
    // parsing/rendering into it. Also discard queued work for the old book.
    {
        std::unique_lock<std::mutex> lock(m_taskMtx);
        while (!m_taskQueue.empty()) m_taskQueue.pop();
        m_cvFinish.wait(lock, [this] {
            return !m_workerBusy.load(std::memory_order_acquire);
        });
    }

    m_blocks.clear();
    g_offsetY.store(0.0f, std::memory_order_relaxed);
    m_height = 0.0f;
}




