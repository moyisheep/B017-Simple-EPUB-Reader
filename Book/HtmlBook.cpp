#include "HtmlBook.h"
#include "TextUtil.h"
#include <windows.h>
#include <fstream>
#include <algorithm>

// ==================== 内部实现 ====================

namespace {

    constexpr size_t HTML_MAX_FILE = 64ull * 1024 * 1024;   // 文件上限 64MB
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

    void clear() {
        book_path.clear();
        current_dir.clear();
        title.clear();
        html.clear();
        html.shrink_to_fit();
        package = OCFPackage();
        spine.clear();
    }
};

HtmlBook::HtmlBook() : impl(std::make_unique<Impl>()) {}
HtmlBook::~HtmlBook() = default;

// ==================== 加载 ====================

bool HtmlBook::load(const std::string& path) {
    clear();
    if (path.empty()) return false;
    set_paths(path);

    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize sz = f.tellg();
    if (sz < 0 || static_cast<uint64_t>(sz) > HTML_MAX_FILE) return false;
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (sz > 0 && !f.read(reinterpret_cast<char*>(raw.data()), sz)) return false;

    std::string html;
    if (!bookutil::detect_and_convert(raw, html)) return false;

    std::string name = path;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    return load_from_html(std::move(html), name);
}

void HtmlBook::set_paths(const std::string& path) {
    impl->book_path = path;
    const size_t slash = path.find_last_of("/\\");
    impl->current_dir = (slash != std::string::npos)
        ? path.substr(0, slash + 1) : "./";
}

// 由内存中的 UTF-8 HTML 构建（要求 book_path/current_dir 已设置）
bool HtmlBook::load_from_html(std::string html_utf8, const std::string& display_name) {
    impl->html = std::move(html_utf8);
    if (impl->html.empty()) return false;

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
    impl->package.toc_path = "#toc";
    return true;
}

// ==================== Book 接口 ====================

std::vector<uint8_t> HtmlBook::get_binary(std::string base_url, std::string url) {
    (void)base_url;
    // 仅本地相对路径；拒绝 URL 与绝对路径
    if (url.empty()) return {};
    if (url.find("://") != std::string::npos) return {};
    if (url[0] == '/' || url[0] == '\\') return {};
    if (url.size() >= 2 && url[1] == ':') return {};   // 盘符

    std::string full = impl->current_dir + url;
    std::ifstream f(full, std::ios::binary | std::ios::ate);
    if (!f) return {};
    const std::streamsize sz = f.tellg();
    if (sz < 0 || static_cast<uint64_t>(sz) > HTML_MAX_RES) return {};
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> out(static_cast<size_t>(sz));
    if (sz > 0 && !f.read(reinterpret_cast<char*>(out.data()), sz)) return {};
    return out;
}

std::string HtmlBook::get_string(const std::string& path) {
    // 任意 "#..." 锚点都返回整份文档（单文档书）
    if (!path.empty() && path[0] == '#') return impl->html;
    return {};
}

std::string HtmlBook::get_book_path() { return impl->book_path; }
std::string HtmlBook::get_current_dir() { return impl->current_dir; }
std::string HtmlBook::get_title() { return impl->title; }
std::string HtmlBook::get_author() { return {}; }
std::string HtmlBook::get_version() { return "HTML"; }

std::string HtmlBook::get_chapter_name_by_id(int spine_id) {
    if (spine_id == 0) return impl->title;
    return "";
}

std::vector<OCFRef>& HtmlBook::get_spine() { return impl->spine; }
OCFPackage& HtmlBook::get_ocf_package() { return impl->package; }

void HtmlBook::clear() { impl->clear(); }

std::string HtmlBook::resolve_path(std::string base_url, std::string href) {
    (void)base_url;
    if (href.empty()) return impl->current_dir;
    if (href.find("://") != std::string::npos) return href;
    return impl->current_dir + href;
}

bool HtmlBook::has_script() {
    return impl->html.find("<script") != std::string::npos ||
           impl->html.find("<SCRIPT") != std::string::npos;
}
