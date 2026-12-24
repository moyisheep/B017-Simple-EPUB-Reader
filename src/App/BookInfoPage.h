#pragma once

// ============================================================
// BookInfoPage.h —— 书籍特性页 HTML 模板与数据绑定
//
// 设计要点：
//   * header-only（inline），不新增 .cpp —— cmake/tests_features.cmake 由
//     "cmake 接线" 批次独占，本组件不触碰构建文件；test_html_panel 直接 include
//     即可得到断言能力，app_wx 的 Panels.cpp 同样直接 include。
//   * 无 wx 依赖：纯字符串拼装 + HTML 转义，可被无头测试链接。
//   * 数据源：Book.h 的 BookFormatInfo（format_name / format_version /
//     features / raw_info）；本页只负责本地化与展示，不改 Book/**。
//   * 模板占位符 {{key}} 全量替换；所有动态字段统一 escape_html 防注入。
// ============================================================

#include "../Book/Book.h"
#include "../Core/Lang.h"

#include <string>
#include <utility>
#include <vector>

namespace bookinfopage {

// 与 htmlpanel::escape_html / aboutpage::escape_html 同语义（& < > " '）。
inline std::string escape_html(const std::string& s)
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

struct BookInfoVars {
    std::string lang = "zh-CN";
    std::string title;
    std::string hint;
    std::string format_label;
    std::string format_name;
    std::string version_label;
    std::string version;
    std::string version_unknown;
    std::string features_label;
    std::string features_html;  // 已拼装并转义的 <li> 片段
    std::string raw_label;
    std::string raw_html;       // 已拼装并转义的 <tr> 片段
    std::string footer;
};

// 模板（供测试断言占位符完整性）。features_html/raw_html 为预转义片段。
// 视觉口径（静墨）：标题 + 导语 + 格式信息 + 特性胶囊 + 解析明细表，
// 全部走字号/细线分层；不再用衬线彩色标题或卡片嵌套。
inline const char* template_html()
{
    return
        "<!DOCTYPE html><html lang=\"{{lang}}\"><head><meta charset=\"utf-8\">"
        "<style>"
        "*{margin:0;padding:0;box-sizing:border-box;}"
        "body{margin:0;}"
        ".kv{padding:6px 0;font-size:14px;}"
        ".kv b{display:inline-block;min-width:96px;font-size:12px;font-weight:400;"
        "color:var(--sr-text2);}"
        ".kv span{color:var(--sr-text);}"
        ".meta-block{padding:6px 0 20px;border-bottom:1px solid var(--sr-border);}"
        "ul.tags{list-style:none;padding-top:10px;}"
        "ul.tags li{display:inline-block;border:1px solid var(--sr-border);"
        "border-radius:999px;padding:3px 10px;font-size:12px;color:var(--sr-text2);"
        "margin:0 6px 6px 0;}"
        "ul.tags code{font-size:11px;color:var(--sr-text2);margin-left:6px;}"
        "table{width:100%;border-collapse:collapse;font-size:13px;margin-top:6px;}"
        "td{padding:8px 0;border-bottom:1px solid var(--sr-border);vertical-align:top;"
        "word-break:break-all;}"
        "tr:last-child td{border-bottom:none;}"
        "td.k{color:var(--sr-text2);width:38%;font-size:12px;}"
        "td.v{color:var(--sr-text);}"
        ".muted{color:var(--sr-text2);font-size:13px;padding-top:8px;}"
        "section{margin-top:32px;}"
        ".footer{font-size:12px;color:var(--sr-text2);text-align:center;"
        "margin-top:40px;padding-top:20px;border-top:1px solid var(--sr-border);}"
        "</style></head><body><div class=\"sr-page\">"
        "<div class=\"sr-h1\">{{title}}</div>"
        "<p class=\"sr-sub\">{{hint}}</p>"
        "<div class=\"meta-block\">"
        "<div class=\"kv\"><b>{{format_label}}</b><span>{{format_name}}</span></div>"
        "<div class=\"kv\"><b>{{version_label}}</b><span>{{version}}</span></div>"
        "</div>"
        "<section><div class=\"sr-section\">{{features_label}}</div>{{features_html}}</section>"
        "<section><div class=\"sr-section\">{{raw_label}}</div>{{raw_html}}</section>"
        "<p class=\"footer\">{{footer}}</p>"
        "</div></body></html>";
}

// 单遍占位符替换：扫描模板自身的 {{key}}，替换值不再参与后续扫描。
// 顺序 replace_all 会让书内容（如标题里的 {{footer}}）被二次替换成模板文本。
inline std::string render_template_once(
    const std::string& tpl,
    const std::vector<std::pair<std::string, std::string>>& subs)
{
    std::string out;
    out.reserve(tpl.size() + 512);
    std::size_t i = 0;
    while (i < tpl.size()) {
        const std::size_t open = tpl.find("{{", i);
        if (open == std::string::npos) {
            out.append(tpl, i, std::string::npos);
            break;
        }
        out.append(tpl, i, open - i);
        const std::size_t close = tpl.find("}}", open + 2);
        if (close == std::string::npos) {
            out.append(tpl, open, std::string::npos);
            break;
        }
        const std::string key = tpl.substr(open + 2, close - open - 2);
        bool replaced = false;
        for (const auto& kv : subs) {
            if (kv.first == key) {
                out += kv.second;
                replaced = true;
                break;
            }
        }
        if (!replaced) out.append(tpl, open, close + 2 - open);
        i = close + 2;
    }
    return out;
}

// ---------- 双语回退文案（lang 表缺键时仍可用；测试不依赖 lang 初始化） ----------
struct LabelSet {
    const char* title;
    const char* hint;
    const char* format_label;
    const char* version_label;
    const char* version_unknown;
    const char* features_label;
    const char* no_features;
    const char* raw_label;
    const char* no_raw;
    const char* footer;
};

inline LabelSet labels(bool english)
{
    if (english) {
        return {
            "Book Information",
            "Format details provided by the current book parser, for reading diagnostics only.",
            "Format", "Version", "none",
            "Supported Features", "No recognized features reported by this parser.",
            "Parser Details", "No raw parser data available.",
            "SimpleReader - read locally, read freely."
        };
    }
    return {
        "书籍特性",
        "以下信息由当前书籍解析器提供，仅供阅读诊断参考。",
        "格式", "版本", "无",
        "支持特性", "当前解析器未报告已识别特性。",
        "解析详情", "无解析器原始数据。",
        "SimpleReader —— 本地阅读，自由阅读。"
    };
}

// 能力键展示文案的唯一权威源是 assets/lang 的 bookfmt.<key>（C26）：
// 本组件不再内置第二份文案表；缺键时回退为原始键（已转义）。
inline std::string feature_label(const std::string& key)
{
    const std::string lk = "bookfmt." + key;
    return lang::tr_or(lk.c_str(), key.c_str());
}

inline std::string lang_or(const char* key, const char* fallback)
{
    return lang::tr_or(key, fallback);
}

// 由 BookFormatInfo 生成变量。use_lang=true 时以 lang 表覆盖内建回退。
inline BookInfoVars vars_from(const BookFormatInfo& info, bool english, bool use_lang)
{
    const LabelSet s = labels(english);
    BookInfoVars v;
    v.lang = english ? lang::kEnUS : lang::kZhCN;
    v.title           = s.title;
    v.hint            = s.hint;
    v.format_label    = s.format_label;
    v.version_label   = s.version_label;
    v.version_unknown = s.version_unknown;
    v.features_label  = s.features_label;
    v.raw_label       = s.raw_label;
    v.footer          = s.footer;

    if (use_lang) {
        const std::string code = lang::current_code();
        if (!code.empty()) v.lang = code;
        v.title          = lang_or("ui.bookinfo.title", s.title);
        v.hint           = lang_or("ui.bookinfo.hint", s.hint);
        v.format_label   = lang_or("ui.bookinfo.format", s.format_label);
        v.version_label  = lang_or("ui.bookinfo.version", s.version_label);
        v.version_unknown= lang_or("ui.bookinfo.version_unknown", s.version_unknown);
        v.features_label = lang_or("ui.bookinfo.features", s.features_label);
        v.raw_label      = lang_or("ui.bookinfo.raw", s.raw_label);
        v.footer         = lang_or("ui.bookinfo.footer", s.footer);
    }

    // 空态安全：format_name 为空用占位串，version 为空用 "无/None"。
    v.format_name = info.format_name.empty() ? v.version_unknown : info.format_name;
    v.version     = info.format_version.empty() ? v.version_unknown : info.format_version;

    // features → 本地化标签 + 原始键（未知键走 lang 覆盖，再回退内建表）。
    if (info.features.empty()) {
        // 空态文案与 features 项同口径：use_lang 才查 lang 表，否则用内建双语
        //（否则英文档被 lang 表的中文覆盖，测试双语断言失真）。
        const std::string nf = use_lang ? lang_or("ui.bookinfo.no_features", s.no_features)
                                        : s.no_features;
        v.features_html = "<p class=\"muted\">" + escape_html(nf) + "</p>";
    } else {
        std::string rows = "<ul class=\"tags\">";
        for (const auto& key : info.features) {
            const std::string label = feature_label(key);
            rows += "<li><span>" + escape_html(label) + "</span>"
                    "<code>" + escape_html(key) + "</code></li>";
        }
        rows += "</ul>";
        v.features_html = std::move(rows);
    }

    // raw_info 键值表（map 有序，键/值一律转义）。
    if (info.raw_info.empty()) {
        const std::string nr = use_lang ? lang_or("ui.bookinfo.no_raw", s.no_raw)
                                        : s.no_raw;
        v.raw_html = "<p class=\"muted\">" + escape_html(nr) + "</p>";
    } else {
        std::string rows = "<table>";
        for (const auto& kv : info.raw_info) {
            rows += "<tr><td class=\"k\">" + escape_html(kv.first)
                  + "</td><td class=\"v\">" + escape_html(kv.second) + "</td></tr>";
        }
        rows += "</table>";
        v.raw_html = std::move(rows);
    }
    return v;
}

inline BookInfoVars make_vars(bool english)
{
    return vars_from(BookFormatInfo{}, english, false);
}

// 当前语言版本（app 侧入口）。
inline BookInfoVars vars_from_book(const BookFormatInfo& info)
{
    const bool english = lang::current_code().rfind("zh", 0) != 0;
    return vars_from(info, english, true);
}

// 纯渲染：所有动态字段转义；模板占位符零残留。
inline std::string book_info_page_html(const BookInfoVars& v)
{
    const std::vector<std::pair<std::string, std::string>> subs = {
        {"lang",           escape_html(v.lang)},
        {"title",          escape_html(v.title)},
        {"hint",           escape_html(v.hint)},
        {"format_label",   escape_html(v.format_label)},
        {"format_name",    escape_html(v.format_name)},
        {"version_label",  escape_html(v.version_label)},
        {"version",        escape_html(v.version)},
        {"features_label", escape_html(v.features_label)},
        {"features_html",  v.features_html},   // 拼装阶段已逐字段转义
        {"raw_label",      escape_html(v.raw_label)},
        {"raw_html",       v.raw_html},        // 拼装阶段已逐字段转义
        {"footer",         escape_html(v.footer)},
    };
    return render_template_once(template_html(), subs);
}

// 无头测试便捷入口：显式语言，不依赖 lang 表初始化。
inline std::string book_info_page_html(const BookFormatInfo& info, bool english)
{
    return book_info_page_html(vars_from(info, english, false));
}

// 当前语言入口（app 侧接线）。
inline std::string book_info_page_html(const BookFormatInfo& info)
{
    return book_info_page_html(vars_from_book(info));
}

} // namespace bookinfopage
