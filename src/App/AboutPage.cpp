// ============================================================
// AboutPage.cpp —— 关于页模板与数据绑定（纯标准库）
// 模板用 litehtml 支持的 CSS 自定义属性 var(--sr-*)，与 HtmlPanel 主题桥接。
// ============================================================
#include "AboutPage.h"

#include "../Core/Lang.h"

#include <cstdio>

#ifndef SR_APP_VERSION
#define SR_APP_VERSION "1.0.0"     // CMakeLists.txt: project(SimpleReader VERSION 1.0.0)
#endif
#ifndef SR_BUILD_TYPE
#define SR_BUILD_TYPE "Release"    // platform 的 SR_BUILD_TYPE 通过 core PUBLIC 注入
#endif

namespace aboutpage {
namespace {

// 模板：展示型页面，零 JS，纯 CSS；占位符 {{key}} 由 about_page_html 全量替换。
const char* kTemplate =
    "<!DOCTYPE html><html lang=\"{{lang}}\"><head><meta charset=\"utf-8\">"
    "<style>"
    "*{margin:0;padding:0;box-sizing:border-box;}"
    "body{background:var(--sr-bg);color:var(--sr-text);font-family:sans-serif;"
    "line-height:1.75;padding:44px 56px;}"
    ".wrap{max-width:760px;margin:0 auto;}"
    "h1{font-family:Georgia,'Times New Roman',serif;font-size:30px;"
    "color:var(--sr-accent);margin-bottom:6px;}"
    ".lead{font-size:14px;color:var(--sr-text2);margin-bottom:30px;}"
    "section{background:var(--sr-card);border:1px solid var(--sr-border);"
    "border-radius:10px;padding:18px 22px;margin-bottom:16px;}"
    "h2{font-size:15px;color:var(--sr-accent);margin-bottom:8px;"
    "border-bottom:1px solid var(--sr-border);padding-bottom:6px;}"
    "p{font-size:14px;color:var(--sr-text);white-space:pre-wrap;}"
    ".kv{display:flex;flex-wrap:wrap;gap:8px 18px;font-size:14px;}"
    ".kv b{color:var(--sr-text2);font-weight:normal;min-width:64px;}"
    ".kv span{color:var(--sr-text);}"
    ".copyright{font-size:12px;color:var(--sr-text2);text-align:center;"
    "margin-top:24px;}"
    "</style></head><body><div class=\"wrap\">"
    "<h1>{{title}}</h1><p class=\"lead\">{{description}}</p>"
    "<section><h2>{{version_label}}</h2><div class=\"kv\">"
    "<span><b>{{version_label}}</b><span>{{version}}</span></span>"
    "<span><b>{{build_label}}</b><span>{{build}}</span></span>"
    "</div></section>"
    "<section><h2>{{description_label}}</h2><p>{{description}}</p></section>"
    "<section><h2>{{license_label}}</h2><p>{{license}}</p></section>"
    "<section><h2>{{notice_label}}</h2><p>{{notice}}</p></section>"
    "<p class=\"copyright\">{{copyright}}</p>"
    "</div></body></html>";

void replace_all(std::string& src, const std::string& key, const std::string& value)
{
    if (key.empty()) return;
    std::size_t pos = 0;
    while ((pos = src.find(key, pos)) != std::string::npos) {
        src.replace(pos, key.size(), value);
        pos += value.size();
    }
}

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
                           "table of contents, annotations, reading statistics and themes. "
                           "Supports EPUB, MOBI, PDF, DjVu, CBZ/CBR, HTML, Markdown and TXT.";
        v.license        = "MIT License. Copyright (c) 2026 MoYi Sheep. "
                           "Free to use, modify and redistribute with attribution.";
        v.notice         = "Bundled components: miniz, tinyxml2, LunaSVG, litehtml, "
                           "FreeType, SQLite, BLAKE3, Boost, stb_image, Gumbo and ICU. "
                           "See NOTICE for full terms.";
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
        v.notice         = "内置组件：miniz、tinyxml2、LunaSVG、litehtml、FreeType、SQLite、"
                           "BLAKE3、Boost、stb_image、Gumbo 与 ICU，完整条款见 NOTICE。";
        v.copyright      = "SimpleReader —— 本地阅读，自由阅读。";
    }

    char build_buf[128];
    std::snprintf(build_buf, sizeof(build_buf), "%s / %s", SR_BUILD_TYPE, __DATE__ " " __TIME__);
    v.version = SR_APP_VERSION;
    v.build   = build_buf;
    return v;
}

AboutVars vars_from_lang()
{
    const bool english = std::string(lang::current_code()).rfind("zh", 0) != 0;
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
    std::string out = kTemplate;

    // 所有动态字段统一转义——调用方即使传入 <script> 也不会注入 DOM。
    replace_all(out, "{{lang}}",           escape_html(v.lang));
    replace_all(out, "{{title}}",          escape_html(v.title));
    replace_all(out, "{{version_label}}",  escape_html(v.version_label));
    replace_all(out, "{{version}}",        escape_html(v.version));
    replace_all(out, "{{build_label}}",    escape_html(v.build_label));
    replace_all(out, "{{build}}",          escape_html(v.build));
    replace_all(out, "{{description_label}}", escape_html(v.description_label));
    replace_all(out, "{{description}}",    escape_html(v.description));
    replace_all(out, "{{license_label}}",  escape_html(v.license_label));
    replace_all(out, "{{license}}",        escape_html(v.license));
    replace_all(out, "{{notice_label}}",   escape_html(v.notice_label));
    replace_all(out, "{{notice}}",         escape_html(v.notice));
    replace_all(out, "{{copyright}}",      escape_html(v.copyright));
    return out;
}

std::string about_page_html()
{
    return about_page_html(vars_from_lang());
}

const char* template_html()
{
    return kTemplate;
}

} // namespace aboutpage
