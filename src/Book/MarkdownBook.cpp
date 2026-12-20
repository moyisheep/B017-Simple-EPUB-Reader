#include "MarkdownBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "TextUtil.h"
#include <cmark-gfm.h>
#include <cmark-gfm-core-extensions.h>
#include <cmark-gfm-extension_api.h>
#include <fstream>
#include <cstdlib>

// ==================== 加载 ====================

namespace {

    // 整文件大小上限已按按需加载口径取消（原 MD_MAX_FILE=128MB）：任意大小
    // Markdown 均可打开；cmark 单文档渲染为固有整文档处理，渲染产物经 HtmlBook
    // 大文档分块（html_chunks）惰性取块，内存由分块与有界缓存控制。

    // GFM 核心扩展名
    const char* const kGfmExtensions[] = {
        "table", "strikethrough", "tasklist", "autolink"
    };

    // 标题回退：首个 ATX 标题（# …）或文件名
    std::string md_first_heading(const std::string& md) {
        size_t pos = 0;
        while (pos < md.size()) {
            size_t e = md.find('\n', pos);
            if (e == std::string::npos) e = md.size();
            size_t s = pos;
            while (s < e && (md[s] == ' ' || md[s] == '\t')) ++s;
            if (s < e && md[s] == '#') {
                size_t h = s;
                while (h < e && md[h] == '#') ++h;
                if (h < e && md[h] == ' ') {
                    std::string t = bookutil::trim_str(md.substr(h, e - h));
                    if (!t.empty()) return t;
                }
            }
            pos = e + 1;
        }
        return {};
    }

} // anonymous namespace

bool MarkdownBook::load(const std::string& path) {
    clear();
    if (path.empty()) {
        set_error("文件路径为空", LoadErrorKind::NotFound);
        return false;
    }
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存
    set_paths(path8);

    std::ifstream f(bookutil::os_path(path8), std::ios::binary | std::ios::ate);   // Win=宽路径 / POSIX=UTF-8 字节透传
    if (!f) {
        set_error("无法打开 Markdown 文件（不存在或没有读取权限）：" + path8,
                  LoadErrorKind::NotFound);
        return false;
    }
    const std::streamsize sz = f.tellg();
    if (sz < 0) {   // 不再设整文件大小上限（按需加载口径）
        set_error("无法读取文件大小（文件可能被占用或读取失败）", LoadErrorKind::Io);
        return false;
    }
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (sz > 0 && !f.read(reinterpret_cast<char*>(raw.data()), sz)) {
        set_error("读取 Markdown 文件内容失败（IO 错误）", LoadErrorKind::Io);
        return false;
    }

    std::string md;
    if (!bookutil::detect_and_convert(raw, md)) {
        set_error("Markdown 文本编码无法识别（UTF-8/UTF-16/本地代码页均转换失败）",
                  LoadErrorKind::Unsupported);
        return false;
    }
    raw.clear();
    raw.shrink_to_fit();
    if (md.empty()) {
        set_error("Markdown 文档内容为空", LoadErrorKind::Corrupt);
        return false;
    }

    openstage::mark_unpacked();   // 解包段：文件已读入 + 编码转换完成，以下进入 cmark 解析
    // ---- cmark-gfm：注册核心扩展 → 挂接 → 解析 → 渲染 HTML ----
    cmark_gfm_core_extensions_ensure_registered();
    cmark_mem* mem = cmark_get_default_mem_allocator();
    cmark_llist* ext_list = nullptr;
    cmark_parser* parser = cmark_parser_new(CMARK_OPT_DEFAULT);
    if (!parser) {
        set_error("Markdown 解析器初始化失败（运行环境内存不足）", LoadErrorKind::Io);
        return false;
    }

    for (const char* name : kGfmExtensions) {
        if (cmark_syntax_extension* ext = cmark_find_syntax_extension(name)) {
            cmark_parser_attach_syntax_extension(parser, ext);
            ext_list = cmark_llist_append(mem, ext_list, ext);
        }
    }

    cmark_parser_feed(parser, md.data(), md.size());
    cmark_node* doc_node = cmark_parser_finish(parser);
    char* html_c = doc_node ? cmark_render_html(doc_node, CMARK_OPT_DEFAULT, ext_list)
                            : nullptr;
    cmark_llist_free(mem, ext_list);
    if (doc_node) cmark_node_free(doc_node);
    cmark_parser_free(parser);
    if (!html_c) {
        set_error("Markdown 解析失败（文档结构无法转换）", LoadErrorKind::Corrupt);
        return false;
    }

    std::string html = html_c;
    // cmark-gfm 以 DLL 交付：html_c 由 DLL 内的默认 allocator 分配，必须经
    // 同一 cmark_mem 释放（cmark_mem::free 为单参 void(*)(void*)）。直接
    // CRT free() 跨模块边界，在 Debug 下触发 _CrtIsValidHeapPointer 断言
    // （Release 下亦为未定义行为）。
    mem->free(html_c);
    if (html.empty()) {
        set_error("Markdown 渲染结果为空（文档无有效内容）", LoadErrorKind::Corrupt);
        return false;
    }

    // 标题：首个 ATX 标题回退文件名
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    std::string heading = md_first_heading(md);
    const std::string display = !heading.empty() ? heading : name;

    // 包一层完整文档（缩进/字体交给全局样式）
    std::string full =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
        "body{margin:1em auto;}"   // max-width 由用户设置决定，见 build_user_css
        "table{border-collapse:collapse;}th,td{border:1px solid #999;padding:4px 8px;}"
        "code{background:#f4f4f4;padding:0 3px;}"
        "pre code{display:block;background:#f4f4f4;padding:8px;}"
        "</style></head><body>" + html + "</body></html>";

    return load_from_html(std::move(full), display);
}

std::string MarkdownBook::get_version() { return "MARKDOWN"; }

BookFormatInfo MarkdownBook::format_info() const {
    // 复用 HtmlBook 已完成解析的管线数据（正文/css/script/title），仅改格式标识。
    // HtmlBook 未成功 load 时返回空信息：此处保持空态，不臆造 GFM 特性。
    BookFormatInfo info = HtmlBook::format_info();
    if (info.format_name.empty()) return {};
    info.format_name = "Markdown";
    info.features.push_back(bookfmt::kGfm);
    info.raw_info["markdown_flavor"] = "GFM";
    info.raw_info["parser"] = "cmark-gfm";
    return info;
}
