#include "HtmlBook.h"
#include <string_view>

#include <cstdlib>
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "TextUtil.h"
#include "WordCount.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <mutex>
#include <cstring>

// ==================== 内部实现 ====================

namespace {

    // 单个本地资源读取上限（安全防线，保留）；HTML 主文档整文件大小上限已按
    // 按需加载口径取消：任意大小 HTML 都可打开，大文档走分块（html_chunks）惰性取块。
    constexpr size_t HTML_MAX_RES = 64ull * 1024 * 1024;    // 单个资源上限

    // 提取 <title>…</title> 内的纯文本（去内嵌标签），失败返回空
    std::string extract_title(const std::string& html) {
        const size_t p = html.find("<title");
        if (p == std::string::npos) return {};
        const size_t gt = html.find('>', p);
        if (gt == std::string::npos) return {};
        const size_t e = html.find("</title", gt);
        if (e == std::string::npos || e <= gt + 1) return {};
        std::string t = html.substr(gt + 1, e - gt - 1);
        // 去内嵌标签（罕见）
        std::string out;
        bool in_tag = false;
        for (char c : t) {
            if (c == '<') in_tag = true;
            else if (c == '>') in_tag = false;
            else if (!in_tag) out += c;
        }
        return bookutil::trim_str(out);
    }

    // 从标签原文中提取 href="..." / href='...' 的值
    bool extract_href(const std::string& tag, std::string& out) {
        const std::string low = bookutil::ascii_lower(tag);
        const size_t h = low.find("href");
        if (h == std::string::npos) return false;
        const size_t eq = tag.find('=', h);
        if (eq == std::string::npos) return false;
        size_t i = eq + 1;
        while (i < tag.size() && (tag[i] == ' ' || tag[i] == '\t')) ++i;
        if (i >= tag.size()) return false;
        const char q = tag[i];
        if (q == '"' || q == '\'') {
            const size_t e = tag.find(q, i + 1);
            if (e == std::string::npos) return false;
            out = tag.substr(i + 1, e - i - 1);
            return true;
        }
        // 无引号：取到空白或结束
        size_t e = i;
        while (e < tag.size() && tag[e] != ' ' && tag[e] != '\t' && tag[e] != '>') ++e;
        out = tag.substr(i, e - i);
        return true;
    }

    // 收集 <link rel=stylesheet href=...>
    void collect_css_links(const std::string& html, std::vector<std::string>& out) {
        size_t p = 0;
        while ((p = html.find("<link", p)) != std::string::npos) {
            const size_t gt = html.find('>', p);
            if (gt == std::string::npos) break;
            const std::string tag = html.substr(p, gt - p);
            const std::string low = bookutil::ascii_lower(tag);
            if (low.find("stylesheet") != std::string::npos) {
                std::string href;
                if (extract_href(tag, href) && !href.empty())
                    out.push_back(href);
            }
            p = gt + 1;
        }
    }


    // ---- 标题树（Markdown/HTML 目录）----
    // 从 body 里收集 <h1>..<h6>：记录标签起点、层级与纯文本。只做标签级扫描，
    // 不引入 HTML 解析器（Gumbo 由 WordCount 侧持有，公共头不泄漏第三方宏）。
    struct HtmlHeading {
        size_t off = 0;
        int level = 1;
        std::string text;
    };

    void decode_html_entities(std::string& s) {
        struct Ent { const char* from; const char* to; };
        static const Ent kEnts[] = {
            { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" },
            { "&#39;", "'" }, { "&apos;", "'" }, { "&nbsp;", " " }, { "&mdash;", "-" },
            { "&ndash;", "-" }, { "&hellip;", "â¦" },
        };
        for (const auto& e : kEnts) {
            size_t p = 0;
            const size_t n = std::strlen(e.from);
            while ((p = s.find(e.from, p)) != std::string::npos) {
                s.replace(p, n, e.to);
                p += std::strlen(e.to);
            }
        }
    }

    // 去掉内嵌标签并解码实体，得到标题纯文本
    std::string heading_text(std::string_view inner) {
        std::string out;
        out.reserve(inner.size());
        bool in_tag = false;
        for (char c : inner) {
            if (c == '<') in_tag = true;
            else if (c == '>') in_tag = false;
            else if (!in_tag) out += c;
        }
        decode_html_entities(out);
        return bookutil::utf8_clip(bookutil::trim_str(out), 60);
    }

    // 收集标题。上限只是**防爆**（畸形文档），不再是功能截断：真书 8.9 万个标题
    // 必须全部进目录，否则用户看到的是「目录没了」而不是「加载慢」。
    // 真撞上限时置 hitCap，由上层显式提示「仅显示前 N 条」。
    constexpr size_t kMaxHeadings = 200000;
    // 诊断旋钮（A/B 用）：SR_TOC_HEADING_LIMIT=2000 可复现「上限 2000」的旧行为，
    // 让同一个二进制对同一本书跑「2 000 条 vs 全部」两组，避免拿两个二进制比时间。
    size_t heading_cap() {
        static const size_t cached = [] {
            const char* env = std::getenv("SR_TOC_HEADING_LIMIT");
            if (!env || !*env) return kMaxHeadings;
            const long v = std::strtol(env, nullptr, 10);
            if (v < 100) return kMaxHeadings;
            return static_cast<size_t>(std::min<long>(v, static_cast<long>(kMaxHeadings)));
        }();
        return cached;
    }

    void collect_headings(std::string_view body, std::vector<HtmlHeading>& out,
                          bool* hitCap) {
        if (hitCap) *hitCap = false;
        const size_t kMaxHeadings = heading_cap();
        size_t p = 0;
        while (p + 3 < body.size() && out.size() < kMaxHeadings) {
            const size_t h = body.find("<h", p);
            if (h == std::string::npos) break;
            p = h + 2;
            if (p >= body.size()) break;
            const char d = body[p];
            if (d < '1' || d > '6') continue;          // 不是 h1..h6
            const size_t level = static_cast<size_t>(d - '0');
            ++p;
            if (p >= body.size()) break;
            if (body[p] != '>' && body[p] != ' ' && body[p] != '\t') continue;
            const size_t gt = body.find('>', p);
            if (gt == std::string::npos) break;
            const std::string close = "</h" + std::to_string(level);
            const size_t ce = body.find(close, gt + 1);
            if (ce == std::string::npos) { p = gt + 1; continue; }
            HtmlHeading hd;
            hd.off = h;
            hd.level = static_cast<int>(level);
            hd.text = heading_text(body.substr(gt + 1, ce - gt - 1));
            if (!hd.text.empty()) out.push_back(std::move(hd));
            p = ce + close.size();
        }
        // 走到上限说明后面还有标题没进来：这是「被截断」，不是「就这么多」。
        if (hitCap && out.size() >= kMaxHeadings) *hitCap = true;
    }
} // anonymous namespace

// ==================== Impl ====================

struct HtmlBook::Impl {
    std::string book_path;
    std::string current_dir;
    std::string title;
    std::string html;
    OCFPackage package;
    std::vector<OCFRef> spine;
    std::vector<std::string> html_chunks;   // 大文档分块（>#thr 时启用，#cN 取块）
    std::vector<std::string> chunk_titles;  // 每块章名（块起点的小节标题，回退书名）
    // 标题收集撞上限（目录被截断）——上层据此显示「仅显示前 N 条」，不静默。
    bool headings_truncated = false;
    // B6：最近一次 load 失败类别与可展示文案（成功后清空）。
    std::string error;
    LoadErrorKind error_kind = LoadErrorKind::None;
    // 字数惰性统计（首次 get_total_words 计算后缓存）
    size_t total_words = 0;
    bool words_computed = false;
    // 文档代次：clear()/load_from_html() 各自自增。字数统计在锁外跑，回填前比对
    // 代次，防止「统计进行中换书」把上一本的词数写进新文档的缓存。
    unsigned doc_serial = 0;
    // load_from_html() 成功置位；clear()/load 失败复位。format_info() 据此拒绝
    // 在未成功 load 的实例上拼装派生数据，避免返回"看似有效"的默认信息。
    bool loaded = false;
    // 脚本标记：分块成功后会释放整册 html（见 load_from_html 末尾），此后
    // format_info()/has_script() 无法再扫全文，故加载时算一次并存下。
    bool script_found = false;
    // 文档里确有 <title>（title 回退文件名不算元数据）。
    bool has_title_meta = false;
    // 线程安全（debt-s2 P1-5）：UI 线程查询与 worker 线程加载/取块可能并发访问
    // 同一实例；递归锁允许 load() 持锁后调用 clear()/set_paths()/load_from_html()。
    std::recursive_mutex mtx;

    void clear() {
        book_path.clear();
        current_dir.clear();
        title.clear();
        html.clear();
        html.shrink_to_fit();
        html_chunks.clear();
        html_chunks.shrink_to_fit();
        chunk_titles.clear();
        chunk_titles.shrink_to_fit();
        package = OCFPackage();
        spine.clear();
        headings_truncated = false;
        script_found = false;
        has_title_meta = false;
        error.clear();
        error_kind = LoadErrorKind::None;
        total_words = 0;
        words_computed = false;
        ++doc_serial;
        loaded = false;
    }
};

HtmlBook::HtmlBook() : impl(std::make_unique<Impl>()) {}
HtmlBook::~HtmlBook() = default;

// ==================== 加载 ====================

bool HtmlBook::load(const bookio::Source& source) {
    if (!source.has_path() && !source.has_memory()) {
        impl->error = "Book 来源为空（既无路径也无内存缓冲）";
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    // 内存来源：name_hint 只用于扩展名兜底；不解析外部子资源（无同名目录基址）。
    const std::string path = source.has_path() ? source.path() : source.name_hint();
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    clear();
    if (path.empty() && !source.has_memory()) {
        impl->error = "文件路径为空";
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存
    set_paths(path8);

    std::vector<uint8_t> raw;
    if (source.has_memory()) {
        // 内存来源：不落盘（模糊测试/安全回归主通道）。
        raw.assign(source.data(), source.data() + source.size());
    } else {
        std::ifstream f(bookutil::os_path(path8), std::ios::binary | std::ios::ate);   // Win=宽路径 / POSIX=UTF-8 字节透传
        if (!f) {
            impl->error = "无法打开 HTML 文件（不存在或没有读取权限）：" + path8;
            impl->error_kind = LoadErrorKind::NotFound;
            return false;
        }
        const std::streamsize sz = f.tellg();
        if (sz < 0) {   // 整文件大小上限已取消（按需加载口径）；读取仍按实际大小分配
            impl->error = "无法读取文件大小（文件可能被占用或读取失败）";
            impl->error_kind = LoadErrorKind::Io;
            return false;
        }
        f.seekg(0, std::ios::beg);
        raw.resize(static_cast<size_t>(sz));
        if (sz > 0 && !f.read(reinterpret_cast<char*>(raw.data()), sz)) {
            impl->error = "读取 HTML 文件内容失败（IO 错误）";
            impl->error_kind = LoadErrorKind::Io;
            return false;
        }
    }

    std::string html;
    if (!bookutil::detect_and_convert(raw, html)) {
        impl->error = "HTML 文本编码无法识别（UTF-8/UTF-16/本地代码页均转换失败）";
        impl->error_kind = LoadErrorKind::Unsupported;
        return false;
    }

    openstage::mark_unpacked();   // 解包段：文件已读入 + 编码转换完成，以下进入 HTML 解析
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    return load_from_html(std::move(html), name);
}

void HtmlBook::set_paths(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    impl->book_path = path;
    const size_t slash = path.find_last_of("/\\");
    impl->current_dir = (slash != std::string::npos)
        ? path.substr(0, slash + 1) : "./";
}

std::string HtmlBook::get_error() {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    return impl->error;
}

LoadErrorKind HtmlBook::load_error_kind() const {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    return impl->error_kind;
}

void HtmlBook::set_error(std::string message, LoadErrorKind kind) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    impl->error = std::move(message);
    impl->error_kind = kind;
}

// 由内存中的 UTF-8 HTML 构建（要求 book_path/current_dir 已设置）
bool HtmlBook::load_from_html(std::string html_utf8, const std::string& display_name) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    impl->html = std::move(html_utf8);
    // 新文档接管：字数缓存与在途统计（比代次）一并作废。
    impl->total_words = 0;
    impl->words_computed = false;
    ++impl->doc_serial;
    if (impl->html.empty()) {
        impl->error = "文档内容为空";
        impl->error_kind = LoadErrorKind::Corrupt;
        return false;
    }

    // 无 <body 的片段（如以 <span>/<h1> 开头的 HTML 片段文件）包一层完整文档壳，
    // 使下游 body 提取与大文档分块路径统一可用（否则整册渲染为空白）。
    // 判定用原地的大小写不敏感查找：早先的实现为比较而把整份 HTML 拷一份再逐字符
    // 小写（21 MB 文档 = 25 MB 冷分配 + 2400 万次 tolower，在带大堆的 GUI 进程里
    // 实测 1.6 s，占开书近 40%）。
    {
        if (bookutil::ascii_find_ci(impl->html, "<body") == std::string::npos) {
            impl->html = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body>"
                       + impl->html + "</body></html>";
        }
    }

    // 脚本标记：全文扫一次，结果给 format_info()/has_script() 复用（分块后整册不再保留）。
    impl->script_found = impl->html.find("<script") != std::string::npos ||
                         impl->html.find("<SCRIPT") != std::string::npos;

    // 标题：<title> 回退 display_name（去扩展名）
    impl->title = extract_title(impl->html);
    impl->has_title_meta = !impl->title.empty();
    if (impl->title.empty()) {
        std::string name = display_name;
        const size_t ps = name.find_last_of("/\\");
        if (ps != std::string::npos) name = name.substr(ps + 1);
        const size_t dot = name.find_last_of('.');
        if (dot != std::string::npos && dot > 0) name = name.substr(0, dot);
        impl->title = name;
    }

    // OCF：主文档 + 本地 CSS；spine 单项 "#doc"
    impl->package.rootfile = impl->book_path;
    impl->package.opf_dir = impl->current_dir;
    impl->package.version = "HTML";
    impl->package.meta["dc:title"] = impl->title;

    OCFItem main_item;
    main_item.id = "html_main";
    main_item.href = display_name;
    main_item.media_type = "text/html";
    impl->package.manifest.push_back(main_item);

    std::vector<std::string> css_links;
    collect_css_links(impl->html, css_links);
    int css_no = 0;
    for (const auto& href : css_links) {
        OCFItem it;
        it.id = "css" + std::to_string(++css_no);
        it.href = href;
        it.media_type = "text/css";
        impl->package.manifest.push_back(it);
    }

    // 大文档分块（Markdown/HTML 共用）：按块级标签边界切 ~256KB；h1/h2 另作
    // 「小节切点」（已积累 ≥2KB 即切），使目录能定位到小节而不是整册开头。
    impl->html_chunks.clear();
    impl->chunk_titles.clear();
    std::vector<HtmlHeading> headings;
    std::vector<size_t> chunk_starts;     // 每块在 body 内的起点（升序，含 0）
    {
        // 视图而非副本：整册 body 曾被 substr 复制一份（21 MB 文档 = +21 MB 峰值），
        // 而下面的扫描/切块只需要读，不需要所有权。
        const std::string_view doc = impl->html;
        const size_t bs = doc.find("<body");
        size_t body_start = std::string::npos;
        if (bs != std::string::npos) {
            const size_t gt = doc.find('>', bs);
            if (gt != std::string::npos) body_start = gt + 1;
        }
        const size_t body_end = doc.rfind("</body>");
        if (body_start != std::string::npos && body_end != std::string::npos &&
            body_start < body_end) {
            const std::string head_part(doc.substr(0, body_start));
            const std::string_view body = doc.substr(body_start, body_end - body_start);
            collect_headings(body, headings, &impl->headings_truncated);
            size_t section_count = 0;
            for (const auto& h : headings) if (h.level <= 2) ++section_count;
            const bool split = doc.size() > 512 * 1024 ||
                               (section_count >= 2 && doc.size() > 32 * 1024);
            if (split) {
                struct CutPt { size_t pos; bool section; };
                // 单遍扫描切点：原来对 10 个标签各做一次全串 find（21 MB 正文上
                // 271 040 个候选点、约 250 ms 外加一次排序），改成一遍扫描就地按
                // 位置升序产出，再与标题点线性归并。
                std::vector<CutPt> pts;
                {
                    size_t q = body.find('<');
                    while (q != std::string::npos && q + 2 < body.size()) {
                        const char c1 = body[q + 1];
                        bool hit = false;
                        if (c1 == 'h') {
                            const char c2 = body[q + 2];
                            hit = (c2 == '1' || c2 == '2' || c2 == '3');
                        } else if (c1 == 'd') {
                            hit = body.compare(q, 4, "<div") == 0;
                        } else if (c1 == 'p') {
                            const char c2 = body[q + 2];
                            hit = (c2 == '>' || c2 == ' ') ||
                                  body.compare(q, 4, "<pre") == 0;
                        } else if (c1 == 't') {
                            hit = body.compare(q, 6, "<table") == 0;
                        } else if (c1 == 'u') {
                            hit = body.compare(q, 3, "<ul") == 0;
                        } else if (c1 == 'o') {
                            hit = body.compare(q, 3, "<ol") == 0;
                        }
                        if (hit) pts.push_back({ q, false });
                        q = body.find('<', q + 1);
                    }
                }
                // 与标题点（h1/h2，升序）线性归并，同位置合并为 section。
                std::vector<CutPt> merged;
                merged.reserve(pts.size() + headings.size());
                {
                    size_t i = 0;
                    size_t hj = 0;
                    while (i < pts.size() || hj < headings.size()) {
                        while (hj < headings.size() && headings[hj].level > 2) ++hj;
                        const size_t hpos = hj < headings.size() ? headings[hj].off : SIZE_MAX;
                        const size_t ppos = i < pts.size() ? pts[i].pos : SIZE_MAX;
                        if (ppos < hpos) {
                            merged.push_back(pts[i++]);
                        } else if (hpos < ppos) {
                            merged.push_back({ hpos, true });
                            ++hj;
                        } else {
                            merged.push_back({ hpos, true });
                            ++i;
                            ++hj;
                        }
                    }
                }
                // 不再经 chunk_bodies 中转：原来 body.substr → chunk_bodies → html_chunks
                // 是同一段字节的三次拷贝，这里按下标区间直接拼进目标字符串（每块只拷一次）。
                static constexpr char kChunkTail[] = "</body></html>";
                auto push_chunk = [&](size_t from, size_t upto) {
                    std::string& dst = impl->html_chunks.emplace_back();
                    const size_t len = upto - from;
                    dst.reserve(head_part.size() + len + sizeof(kChunkTail) - 1);
                    dst.append(head_part);
                    if (len) dst.append(body.data() + from, len);
                    dst.append(kChunkTail, sizeof(kChunkTail) - 1);
                };
                const size_t target = 256 * 1024;
                const size_t section_min = 2 * 1024;
                size_t start = 0;
                chunk_starts.push_back(0);
                for (const auto& pt : merged) {
                    if (pt.pos <= start) continue;
                    if (pt.pos - start >= target ||
                        (pt.section && pt.pos - start >= section_min)) {
                        push_chunk(start, pt.pos);
                        start = pt.pos;
                        chunk_starts.push_back(start);
                    }
                }
                push_chunk(start, body.size());

                // 每块标题 = 块起点处的小节标题（没有则回退书名）
                size_t hi = 0;
                for (size_t i = 0; i < chunk_starts.size(); ++i) {
                    while (hi < headings.size() && headings[hi].off < chunk_starts[i]) ++hi;
                    if (hi < headings.size() && headings[hi].off == chunk_starts[i])
                        impl->chunk_titles.push_back(headings[hi].text);
                    else
                        impl->chunk_titles.push_back(impl->title);
                }
            }
        }
    }

    // 分块成功后不再保留整册副本：spine 指向 #cN，整册字符串没有任何读者
    // （get_total_words / get_chapter_text_sizes 在 chunks 非空时都走块）。
    // 原来不分块才需要它，分块后留着等于稳态常驻两份整册。
    if (!impl->html_chunks.empty()) std::string().swap(impl->html);

    if (impl->html_chunks.empty()) {
        OCFRef ref;
        ref.idref = "doc";
        ref.href = "#doc";
        ref.linear = "yes";
        impl->spine.push_back(ref);
        impl->package.spine.push_back(ref);

        OCFNavPoint nav;
        nav.label = impl->title;
        nav.href = "#doc";
        nav.order = 0;
        impl->package.toc.push_back(nav);
    } else {
        const int n = static_cast<int>(impl->html_chunks.size());
        for (int i = 0; i < n; ++i) {
            OCFRef ref;
            ref.idref = "c" + std::to_string(i + 1);
            ref.href = "#c" + std::to_string(i + 1);
            ref.linear = "yes";
            impl->spine.push_back(ref);
            impl->package.spine.push_back(ref);
        }
        if (!headings.empty()) {
            // 标题树目录：每个标题一条，跳到自己所在块（h1 → 0 级，h2 → 1 级 …）
            for (const auto& h : headings) {
                const size_t ci = static_cast<size_t>(
                    std::upper_bound(chunk_starts.begin(), chunk_starts.end(), h.off) -
                    chunk_starts.begin()) - 1;
                OCFNavPoint nav;
                nav.label = h.text;
                nav.href = "#c" + std::to_string(ci + 1);
                nav.order = h.level - 1;
                impl->package.toc.push_back(nav);
            }
        } else {
            OCFNavPoint nav;
            nav.label = impl->title;
            nav.href = "#c1";
            nav.order = 0;
            impl->package.toc.push_back(nav);
        }
    }
    impl->package.toc_path = "#toc";
    booktoc::resolve_targets(impl->package.toc, impl->package.spine);
    // B6：成功后清空失败残留（load_from_html 也可能被派生格式直接调用）。
    impl->error.clear();
    impl->error_kind = LoadErrorKind::None;
    impl->loaded = true;
    return true;
}

// ==================== Book 接口 ====================

std::vector<uint8_t> HtmlBook::get_binary(std::string base_url, std::string url) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    (void)base_url;
    // 仅本地相对路径；拒绝 URL 与绝对路径
    // 与 resolve_path 共用同一份本地资源白名单（见 TextUtil.h）
    if (bookutil::is_unsafe_local_resource(url)) return {};

    std::string full = impl->current_dir + url;
    // 本地资源为磁盘路径：经 os_path 打开（Win=宽路径；POSIX=UTF-8 字节透传，中文资源不误入 ANSI 域）
    std::ifstream f(bookutil::os_path(full), std::ios::binary | std::ios::ate);
    if (!f) return {};
    const std::streamsize sz = f.tellg();
    if (sz < 0 || static_cast<uint64_t>(sz) > HTML_MAX_RES) return {};
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> out(static_cast<size_t>(sz));
    if (sz > 0 && !f.read(reinterpret_cast<char*>(out.data()), sz)) return {};
    return out;
}

std::string HtmlBook::get_string(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    // 任意 "#..." 锚点都返回整份文档（单文档书）
    // "#cN" → 第 N 块分块文档（大文档拆分渲染）；其余 "#..." → 整册（单文档书）。
    // 注意：大文档分块成功后整册副本会被释放（见 load_from_html），此时非 "#cN"
    // 锚点返回空串——spine 里全是 "#cN"，没有调用方走这条路。
    if (path.compare(0, 2, "#c") == 0) {
        const std::string num = path.substr(2);
        if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos) {
            const int idx = std::atoi(num.c_str());
            if (idx >= 1 && idx <= static_cast<int>(impl->html_chunks.size()))
                return impl->html_chunks[static_cast<size_t>(idx - 1)];
        }
        return {};
    }
    if (!path.empty() && path[0] == '#') return impl->html;
    return {};
}

std::string HtmlBook::get_book_path() { std::lock_guard<std::recursive_mutex> lk(impl->mtx); return impl->book_path; }
std::string HtmlBook::get_current_dir() { std::lock_guard<std::recursive_mutex> lk(impl->mtx); return impl->current_dir; }
std::string HtmlBook::get_title() { std::lock_guard<std::recursive_mutex> lk(impl->mtx); return impl->title; }
std::string HtmlBook::get_author() { return {}; }
std::string HtmlBook::get_version() { return "HTML"; }

bool HtmlBook::toc_heading_truncated() const {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    return impl->headings_truncated;
}

std::size_t HtmlBook::toc_heading_cap() const { return heading_cap(); }

size_t HtmlBook::get_total_words() {
    // 锁内只取快照（分块正文 / 整册正文），计数在锁外进行：整册字数统计要跑
    // 0.9s 量级，持锁期间 UI 线程的 format_info/set_book/get_string 会整段阻塞。
    std::string single;
    std::vector<std::string> chunks;
    unsigned serial = 0;
    {
        std::lock_guard<std::recursive_mutex> lk(impl->mtx);
        if (impl->words_computed) return impl->total_words;
        if (impl->html_chunks.empty()) single = impl->html;
        else chunks = impl->html_chunks;
        serial = impl->doc_serial;
    }
    size_t total = 0;
    if (chunks.empty()) {
        if (!single.empty()) total = bookword::count_html(single);
    } else {
        for (const auto& s : chunks) total += bookword::count_html(s);
    }
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    // 统计期间换过文档（clear/重新 load）：本次结果属于上一本，不写缓存。
    if (impl->doc_serial == serial && !impl->words_computed) {
        impl->total_words = total;
        impl->words_computed = true;
    }
    return impl->total_words;
}

std::vector<uint32_t> HtmlBook::get_chapter_text_sizes() {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    std::vector<uint32_t> out;
    const auto add = [&out](size_t raw) {
        out.push_back(static_cast<uint32_t>(std::min<uint64_t>(raw * 3 / 4, 0xFFFFFFFFu)));
    };
    if (impl->html_chunks.empty()) {
        if (!impl->html.empty()) add(impl->html.size());
    } else {
        out.reserve(impl->html_chunks.size());
        for (const auto& s : impl->html_chunks) add(s.size());
    }
    return out;
}

BookFormatInfo HtmlBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    // 未成功 load：返回完全空的信息，不拼装"看似有效"的默认值。
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "HTML";
    info.features.push_back(bookfmt::kTextLayer);
    info.features.push_back(bookfmt::kReflow);
    // 文本格式统一经 detect_and_convert 推断编码（Markdown 同管线继承此特性）。
    info.features.push_back(bookfmt::kEncodingDetect);
    const bool script = impl->script_found;
    if (script) info.features.push_back(bookfmt::kScript);
    size_t css_count = 0;
    for (const auto& m : impl->package.manifest)
        if (m.media_type == "text/css") ++css_count;
    if (css_count) info.features.push_back(bookfmt::kCss);
    if (impl->has_title_meta) info.features.push_back(bookfmt::kMetadata);

    info.raw_info["dom_style"] = "html";
    info.raw_info["script"] = script ? "1" : "0";
    info.raw_info["stylesheet_count"] = std::to_string(css_count);
    if (impl->package.toc.size() > 1) info.features.push_back(bookfmt::kOutline);
    {
        bool deep = false;
        for (const auto& n : impl->package.toc)
            if (n.order > 0) { deep = true; break; }
        if (deep) info.features.push_back(bookfmt::kTocHierarchy);
    }
    info.raw_info["spine_count"] = std::to_string(impl->spine.size());
    info.raw_info["toc_count"] = std::to_string(impl->package.toc.size());
    if (impl->has_title_meta) info.raw_info["title"] = impl->title;
    return info;
}

std::string HtmlBook::get_chapter_name_by_id(int spine_id) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (spine_id >= 0 && static_cast<size_t>(spine_id) < impl->chunk_titles.size())
        return impl->chunk_titles[static_cast<size_t>(spine_id)];
    return impl->title;
}

const std::vector<OCFRef>& HtmlBook::get_spine() const { std::lock_guard<std::recursive_mutex> lk(impl->mtx); return impl->spine; }
const OCFPackage& HtmlBook::get_ocf_package() const { std::lock_guard<std::recursive_mutex> lk(impl->mtx); return impl->package; }

void HtmlBook::clear() { std::lock_guard<std::recursive_mutex> lk(impl->mtx); impl->clear(); }

std::string HtmlBook::resolve_path(std::string base_url, std::string href) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    (void)base_url;
    if (href.empty()) return impl->current_dir;
    if (href.find("://") != std::string::npos) return href;   // 外部链接原样交给调用方
    // 与 get_binary 共用同一白名单：拒绝绝对路径/盘符/.. 穿越，避免
    // resolve_path 的结果被下游当作磁盘路径时逃出书所在目录。
    if (bookutil::is_unsafe_local_resource(href)) return impl->current_dir;
    return impl->current_dir + href;
}

bool HtmlBook::has_script() {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    return impl->script_found;
}
