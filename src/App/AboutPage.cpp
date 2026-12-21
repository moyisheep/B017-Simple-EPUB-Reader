// ============================================================
// AboutPage.cpp —— 关于页模板与数据绑定（纯标准库）
// 模板用 litehtml 支持的 CSS 自定义属性 var(--sr-*)，与 HtmlPanel 主题桥接。
// ============================================================
#include "AboutPage.h"

#include "../Core/Lang.h"
#include "../Platform/Platform.h"
#include "UiPages.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

#ifndef SR_APP_VERSION
#define SR_APP_VERSION "1.0.0"     // CMakeLists.txt: project(SimpleReader VERSION 1.0.0)
#endif
#ifndef SR_BUILD_TYPE
#define SR_BUILD_TYPE "Release"    // platform 的 SR_BUILD_TYPE 通过 core PUBLIC 注入
#endif
#ifndef SR_HAS_PDFIUM
#define SR_HAS_PDFIUM 1            // cmake/pdfium.cmake 在 SR_SKIP_PDF 时注入 0
#endif

namespace aboutpage {
namespace {

} // namespace

std::string escape_html(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&#39;";  break;
            default:   out += c;        break;
        }
    }
    return out;
}

std::string attribution_from_notice_text(const std::string& notice)
{
    // 段首标记 → 其后第一个非空行开始，到空行或分隔线为止。
    const std::string marker = "Required attribution text";
    const std::size_t marker_pos = notice.find(marker);
    if (marker_pos == std::string::npos) return {};

    std::size_t pos = notice.find('\n', marker_pos);
    if (pos == std::string::npos) return {};

    std::string block;
    while (pos < notice.size()) {
        const std::size_t line_end = notice.find('\n', pos + 1);
        const std::size_t stop = (line_end == std::string::npos) ? notice.size() : line_end;
        std::string line = notice.substr(pos + 1, stop - (pos + 1));
        if (!line.empty() && line.back() == '\r') line.pop_back();  // NOTICE 检出为 CRLF
        const bool separator = line.rfind("===", 0) == 0;
        if (line.empty() || separator) {
            if (!block.empty()) break;
        } else {
            if (!block.empty()) block += '\n';
            block += line;
        }
        if (line_end == std::string::npos) break;
        pos = line_end;
    }
    return block;
}

std::string notice_text_from_path(const std::string& path)
{
    if (path.empty()) return {};
    const std::filesystem::path fp(plat::fs_path_from_utf8(path));
    std::error_code ec;
    const auto size = std::filesystem::file_size(fp, ec);
    if (ec || size == 0) return {};
    std::ifstream file(fp, std::ios::binary);
    if (!file) return {};
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

std::string notice_text_from_file()
{
    const std::string dir = plat::exe_dir();
    if (dir.empty()) return {};
    return notice_text_from_path(dir + "NOTICE");   // exe_dir() 已带尾部分隔符
}

namespace {

std::string trim_ascii(const std::string& s)
{
    std::size_t begin = 0;
    std::size_t end = s.size();
    auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (begin < end && space(s[begin])) ++begin;
    while (end > begin && space(s[end - 1])) --end;
    return s.substr(begin, end - begin);
}

} // namespace

std::vector<NoticeComponent> components_from_notice_text(const std::string& notice)
{
    std::vector<NoticeComponent> components;
    std::size_t pos = 0;
    while (pos <= notice.size()) {
        const std::size_t eol = notice.find('\n', pos);
        const std::size_t stop = (eol == std::string::npos) ? notice.size() : eol;
        std::string line = notice.substr(pos, stop - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();

        const std::size_t dots = line.find("...");
        if (dots != std::string::npos) {
            std::size_t run_end = dots;
            while (run_end < line.size() && line[run_end] == '.') ++run_end;
            if (run_end - dots >= 3) {
                NoticeComponent component;
                component.name = trim_ascii(line.substr(0, dots));
                component.license = trim_ascii(line.substr(run_end));
                if (!component.name.empty() && !component.license.empty()) {
                    components.push_back(std::move(component));
                }
            }
        }
        if (eol == std::string::npos) break;
        pos = eol + 1;
    }
    return components;
}

std::string components_summary_line(const std::vector<NoticeComponent>& components)
{
    std::string line = "随包第三方组件 " + std::to_string(components.size()) + " 个：";
    for (std::size_t i = 0; i < components.size(); ++i) {
        if (i != 0) line += "、";
        line += components[i].name;
    }
    return line;
}

std::string notice_paragraph_from_notice_text(const std::string& notice, bool english)
{
    if (notice.empty()) {
        // 缺文件必须说清楚缺什么，不许留白，也不许用内置摘要冒充完整条款。
        return english
            ? "Third-party components: the NOTICE file is missing next to the executable "
              "(incomplete build or package), so the component list and license texts cannot be shown."
            : "第三方组件：可执行文件旁未找到 NOTICE 文件（构建或打包不完整），"
              "因此无法列出组件清单与许可证全文。";
    }
    std::string text = components_summary_line(components_from_notice_text(notice));
    const std::string attribution = attribution_from_notice_text(notice);
    if (!attribution.empty()) text += "\n\n" + attribution;
    text += english
        ? "\n\nFull list and license texts: open \"Third-party components\"."
        : "\n\n完整清单与许可证全文：点下方「第三方组件」。";
    return text;
}

AboutVars make_vars(bool english)
{
    AboutVars v;
    if (english) {
        v.lang           = lang::kEnUS;
        v.title          = "About SimpleReader";
        v.version_label  = "Version";
        v.build_label    = "Build";
        v.description_label = "About";
        v.license_label  = "License";
        v.notice_label   = "Third-party components";
        v.description    = "A lightweight local ebook reader with offline reading, "
                           "table of contents, text selection, reading statistics and themes. "
                           "Supports EPUB, MOBI, PDF, DjVu, CBZ/CBR, HTML, Markdown and TXT.";
        v.license        = "MIT License. Copyright (c) 2026 MoYi Sheep. "
                           "Free to use, modify and redistribute with attribution.";
        // 内建回退文案（NOTICE 文件缺失时使用）：不得再枚举组件清单——那份清单曾与
        // 实际依赖漂移（漏 10 个、多列 ICU/wxWidgets/Skia 三个已移除项）。权威清单只在
        // NOTICE / third_party/README.md；这里只留必须随文档出现的那句致谢（FTL 强制）。
        v.notice         = "Bundled third-party components include litehtml, FreeType, HarfBuzz, "
                           "fontconfig, SDL3, SQLite, PDFium and others. "
                           "Portions of this software are copyright (c) 1996-2024 The FreeType Project "
                           "(www.freetype.org). All rights reserved. "
                           "Full list and license texts: see the NOTICE file shipped next to the executable.";
        v.copyright      = "SimpleReader - read locally, read freely.";
    } else {
        v.lang           = lang::kZhCN;
        v.title          = "关于 SimpleReader";
        v.version_label  = "版本";
        v.build_label    = "构建";
        v.description_label = "项目说明";
        v.license_label  = "许可协议";
        v.notice_label   = "第三方组件";
        v.description    = "轻量本地图书阅读器，支持离线阅读、目录、书摘、阅读统计与主题切换；"
                           "兼容 EPUB、MOBI、PDF、DjVu、CBZ/CBR、HTML、Markdown 与 TXT 等格式。";
        v.license        = "MIT 许可协议。版权所有 (c) 2026 MoYi Sheep。"
                           "可自由使用、修改与再分发，请保留版权声明。";
        v.notice         = "内置第三方组件包括 litehtml、FreeType、HarfBuzz、fontconfig、SDL3、"
                           "SQLite、PDFium 等。"
                           "Portions of this software are copyright (c) 1996-2024 The FreeType Project "
                           "(www.freetype.org). All rights reserved. "
                           "完整清单与许可证全文见随程序分发的 NOTICE 文件。";
        v.copyright      = "SimpleReader —— 本地阅读，自由阅读。";
    }

#if SR_HAS_PDFIUM
    v.pdf_status_note = "";
#else
    // PDF 被显式关掉（-DSR_SKIP_PDF=ON）时要让用户看得出来，不是悄悄少一个格式。
    v.pdf_status_note = english ? " (PDF support not enabled)" : "（PDF 支持未启用）";
#endif

    char build_buf[128];
    std::snprintf(build_buf, sizeof(build_buf), "%s / %s", SR_BUILD_TYPE, __DATE__ " " __TIME__);
    v.version = SR_APP_VERSION;
    v.build   = build_buf;
    return v;
}

AboutVars vars_from_lang()
{
    const bool english = lang::current_code().rfind("zh", 0) != 0;
    AboutVars v = make_vars(english);

    auto overlay = [](const char* key, const std::string& fallback, std::string& dst) {
        const std::string tr = lang::tr(key);
        // 未命中时 lang::tr 返回 key 本身（内容相等），此时保留内建回退。
        if (!tr.empty() && tr != key) {
            dst = tr;
        } else {
            dst = fallback;
        }
    };
    // lang 表命中覆盖内建回退；未命中保持内建文案（tr 未命中返回 key 本身）。
    const std::string fb_title       = english ? "About SimpleReader" : "关于 SimpleReader";
    const std::string fb_version     = english ? "Version" : "版本";
    const std::string fb_build       = english ? "Build" : "构建";
    const std::string fb_description = english ? "About" : "项目说明";
    const std::string fb_license     = english ? "License" : "许可协议";
    const std::string fb_notice      = english ? "Third-party components" : "第三方组件";
    const std::string fb_copyright   = v.copyright;
    overlay("about.title",       fb_title, v.title);
    overlay("about.version",     fb_version, v.version_label);
    overlay("about.build",       fb_build, v.build_label);
    overlay("about.description", fb_description, v.description_label);
    overlay("about.license",     fb_license, v.license_label);
    overlay("about.notice",      fb_notice, v.notice_label);
    overlay("about.copyright",   fb_copyright, v.copyright);
    return v;
}

std::string about_page_html(const AboutVars& v)
{
    // 模板唯一来源：<exe>/ui/pages/about.html（源码 assets/ui/pages/about.html）。
    // 所有动态字段统一转义——调用方即使传入 <script> 也不会注入 DOM。
    const std::string tpl = ui_pages::load("about");
    std::string out = ui_pages::render(tpl, "{{title}}", {
        {"lang",              escape_html(v.lang)},
        {"title",             escape_html(v.title)},
        {"version_label",     escape_html(v.version_label)},
        {"version",           escape_html(v.version)},
        {"build_label",       escape_html(v.build_label)},
        {"build",             escape_html(v.build)},
        {"pdf_status_note",   escape_html(v.pdf_status_note)},
        {"description_label", escape_html(v.description_label)},
        {"description",       escape_html(v.description)},
        {"license_label",     escape_html(v.license_label)},
        {"license",           escape_html(v.license)},
        {"notice_label",      escape_html(v.notice_label)},
        {"notice",            escape_html(v.notice)},
        {"copyright",         escape_html(v.copyright)},
    });
    if (out.empty()) return ui_pages::missing_page("about");
    return out;
}

std::string about_page_html()
{
    return about_page_html(vars_from_lang());
}

} // namespace aboutpage
