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

struct FeatureItem {
    std::string key;    // ASCII 稳定标识（bookfmt::k*）
    std::string label;  // 本地化展示文案
};

struct RawItem {
    std::string key;
    std::string value;
};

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
inline const char* template_html()
{
    return
        "<!DOCTYPE html><html lang=\"{{lang}}\"><head><meta charset=\"utf-8\">"
        "<style>"
        "*{margin:0;padding:0;box-sizing:border-box;}"
        "body{background:var(--sr-bg);color:var(--sr-text);font-family:sans-serif;"
        "line-height:1.7;padding:38px 52px;}"
        ".wrap{max-width:860px;margin:0 auto;}"
        "h1{font-family:Georgia,'Times New Roman',serif;font-size:28px;"
        "color:var(--sr-accent);margin-bottom:6px;}"
        ".lead{font-size:13px;color:var(--sr-text2);margin-bottom:26px;}"
        "section{background:var(--sr-card);border:1px solid var(--sr-border);"
        "border-radius:10px;padding:16px 20px;margin-bottom:14px;}"
        "h2{font-size:15px;color:var(--sr-accent);margin-bottom:10px;"
        "border-bottom:1px solid var(--sr-border);padding-bottom:6px;}"
        ".kv{display:flex;flex-wrap:wrap;gap:8px 22px;font-size:14px;}"
        ".kv b{color:var(--sr-text2);font-weight:normal;min-width:56px;}"
        ".kv span{color:var(--sr-text);}"
        "ul.tags{list-style:none;display:flex;flex-wrap:wrap;gap:8px;}"
        "ul.tags li{background:var(--sr-inset);border:1px solid var(--sr-border);"
        "border-radius:14px;padding:5px 12px;font-size:13px;color:var(--sr-text);}"
        "ul.tags code{color:var(--sr-text2);font-size:11px;margin-left:6px;}"
        "table{width:100%;border-collapse:collapse;font-size:13px;}"
        "td{padding:6px 8px;border-bottom:1px solid var(--sr-border);"
        "vertical-align:top;word-break:break-all;}"
        "td.k{color:var(--sr-text2);width:38%;}"
        "td.v{color:var(--sr-text);}"
        ".muted{color:var(--sr-text2);font-size:13px;font-style:italic;}"
        ".footer{font-size:12px;color:var(--sr-text2);text-align:center;margin-top:22px;}"
        "</style></head><body><div class=\"wrap\">"
        "<h1>{{title}}</h1><p class=\"lead\">{{hint}}</p>"
        "<section><h2>{{format_label}}</h2><div class=\"kv\">"
        "<span><b>{{format_label}}</b><span>{{format_name}}</span></span>"
        "<span><b>{{version_label}}</b><span>{{version}}</span></span>"
        "</div></section>"
        "<section><h2>{{features_label}}</h2>{{features_html}}</section>"
        "<section><h2>{{raw_label}}</h2>{{raw_html}}</section>"
        "<p class=\"footer\">{{footer}}</p>"
        "</div></body></html>";
}

inline void replace_all(std::string& src, const std::string& key, const std::string& value)
{
    if (key.empty()) return;
    std::size_t pos = 0;
    while ((pos = src.find(key, pos)) != std::string::npos) {
        src.replace(pos, key.size(), value);
        pos += value.size();
    }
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

// 19 个 bookfmt::k* 能力键的双语文案（Book.h 实际定义 19 个；按 key 映射）。
inline const char* feature_label(const std::string& key, bool english)
{
    struct Entry { const char* key; const char* zh; const char* en; };
    static const Entry kTable[] = {
        { bookfmt::kEncryption,     "内容加密 / DRM",     "Encryption / DRM" },
        { bookfmt::kTextLayer,      "可提取文本层",         "Extractable text layer" },
        { bookfmt::kTextZones,      "文本坐标区（可划选）", "Text zones (selectable)" },
        { bookfmt::kScript,         "内嵌脚本",             "Embedded scripts" },
        { bookfmt::kOutline,        "章节大纲",             "Chapter outline" },
        { bookfmt::kTocHierarchy,   "多级目录",             "Hierarchical TOC" },
        { bookfmt::kPaged,          "分页阅读",             "Paged layout" },
        { bookfmt::kReflow,         "流式重排",             "Reflowable layout" },
        { bookfmt::kFixedLayout,    "固定版式（FXL）",      "Fixed layout (FXL)" },
        { bookfmt::kProgressive,    "渐进解码",             "Progressive decoding" },
        { bookfmt::kCover,          "封面",                 "Cover image" },
        { bookfmt::kMetadata,       "元数据",               "Metadata" },
        { bookfmt::kCss,            "样式表（CSS）",        "Cascading stylesheets" },
        { bookfmt::kFont,           "内嵌字体",             "Embedded fonts" },
        { bookfmt::kImageOnly,      "纯图像序列",           "Image-only pages" },
        { bookfmt::kCompression,    "内容压缩",             "Compression" },
        { bookfmt::kEncodingDetect, "编码自动探测",         "Encoding detection" },
        { bookfmt::kRtl,            "右开阅读方向",         "Right-to-left reading" },
        { bookfmt::kGfm,            "GFM Markdown 方言",    "GFM Markdown dialect" },
    };
    for (const auto& e : kTable) {
        if (key == e.key) return english ? e.en : e.zh;
    }
    return key.c_str();  // 未知键原样展示（已转义）
}

inline std::string lang_or(const char* key, const char* fallback)
{
    const std::string tr = lang::tr(key);
    return (!tr.empty() && tr != key) ? tr : fallback;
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
            std::string label = feature_label(key, english);
            if (use_lang) {
                const std::string lk = "bookfmt." + key;
                label = lang_or(lk.c_str(), label.c_str());
            }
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
    const bool english = std::string(lang::current_code()).rfind("zh", 0) != 0;
    return vars_from(info, english, true);
}

// 纯渲染：所有动态字段转义；模板占位符零残留。
inline std::string book_info_page_html(const BookInfoVars& v)
{
    std::string out = template_html();
    replace_all(out, "{{lang}}",           escape_html(v.lang));
    replace_all(out, "{{title}}",          escape_html(v.title));
    replace_all(out, "{{hint}}",           escape_html(v.hint));
    replace_all(out, "{{format_label}}",   escape_html(v.format_label));
    replace_all(out, "{{format_name}}",    escape_html(v.format_name));
    replace_all(out, "{{version_label}}",  escape_html(v.version_label));
    replace_all(out, "{{version}}",        escape_html(v.version));
    replace_all(out, "{{features_label}}", escape_html(v.features_label));
    replace_all(out, "{{features_html}}",  v.features_html);   // 拼装阶段已逐字段转义
    replace_all(out, "{{raw_label}}",      escape_html(v.raw_label));
    replace_all(out, "{{raw_html}}",       v.raw_html);        // 拼装阶段已逐字段转义
    replace_all(out, "{{footer}}",         escape_html(v.footer));
    return out;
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
