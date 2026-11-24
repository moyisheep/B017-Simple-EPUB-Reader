#include "AppBootstrap.h"

#include "AppSettings.h"
#include "TocPanel.h"
#include "VirtualDoc.h"
#include "SimpleContainer.h"
#include "ScrollBar.h"
#include "Theme.h"
#include "Lang.h"
#include "AppStates.h"
#include "Constants.h"  // g_center_offset
#include "Platform.h"   // B4：定时器/ DPI 查询走中性 plat 层

#include <wx/clipbrd.h>
#include <wx/dataobj.h>

#include <cstdarg>


// 注册 Cambria Math（常规字重，非粗非斜）
bool lunasvgRegisterCambriaMath()
{

    wchar_t fontDir[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_FONTS, nullptr, SHGFP_TYPE_CURRENT, fontDir)))
        return false;

    wchar_t fullPath[MAX_PATH]{};
    PathCombineW(fullPath, fontDir, L"cambria.ttc");   // Cambria Math 在 .ttc 里

    char utf8Path[MAX_PATH * 3]{};
    WideCharToMultiByte(CP_UTF8, 0, fullPath, -1, utf8Path, sizeof(utf8Path), nullptr, nullptr);

    // 把 Cambria Math 的 Regular face 注册为 "Cambria Math"
    return lunasvg_add_font_face_from_file("Cambria Math", false, false, utf8Path);

}



AppBootstrap::AppBootstrap() {
    //make_tooltip_backend();
    if (lunasvgRegisterCambriaMath()) { OutputDebugStringW(L"[lunasvg] 注册字体成功： Cambria Math\n"); }
    if (g_cfg.enableJS) { enableJS(); }

    if (!g_book) { g_book = std::make_unique<EPUBBook>(); }

    // S-1 阶段 2：g_vd 为激活别名，实例由 TabManager 在开书时创建；
    // 启动无标签时保持 nullptr（各消费方已有 if(g_vd) 守卫）。

    if (!g_recorder)
    {
        fs::path dbPath = documents_dir() / g_cfg.appName / "data";
        g_recorder = std::make_unique<ReadingRecorder>(dbPath);
        if (g_recorder)
        {
            auto& settings = g_recorder->m_setting_record;
            g_cfg.enableClickPreview = settings.enableClickPreview;
            g_cfg.enableEPUBFonts = settings.enableLoadEPUBFonts;
            g_cfg.enableFontRealtimePreview = settings.enableFontRealtimePreview;
            g_cfg.enableHoverPreview = settings.enableHoverPreview;
            g_cfg.enableScrollAnimation = settings.enableScrollAnimation;
            g_cfg.displayFrameRate = settings.displayFrameRate;
            g_cfg.displayScrollBar = settings.displayScrollBar;
            g_cfg.displayStatusBar = settings.displayStatusBar;
            g_cfg.displayTOC = settings.displayTOC;
            CheckAllMenuItem();
            g_globalCSS = g_cfg.enableGlobalCSS ? get_global_css() : "";
        }
    }

    if (!g_toc)
    {
        g_toc = std::make_unique<TocPanel>();
        g_toc->GetWindow(g_hToc);
        // 绑定目录点击 -> 章节跳转
        g_toc->SetOnNavigate([](const std::string& href) {
            g_vd->OnTreeSelChanged(href.c_str());
            });
    }
    if (!g_cMain) { g_cMain = std::make_unique<SimpleContainer>(10, 10, g_hView); }

    if (!g_cTooltip) { g_cTooltip = std::make_unique<SimpleContainer>(10, 10, g_hTooltip); }

    if (!g_cImage) { g_cImage = std::make_unique<SimpleContainer>(10, 10, g_hImageview); }

    if (!g_scrollbar)
    {
        g_scrollbar = std::make_unique<ScrollBarEx>();
        g_scrollbar->GetWindow(g_hViewScroll);
    }

    if (!g_cHome)
    {
        g_cHome = std::make_unique<SimpleContainer>(10, 10, g_hHomepage);
        build_homepage();   // M4-B：主页文档程序化生成（原读取 res/homepage.html 静态页）
    }

    //BuildSplashWithText();
}

AppBootstrap::~AppBootstrap() {
    // timeSetEvent 回调在独立线程触发，析构后若在途会解引用已销毁的 g_bootstrap。
    // 停定时器阻止新回调；tooltip_msg_proc 内另有判空兜底，保证已投递的消息
    // 不触碰已析构对象，且 payload 仍被正确释放。
    cancel_delayed_tooltip();
}

// ================= M4-B：主页文档程序化生成 =================
namespace {

// 上次生成时的总阅读秒数（refresh_homepage_time 用于跳过无变化重建）
int64_t g_lastHomeSeconds = -1;

// 格式化到 std::string（内部两步 vsnprintf：先量长度再写入，无固定缓冲区上限）
std::string sfmt(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    const int n = vsnprintf(nullptr, 0, fmt, ap2);
    va_end(ap2);

    std::string out;
    if (n > 0)
    {
        out.resize(static_cast<size_t>(n));
        vsnprintf(out.data(), out.size() + 1, fmt, ap);
    }
    va_end(ap);
    return out;
}

std::string cr_to_hex(const ColorRGBA8& c)
{
    char buf[16];
    sprintf_s(buf, "#%02X%02X%02X", c.r, c.g, c.b);
    return buf;
}

std::string d2d_to_hex(Color4F c)
{
    char buf[16];
    sprintf_s(buf, "#%02X%02X%02X",
        static_cast<int>(c.r * 255.0f + 0.5f),
        static_cast<int>(c.g * 255.0f + 0.5f),
        static_cast<int>(c.b * 255.0f + 0.5f));
    return buf;
}

} // namespace

// B4：首页 HTML 合成（纯字符串，不碰容器/窗口）。scale = DPI/96，字号/间距按其缩放。
static std::string compose_homepage_html(float sc)
{
    const theme::ThemeTokens& tok = theme::current();
    const std::string bg     = cr_to_hex(tok.window_bg);
    const std::string fg     = cr_to_hex(tok.text_primary);
    const std::string fg2    = cr_to_hex(tok.text_secondary);
    const std::string accent = cr_to_hex(tok.accent);
    const std::string border = cr_to_hex(tok.border);
    const std::string cardBg = d2d_to_hex(tok.content_bg);

    // 总阅读时长（[ID_READING_TIME] token 保留，与旧静态页替换机制一致）
    const int64_t seconds = g_recorder ? g_recorder->getTotalTime() : 0;
    const std::string time_txt = w2a(seconds2string(seconds));

    std::string html;
    html.reserve(4096);
    html += "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\"><style>";
    html += "*{margin:0;padding:0;box-sizing:border-box;font-family:\"Microsoft YaHei UI\",\"Segoe UI\",sans-serif;}";
    html += sfmt("body{background:%s;color:%s;line-height:1.6;min-height:100vh;"
        "display:flex;justify-content:center;align-items:flex-start;padding:%.0fpx;overflow:auto;}",
        bg.c_str(), fg.c_str(), 20.0f * sc);
    html += sfmt(".container{width:100%%;max-width:%.0fpx;background:%s;"
        "border:1px solid %s;border-radius:12px;padding:%.0fpx;margin-top:%.0fpx;}",
        760.0f * sc, cardBg.c_str(), border.c_str(), 28.0f * sc, 24.0f * sc);
    html += sfmt(".logo{font-size:%.0fpx;font-weight:700;text-align:center;color:%s;letter-spacing:1px;}",
        34.0f * sc, accent.c_str());
    html += sfmt(".subtitle{text-align:center;font-size:%.0fpx;color:%s;margin:%.0fpx 0 %.0fpx;}",
        13.0f * sc, fg2.c_str(), 4.0f * sc, 24.0f * sc);
    html += sfmt(".section{margin-bottom:%.0fpx;}", 28.0f * sc);
    html += sfmt(".section-title{font-size:%.0fpx;color:%s;margin-bottom:%.0fpx;"
        "font-weight:600;border-bottom:2px solid %s;padding-bottom:%.0fpx;}",
        20.0f * sc, fg.c_str(), 12.0f * sc, accent.c_str(), 8.0f * sc);
    html += sfmt(".instructions-list li{position:relative;padding:%.0fpx 0 %.0fpx %.0fpx;"
        "line-height:1.7;font-size:%.0fpx;color:%s;}",
        6.0f * sc, 6.0f * sc, 18.0f * sc, 15.0f * sc, fg.c_str());
    html += ".instructions-list li:before{content:\"\u2022\";position:absolute;left:0;color:";
    html += accent;
    html += ";font-weight:bold;}";
    html += "</style></head><body><div class=\"container\">";
    html += "<div class=\"logo\">" + w2a(lang::tr_or("home.title", L"Simple Reader")) + "</div>";
    html += "<div class=\"subtitle\">" + w2a(lang::tr_or("home.subtitle", L"轻量本地图书阅读器")) + "</div>";
    html += "<div class=\"section\"><h2 class=\"section-title\">"
        + w2a(lang::tr_or("home.section.time", L"总阅读时长"))
        + "</h2><ul class=\"instructions-list\"><li>[ID_READING_TIME]</li></ul></div>";
    html += "<div class=\"section\"><h2 class=\"section-title\">"
        + w2a(lang::tr_or("home.section.guide", L"如何开始阅读"))
        + "</h2><ul class=\"instructions-list\">";
    html += "<li>" + w2a(lang::tr_or("home.guide.menu",
        L"菜单栏打开 - 使用顶部菜单栏：文件 → 打开，选择 EPUB 文件")) + "</li>";
    html += "<li>" + w2a(lang::tr_or("home.guide.drag",
        L"拖放打开 - 将 EPUB 文件直接拖放到此窗口即可打开")) + "</li>";
    html += "<li>" + w2a(lang::tr_or("home.guide.assoc",
        L"双击打开 - 将 EPUB 文件关联到本程序后，直接双击文件打开")) + "</li>";
    html += "</ul></div></div></body></html>";

    boost::algorithm::replace_first(html, "[ID_READING_TIME]", time_txt);
    return html;
}

void AppBootstrap::build_homepage()
{
    if (!g_cHome || !g_hHomepage || !g_recorder) return;

    const UINT dpi = GetDpiForWindow(g_hHomepage);
    const float sc = (dpi > 0) ? dpi / 96.0f : 1.0f;
    const std::string html = compose_homepage_html(sc);

    g_cHome->m_doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 }, g_cHome.get());
    if (!g_cHome->m_doc)
    {
        OutputDebugStringA("[AppBootstrap] build_homepage doc null!\n");
        return;
    }
    if (g_cHome->width() > 0) g_cHome->m_doc->render(g_cHome->width());
    g_lastHomeSeconds = g_recorder->getTotalTime();
    if (g_hHomepage) InvalidateRect(g_hHomepage, nullptr, TRUE);
}

// B4：首页伪书——首页 HTML 作为内存单章文档进入主阅读容器（g_cMain->m_doc），
// 与书籍同一 has_doc() 管线：文本选择/复制(Ctrl+C)/查找/缩放/主题全部复用主视图能力。
// 无书兜底调用；不设置 g_states.isLoaded（首页不是书籍）。
void AppBootstrap::build_homepage_in_main()
{
    if (!g_cMain) return;

    const int dpi = plat::dpi_for_window(g_hView);
    const float sc = (dpi > 0) ? dpi / 96.0f : 1.0f;
    const std::string html = compose_homepage_html(sc);

    // 清掉上一本书/错误页的残留文档与选区，载入首页伪书单章
    g_cMain->clear_selection();
    g_cMain->m_docs.clear();
    g_cMain->m_doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 }, g_cMain.get(),
        litehtml::master_css, g_globalCSS);
    if (!g_cMain->m_doc)
    {
        OutputDebugStringA("[AppBootstrap] build_homepage_in_main doc null!\n");
        return;
    }

    // 首页整幅呈现（旧 g_hHomepage 独立窗口即全幅）：文档宽度取视口文档坐标宽
    // （物理客户宽 / zoom*dpi_s），g_center_offset 归 0——首页无书籍内容列居中。
    int width = g_cfg.document_width > 0 ? g_cfg.document_width : 600;
    if (g_hView && IsWindow(g_hView))
    {
        RECT rc{};
        GetClientRect(g_hView, &rc);
        if (rc.right > 0)
        {
            const float k = g_cMain->m_zoom_factor * g_cMain->dc_dpi_scale();
            width = static_cast<int>(std::max(300.0f, rc.right / std::max(k, 0.1f)));
        }
    }
    g_center_offset = 0;
    g_cMain->m_doc->render(width);
    g_cMain->resize(width, g_cMain->height() > 0 ? g_cMain->height() : 600);

    g_states.homeActive = true;
    g_states.isLoaded = false;
    g_offsetY.store(0.0f, std::memory_order_relaxed);
    g_velocity.store(0.0f, std::memory_order_relaxed);
    if (g_hView) InvalidateRect(g_hView, nullptr, TRUE);
}

void AppBootstrap::refresh_homepage_time()
{
    // 仅主页可见（无书）时刷新总时长；时长未变化跳过重建。
    // B4：首页伪书在主视图时走 build_homepage_in_main 重建；旧 g_cHome 路径保留兜底。
    if (!g_recorder) return;
    if (g_states.isLoaded) return;
    const int64_t seconds = g_recorder->getTotalTime();
    if (seconds == g_lastHomeSeconds) return;
    g_lastHomeSeconds = seconds;
    if (g_states.homeActive) build_homepage_in_main();
    else build_homepage();
}




void AppBootstrap::enableJS()
{
    //if (!m_jsrt) m_jsrt = std::make_unique<js_runtime>(g_doc.get());
    //if (!m_jsrt->switch_engine("duktape"))
    //    OutputDebugStringA("[Duktape] Duktape init failed\n");
    //else {
    //    OutputDebugStringA("[Duktape] Duktape init OK\n");
    //    m_jsrt->set_logger(OutputDebugStringA);
    //    m_jsrt->eval("console.log('hello from duktape\n');");
    //}
}

void AppBootstrap::disableJS()
{
    //m_jsrt.reset();   // 直接销毁即可，js_runtime 会负责 shutdown
}

void AppBootstrap::run_pending_scripts()
{
    //    if (!m_jsrt) return;          // 没有 JS 引擎就跳过
    //    for (const auto& script : m_pending_scripts)
    //    {
    //        litehtml::string code;
    //        script.el->get_text(code);  // 取出 <script> 里的纯文本
    //        if (!code.empty())
    //            m_jsrt->eval(code, "<script>");  // 交给 QuickJS / Duktape / V8
    //    }
    //    m_pending_scripts.clear();    // 执行完清空
}

void AppBootstrap::bind_host_objects()
{
    //if (!m_jsrt) return;
   // m_jsrt->bind_document(g_doc.get());   // js_runtime 内部会转发到当前引擎
}





/* ---------- 实现 ---------- */

std::string AppBootstrap::extract_anchor(const char* href)
{
    if (!href) return "";
    const char* p = std::strrchr(href, '#');
    return p ? (p + 1) : "";

}
litehtml::element::ptr AppBootstrap::find_link_in_chain(litehtml::element::ptr start)
{
    for (auto cur = start; cur; cur = cur->parent())
    {
        const char* tag = cur->get_tagName();
        if (std::strcmp(tag, "p") == 0) break;
        if (std::strcmp(tag, "a") == 0) return cur;
    }
    return nullptr;
}

bool AppBootstrap::skip_attr(const std::string& val)
{
    if (val.empty()) return true;
    if (val == "0")  return true;
    return std::all_of(val.begin(), val.end(),
        [](unsigned char c) { return std::isspace(c); });
}

std::string AppBootstrap::get_html(litehtml::element::ptr el)
{
    if (!el) return "";
    std::string out;
    out += "<";
    out += el->get_tagName();

    // 常见属性名，按需增删
    static const char* attr_names[] = {
        "id","class","style","title","alt","href","src","type","name","value"
    };

    for (const char* name : attr_names)
    {
        const char* val = el->get_attr(name);
        if (val && !skip_attr(val))
        {
            out += " ";
            out += name;
            out += "=\"";
            out += val;
            out += "\"";
        }
    }

    out += ">";

    for (auto child : el->children())
    {
        if (child->is_text())
        {
            std::string txt;
            child->get_text(txt);
            out += txt;
        }
        else
        {
            out += get_html(child);
        }
    }

    out += "</";
    out += el->get_tagName();
    out += ">";
    return out;
}


// 从一段 HTML 中提取第一个 <img> 的 outerHTML；没有则返回空串
static std::string extract_first_img(const std::string& html)
{
    GumboOutput* out = gumbo_parse(html.c_str());
    std::string result;

    // 深度优先找 <img>
    std::function<void(const GumboNode*)> dfs = [&](const GumboNode* node)
    {
        if (!result.empty()) return;           // 已找到
        if (node->type != GUMBO_NODE_ELEMENT) return;

        const GumboElement& elem = node->v.element;
        if (elem.tag == GUMBO_TAG_IMG)
        {
            gumbo_serialize(node, result);
            return;
        }
        for (unsigned int i = 0; i < elem.children.length; ++i)
            dfs(static_cast<GumboNode*>(elem.children.data[i]));
    };
    dfs(out->root);

    gumbo_destroy_output(&kGumboDefaultOptions, out);
    return result;
}
// 3. 核心函数：用 select_one 找 id，再向上找 <p>
std::string AppBootstrap::html_of_anchor_paragraph(litehtml::document* doc, const std::string& anchorId)
{
    if (anchorId.empty()) return "";
    // 构造 CSS 选择器
    std::string sel = "[id=\"" + anchorId + "\"]";
    //std::string sel = "#" + anchorId;
    auto target = doc->root()->select_one(sel);
    if (!target) return "";

    // 向上找最近的 <p>
    auto p = target;
    while (p)
    {
        if (std::strcmp(p->get_tagName(), "figure") == 0 || std::strcmp(p->get_tagName(), "img") == 0) { break; }
        const char* cls = p->get_attr("class");
        if (!cls ||
            (std::strcmp(cls, "duokan-footnote-item") != 0 &&
                std::strcmp(cls, "fig") != 0 &&
                std::strcmp(cls, "figimage") != 0 &&
                std::strcmp(cls, "figure") != 0 &&
                std::strcmp(cls, "reflist") != 0 &&
                std::strcmp(cls, "illustype_image") != 0))
        {
            p = p->parent();
        }
        else
        {
            break;          // 找到目标 class
        }
    }

    if (!p) return "";          // 兜底：直接返回自身

    std::string inner = get_html(p);

    // 用 gumbo 处理
    std::string imgOnly = extract_first_img(inner);
    if (!imgOnly.empty())
    {
        return "<style>img{display:block;width:100%;height:auto;}a{color:#3182ce;text-decoration:none;} </style>" + imgOnly;
    }
    else
    {
        return "<style>img{display:block;width:100%;height:auto;}a{color:#3182ce;text-decoration:none;} </style>" + inner;
    }
}


std::string AppBootstrap::get_html_of_image(litehtml::element::ptr start)
{
    if (!start || std::strcmp(start->get_tagName(), "img") != 0) { return ""; }
    std::string inner = get_html(start);
    return "<style>img{display:block;width:100%;height:auto;}</style>" + inner;

}
void AppBootstrap::show_imageview(const litehtml::element::ptr& el)
{
    std::string html = get_html_of_image(el);
    if (html.empty()) { return; }
    POINT pt;
    GetCursorPos(&pt);   // pt.x, pt.y 为屏幕坐标
    //ScreenToClient(g_hView, &pt);   // 现在 pt.x, pt.y 是相对于窗口客户区的坐标


    g_cImage->m_doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 }, g_cImage.get());
    int width = g_cfg.tooltip_width;
    g_cImage->m_doc->render(width);

    int height = g_cImage->m_doc->height();
    auto tip_x = pt.x - width / 2;
    auto tip_y = pt.y - height / 2;



    DWORD style = GetWindowLong(g_hImageview, GWL_STYLE);
    DWORD exStyle = GetWindowLong(g_hImageview, GWL_EXSTYLE);
    UINT dpi = GetDpiForWindow(g_hImageview);
    RECT r{ 0, 0, width, height };
    AdjustWindowRectExForDpi(&r, style, FALSE, exStyle, dpi);
    g_cImage->resize(width, height);
    SetWindowPos(g_hImageview, HWND_TOPMOST,
        tip_x, tip_y,
        r.right - r.left, r.bottom - r.top,
        SWP_SHOWWINDOW | SWP_NOACTIVATE);

    g_imageviewRenderW = width;

    InvalidateRect(g_hImageview, nullptr, true);
}
void AppBootstrap::show_tooltip(const std::string txt, int width)
{
    auto html = txt;
    //OutputDebugStringA(("[show_tooltip] " + std::to_string(x) + " " + std::to_string(y) + "\n").c_str());
    if (html.empty()) { return; }

    //if (g_vd && !g_vd->m_blocks.empty())
    //{
    //    html = "<html>" + g_vd->m_blocks.back().head + "<body>" + html + "</body></html>";
    //}
    POINT pt;
    GetCursorPos(&pt);




    g_cTooltip->m_doc = litehtml::document::createFromString(
        { html.c_str(), litehtml::encoding::utf_8 }, g_cTooltip.get());

    g_cTooltip->m_doc->render(width);
    int height = g_cTooltip->m_doc->height();


    int tip_x = pt.x - width / 2;
    int tip_y = pt.y - height - 20;
    if (tip_y < 0) { tip_y = pt.y + 20; }
    DWORD style = GetWindowLong(g_hTooltip, GWL_STYLE);
    DWORD exStyle = GetWindowLong(g_hTooltip, GWL_EXSTYLE);
    UINT dpi = GetDpiForWindow(g_hTooltip);
    RECT r{ 0, 0, width, height };
    AdjustWindowRectExForDpi(&r, style, FALSE, exStyle, dpi);
    g_cTooltip->resize(width, height);
    SetWindowPos(g_hTooltip, HWND_TOPMOST,
        tip_x, tip_y,
        r.right - r.left, r.bottom - r.top,
        SWP_SHOWWINDOW | SWP_NOACTIVATE);



    InvalidateRect(g_hTooltip, nullptr, true);

}
void AppBootstrap::hide_imageview()
{

    if (g_hImageview && IsWindowVisible(g_hImageview))
    {
        ShowWindow(g_hImageview, SW_HIDE);
        if (g_cImage && g_cImage->m_doc)
        {
            g_cImage->m_doc.reset();
        }

    }
}
void AppBootstrap::hide_tooltip()
{

    if (g_hTooltip && IsWindowVisible(g_hTooltip))
    {
        ShowWindow(g_hTooltip, SW_HIDE);

    }
}



// 把单个 element 序列化成 HTML
static void element_to_html(const litehtml::element::ptr& el,
    std::string& out)
{
    if (!el) return;

    if (el->is_text())
    {
        // 文本节点
        std::string txt;
        el->get_text(txt);
        out += txt;
        return;
    }

    // 开始标签
    out += "<";
    out += el->get_tagName();

    // 属性
    auto attrs = el->dump_get_attrs();
    for (const auto& [name, val] : attrs)
    {
        out += " " + name + "=\"" + val + "\"";
    }

    if (el->children().empty())
    {
        // 自闭合
        out += " />";
    }
    else
    {
        out += ">";

        // 子节点
        for (const auto& child : el->children())
            element_to_html(child, out);

        // 结束标签
        out += "</";
        out += el->get_tagName();
        out += ">";
    }
}

// 根据锚点 id 返回对应元素的 HTML
std::string AppBootstrap::get_anchor_html(litehtml::document* doc,
    const std::string& anchor)
{
    if (!doc || anchor.empty()) return {};

    litehtml::element::ptr root = doc->root();
    if (!root) return {};

    litehtml::element::ptr el =
        root->select_one(("#" + anchor).c_str());
    if (!el) return {};

    std::string html;
    element_to_html(el, html);
    return html;
}






// ---------- P0-3：tooltip 展示封送回 UI 线程 ----------
// D2D factory 以 SINGLE_THREADED 创建，且 g_cTooltip->m_doc 与 TooltipProc 的 WM_PAINT 无同步；
// mm 定时器线程严禁直接解析 HTML / 排版 / ResizeBuffers。这里用一个消息窗口把工作封送回
// UI 线程：定时器回调只 PostMessage，payload 由消息接收方（UI 线程）释放。
static const UINT WM_APP_SHOW_TOOLTIP = WM_APP + 0x7A3;   // AppBootstrap 私有消息
static HWND g_hTooltipMsgWnd = nullptr;                   // UI 线程消息窗口（只增不删）

static LRESULT CALLBACK tooltip_msg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_APP_SHOW_TOOLTIP && lp)
    {
        auto* t = reinterpret_cast<AppBootstrap::TooltipPayload*>(lp);
        // 宿主可能已析构（退出/换书路径）：判空后仍要释放 payload
        if (g_bootstrap) g_bootstrap->show_tooltip(std::move(t->html), t->width);
        delete t;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND ensure_tooltip_msg_wnd()
{
    if (g_hTooltipMsgWnd && IsWindow(g_hTooltipMsgWnd)) return g_hTooltipMsgWnd;

    static const wchar_t CLASS_NAME[] = L"SimpleReader_BootstrapMsg";
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = tooltip_msg_proc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.lpszClassName = CLASS_NAME;
    RegisterClassExW(&wc);   // 重复注册会失败，忽略

    g_hTooltipMsgWnd = CreateWindowExW(0, CLASS_NAME, L"", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, GetModuleHandle(nullptr), nullptr);
    if (!g_hTooltipMsgWnd)
        OutputDebugStringA("[AppBootstrap] tooltip message window create failed\n");
    return g_hTooltipMsgWnd;
}

// B4：tooltip 延迟定时器经 plat::start_precise_timer 注册（中性句柄 uintptr_t）；
// 回调仍只 PostMessage 封送回 UI 线程，不触碰 D2D/litehtml。
static void tooltip_timer_cb(void* ctx)
{
    auto* t = reinterpret_cast<AppBootstrap::TooltipPayload*>(ctx);
    if (!PostMessageW(g_hTooltipMsgWnd, WM_APP_SHOW_TOOLTIP, 0,
        reinterpret_cast<LPARAM>(t)))
        delete t;   // 投递失败就地释放，避免泄漏
}

void AppBootstrap::delayed_show_tooltip(std::string txt, unsigned width, unsigned delayMs)
{
    if (m_tooltipTimer)
    {
        plat::stop_precise_timer(m_tooltipTimer);
        m_tooltipTimer = 0;
    }

    auto* p = new TooltipPayload{ std::move(txt), width };
    HWND msgWnd = ensure_tooltip_msg_wnd();
    if (!msgWnd) { delete p; return; }   // 无 UI 线程接收窗口，就地释放避免泄漏

    m_tooltipTimer = plat::start_precise_timer(
        delayMs, false, &tooltip_timer_cb, p);
    if (!m_tooltipTimer) { delete p; }   // 定时器创建失败，payload 无人接收
}

void AppBootstrap::cancel_delayed_tooltip()
{
    if (m_tooltipTimer)
    {
        plat::stop_precise_timer(m_tooltipTimer);
        m_tooltipTimer = 0;
    }
    hide_tooltip();   // 立即隐藏已显示的 tooltip
}



void AppBootstrap::copy_to_clipboard(HWND /*hwnd*/, std::wstring txt)
{
    if (txt.empty()) return;

    // B3 #38：剪贴板写入改 wxTheClipboard + wxTextDataObject；hwnd 参数保留兼容签名
    // （命中判定 IsMouseOverWindow 仍基于原生面板 HWND，面板迁移随 B5）。
    if (wxTheClipboard->Open()) {
        wxTheClipboard->SetData(new wxTextDataObject(wxString(txt.c_str(), txt.size())));
        wxTheClipboard->Close();
    }
}


