#include "HtmlBook.h"
#include "TextUtil.h"
#include "WordCount.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <mutex>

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
    // B6：最近一次 load 失败类别与可展示文案（成功后清空）。
    std::string error;
    LoadErrorKind error_kind = LoadErrorKind::None;
    // 字数惰性统计（首次 get_total_words 计算后缓存）
    size_t total_words = 0;
    bool words_computed = false;
    // load_from_html() 成功置位；clear()/load 失败复位。format_info() 据此拒绝
    // 在未成功 load 的实例上拼装派生数据，避免返回"看似有效"的默认信息。
    bool loaded = false;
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
        package = OCFPackage();
        spine.clear();
        error.clear();
        error_kind = LoadErrorKind::None;
        total_words = 0;
        words_computed = false;
        loaded = false;
    }
};

HtmlBook::HtmlBook() : impl(std::make_unique<Impl>()) {}
HtmlBook::~HtmlBook() = default;

// ==================== 加载 ====================

bool HtmlBook::load(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    clear();
    if (path.empty()) {
        impl->error = "文件路径为空";
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存
    set_paths(path8);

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
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (sz > 0 && !f.read(reinterpret_cast<char*>(raw.data()), sz)) {
        impl->error = "读取 HTML 文件内容失败（IO 错误）";
        impl->error_kind = LoadErrorKind::Io;
        return false;
    }

    std::string html;
    if (!bookutil::detect_and_convert(raw, html)) {
        impl->error = "HTML 文本编码无法识别（UTF-8/UTF-16/本地代码页均转换失败）";
        impl->error_kind = LoadErrorKind::Unsupported;
        return false;
    }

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
    if (impl->html.empty()) {
        impl->error = "文档内容为空";
        impl->error_kind = LoadErrorKind::Corrupt;
        return false;
    }

    // 无 <body 的片段（如以 <span>/<h1> 开头的 HTML 片段文件）包一层完整文档壳，
    // 使下游 body 提取与大文档分块路径统一可用（否则整册渲染为空白）
    {
        std::string low = impl->html;
        for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (low.find("<body") == std::string::npos) {
            impl->html = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body>"
                       + impl->html + "</body></html>";
        }
    }

    // 标题：<title> 回退 display_name（去扩展名）
    impl->title = extract_title(impl->html);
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

    // 大文档分块（Markdown/HTML 共用）：>512KB 时按块级标签边界切为 ~256KB 多章，
    // 配合 VirtualDoc 分章渲染（P0），超大单文档不再整册一次排版
    impl->html_chunks.clear();
    std::vector<std::string> chunk_bodies;
    {
        const std::string& doc = impl->html;
        const size_t bs = doc.find("<body");
        size_t body_start = std::string::npos;
        if (bs != std::string::npos) {
            const size_t gt = doc.find('>', bs);
            if (gt != std::string::npos) body_start = gt + 1;
        }
        const size_t body_end = doc.rfind("</body>");
        if (doc.size() > 512 * 1024 && body_start != std::string::npos &&
            body_end != std::string::npos && body_start < body_end) {
            const std::string head_part = doc.substr(0, body_start);
            const std::string body = doc.substr(body_start, body_end - body_start);
            std::vector<size_t> cuts;
            const char* tags[] = { "<h1", "<h2", "<h3", "<div", "<p>", "<p ", "<table", "<pre", "<ul", "<ol" };
            for (const char* tg : tags) {
                size_t q = body.find(tg);
                while (q != std::string::npos) { cuts.push_back(q); q = body.find(tg, q + 1); }
            }
            std::sort(cuts.begin(), cuts.end());
            cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
            size_t start = 0;
            const size_t target = 256 * 1024;
            for (size_t c : cuts) {
                if (c - start >= target) { chunk_bodies.push_back(body.substr(start, c - start)); start = c; }
            }
            chunk_bodies.push_back(body.substr(start));
            for (auto& cb : chunk_bodies)
                impl->html_chunks.push_back(head_part + cb + "</body></html>");
        }
    }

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
        OCFNavPoint nav;
        nav.label = impl->title;
        nav.href = "#c1";
        nav.order = 0;
        impl->package.toc.push_back(nav);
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
    // "#cN" → 第 N 块分块文档（大文档拆分渲染）；其余 "#..." → 整册（单文档书）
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

size_t HtmlBook::get_total_words() {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (impl->words_computed) return impl->total_words;
    size_t total = 0;
    if (impl->html_chunks.empty()) {
        if (!impl->html.empty()) total = bookword::count_html(impl->html);
    } else {
        for (const auto& s : impl->html_chunks)
            total += bookword::count_html(s);
    }
    impl->total_words = total;
    impl->words_computed = true;
    return total;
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
    const bool script = impl->html.find("<script") != std::string::npos ||
                        impl->html.find("<SCRIPT") != std::string::npos;
    if (script) info.features.push_back(bookfmt::kScript);
    size_t css_count = 0;
    for (const auto& m : impl->package.manifest)
        if (m.media_type == "text/css") ++css_count;
    if (css_count) info.features.push_back(bookfmt::kCss);
    if (!impl->title.empty()) info.features.push_back(bookfmt::kMetadata);

    info.raw_info["dom_style"] = "html";
    info.raw_info["script"] = script ? "1" : "0";
    info.raw_info["stylesheet_count"] = std::to_string(css_count);
    info.raw_info["spine_count"] = std::to_string(impl->spine.size());
    if (!impl->title.empty()) info.raw_info["title"] = impl->title;
    return info;
}

std::string HtmlBook::get_chapter_name_by_id(int spine_id) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (spine_id == 0) return impl->title;
    return "";
}

std::vector<OCFRef>& HtmlBook::get_spine() { std::lock_guard<std::recursive_mutex> lk(impl->mtx); return impl->spine; }
OCFPackage& HtmlBook::get_ocf_package() { std::lock_guard<std::recursive_mutex> lk(impl->mtx); return impl->package; }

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
    return impl->html.find("<script") != std::string::npos ||
           impl->html.find("<SCRIPT") != std::string::npos;
}
