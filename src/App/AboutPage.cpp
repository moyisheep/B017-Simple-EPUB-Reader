// ============================================================
// AboutPage.cpp —— 关于页模板与数据绑定（纯标准库）
// 模板用 litehtml 支持的 CSS 自定义属性 var(--sr-*)，与 HtmlPanel 主题桥接。
// ============================================================
#include "AboutPage.h"

#include "../Core/Lang.h"
#include "UiPages.h"

#include <cstdio>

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
        v.notice         = "Bundled components: miniz, tinyxml2, LunaSVG, litehtml, FreeType, SQLite, "
                           "BLAKE3, Boost, stb_image, Gumbo, ICU, wxWidgets, Skia, PDFium, "
                           "toml++ and cmark-gfm. See NOTICE for full terms.";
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
        v.notice         = "内置组件：miniz、tinyxml2、LunaSVG、litehtml、FreeType、SQLite、BLAKE3、"
                           "Boost、stb_image、Gumbo、ICU、wxWidgets、Skia、PDFium、"
                           "toml++ 与 cmark-gfm，完整条款见 NOTICE。";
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
