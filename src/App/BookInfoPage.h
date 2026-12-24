#pragma once

// ============================================================
// BookInfoPage.height —— 书籍特性页 HTML 模板与数据绑定
//
// 设计要点：
//   * header-only（inline），不新增 .cpp —— cmake/tests_features.cmake 由
//     "cmake 接线" 批次独占，本组件不触碰构建文件；test_html_panel 直接 include
//     即可得到断言能力，app_wx 的 Panels.cpp 同样直接 include。
//   * 无 wx 依赖：纯字符串拼装 + HTML 转义，可被无头测试链接。
//   * 数据源：Book.height 的 BookFormatInfo（format_name / format_version /
//     features / raw_info）；本页只负责本地化与展示，不改 Book/**。
//   * 模板占位符 {{key}} 全量替换；所有动态字段统一 escape_html 防注入。
//   * 布局口径（design-spec-v1 §2/§3）：字号只落 20/15/13/12 档，间距只落
//     4/8/12/16/24/32/40/48，胶囊圆角 999（h÷2）为唯一特例。
// ============================================================

#include "../Book/Book.h"
#include "../Core/Lang.h"
#include "../Core/TextUtil.h"

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace bookinfopage {

// 与 htmlpanel::escape_html / aboutpage::escape_html 同语义（& < > " '），
// 实现在 Core/TextUtil.height（全仓唯一，SIMP-109 收敛）。
inline std::string escape_html(const std::string& s)
{
    return textutil::escape_html(s);
}

// 能力键归组（19 个 bookfmt::k* → 4 组，每组 ≤6）：
//   0 内容与解析：encryption/text_layer/text_zones/script/compression/progressive
//   1 阅读布局：outline/toc_hierarchy/paged/reflow/fixed_layout
//   2 资源与样式：cover/metadata/css/font/image_only
//   3 文本与语言：encoding_detect/rtl/gfm（未知键也落这一组）
inline constexpr int kGroupCount = 4;

inline int feature_group(const std::string& key)
{
    struct Entry { const char* key; int group; };
    static const Entry kGroups[] = {
        { bookfmt::kEncryption,     0 },
        { bookfmt::kTextLayer,      0 },
        { bookfmt::kTextZones,      0 },
        { bookfmt::kScript,         0 },
        { bookfmt::kCompression,    0 },
        { bookfmt::kProgressive,    0 },
        { bookfmt::kOutline,        1 },
        { bookfmt::kTocHierarchy,   1 },
        { bookfmt::kPaged,          1 },
        { bookfmt::kReflow,         1 },
        { bookfmt::kFixedLayout,    1 },
        { bookfmt::kCover,          2 },
        { bookfmt::kMetadata,       2 },
        { bookfmt::kCss,            2 },
        { bookfmt::kFont,           2 },
        { bookfmt::kImageOnly,      2 },
        { bookfmt::kEncodingDetect, 3 },
        { bookfmt::kRtl,            3 },
        { bookfmt::kGfm,            3 },
    };
    for (const auto& e : kGroups) {
        if (key == e.key) return e.group;
    }
    return 3;
}

struct BookInfoVars {
    std::string lang = "zh-CN";   // 文档/书目语言（书语言优先，缺省回退 UI 语言）
    std::string title;
    std::string hint;
    std::string format_label;
    std::string format_name;
    std::string format_class;
    std::string version_label;
    std::string version;
    std::string version_class;
    std::string features_label;
    std::string features_html;  // 已拼装并转义的胶囊分组片段
    std::string raw_label;
    std::string raw_html;       // 已拼装并转义的 <tr> 片段
    std::string copy_label;
    std::string copy_class;
    std::string footer;
};

// 模板（供测试断言占位符完整性）。features_html/raw_html 为预转义片段。
// 视觉口径（静墨）：标题 + 导语 + 格式信息 + 分组特性胶囊 + 解析明细表 + 纯文字复制。
inline const char* template_html()
{
    return
        "<!DOCTYPE html><html lang=\"{{lang}}\"><head><meta charset=\"utf-8\">"
        "<style>"
        "*{margin:0;padding:0;box-sizing:border-box;}"
        "body{margin:0;font-size:13px;line-height:20px;}"
        ".sr-page{max-width:560px;}"
        ".sr-sub{margin:0 0 24px;}"
        ".kv{padding:8px 0;font-size:13px;line-height:20px;}"
        ".kv b{display:inline-block;min-width:96px;font-size:12px;font-weight:400;"
        "color:var(--sr-text2);}"
        ".kv span{color:var(--sr-text);}"
        ".meta-block{padding:8px 0 24px;border-bottom:1px solid var(--sr-border);}"
        ".sr-section{font-size:15px;font-weight:600;line-height:20px;"
        "color:var(--sr-text2);margin:32px 0 8px;padding-bottom:8px;"
        "border-bottom:1px solid var(--sr-border);}"
        ".tag-group{margin-top:16px;}"
        ".tag-group-title{font-size:12px;line-height:16px;color:var(--sr-text2);"
        "margin-bottom:8px;}"
        "ul.tags{list-style:none;padding-top:0;}"
        "ul.tags li{display:inline-block;border:1px solid var(--sr-border);"
        "border-radius:999px;padding:4px 12px;font-size:12px;line-height:18px;"
        "color:var(--sr-text);margin:0 8px 8px 0;}"
        "ul.tags code{font-size:12px;color:var(--sr-text2);margin-left:8px;}"
        "table{width:100%;border-collapse:collapse;font-size:13px;margin-top:8px;}"
        "td{padding:8px 0;border-bottom:1px solid var(--sr-border);vertical-align:top;"
        "overflow-wrap:anywhere;word-break:normal;}"
        "tr:last-child td{border-bottom:none;}"
        "td.k{color:var(--sr-text2);width:38%;font-size:12px;line-height:18px;"
        "font-family:Consolas,\"Cascadia Mono\",monospace;}"
        "td.k code{font-size:12px;color:var(--sr-text2);}"
        "td.v{color:var(--sr-text);line-height:20px;}"
        ".state{color:var(--sr-text2);}"
        ".muted{color:var(--sr-text2);font-size:13px;padding-top:8px;}"
        "section{margin-top:32px;}"
        ".actions{margin-top:24px;}"
        ".copy-link{font-size:12px;color:var(--sr-text2);text-decoration:none;"
        "cursor:pointer;}"
        ".copy-link.copied{color:var(--sr-text);}"
        ".footer{font-size:12px;color:var(--sr-text2);text-align:center;"
        "margin-top:40px;padding-top:16px;border-top:1px solid var(--sr-border);}"
        "</style></head><body><div class=\"sr-page\">"
        "<div class=\"sr-h1\">{{title}}</div>"
        "<p class=\"sr-sub\">{{hint}}</p>"
        "<div class=\"meta-block\">"
        "<div class=\"kv\"><b>{{format_label}}</b>"
        "<span class=\"{{format_class}}\" lang=\"{{lang}}\">{{format_name}}</span></div>"
        "<div class=\"kv\"><b>{{version_label}}</b>"
        "<span class=\"{{version_class}}\" lang=\"{{lang}}\">{{version}}</span></div>"
        "</div>"
        "<section><div class=\"sr-section\">{{features_label}}</div>{{features_html}}</section>"
        "<section><div class=\"sr-section\">{{raw_label}}</div>{{raw_html}}</section>"
        "<p class=\"actions\"><a class=\"copy-link {{copy_class}}\" "
        "href=\"sr://bookinfo/copy\">{{copy_label}}</a></p>"
        "<p class=\"footer\">{{footer}}</p>"
        "</div></body></html>";
}

// 单遍模板替换（SIMP-110）：一次扫描，替换入的值不会被再次当作占位符展开。
inline std::string render_template_once(
    const std::string& tpl,
    const std::vector<std::pair<std::string, std::string>>& subs)
{
    std::string out;
    out.reserve(tpl.size() + 512);
    std::size_t i = 0;
    while (i < tpl.size()) {
        const std::size_t open = tpl.find("{{", i);
        if (open == std::string::npos) { out.append(tpl, i, std::string::npos); break; }
        out.append(tpl, i, open - i);
        const std::size_t close = tpl.find("}}", open + 2);
        if (close == std::string::npos) { out.append(tpl, open, std::string::npos); break; }
        const std::string key = tpl.substr(open + 2, close - open - 2);
        bool replaced = false;
        for (const auto& kv : subs) {
            if (kv.first == key) { out += kv.second; replaced = true; break; }
        }
        if (!replaced) out.append(tpl, open, close - open + 2);
        i = close + 2;
    }
    return out;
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
    const char* state_not_provided;
    const char* state_not_applicable;
    const char* state_unreadable;
    const char* features_label;
    const char* no_features;
    const char* raw_label;
    const char* no_raw;
    const char* copy;
    const char* copied;
    const char* footer;
    const char* group[kGroupCount];
};

inline LabelSet labels(bool english)
{
    if (english) {
        return {
            "Book Information",
            "Format details provided by the current book parser, for reading diagnostics only.",
            "Format", "Version",
            "Not provided", "Not applicable", "Unreadable",
            "Supported Features", "No recognized features reported by this parser.",
            "Parser Details", "No raw parser data available.",
            "Copy parser details", "Copied",
            "SimpleReader - read locally, read freely.",
            { "Content & parsing", "Reading layout", "Resources & styling", "Text & language" }
        };
    }
    return {
        "书籍特性",
        "以下信息由当前书籍解析器提供，仅供阅读诊断参考。",
        "格式", "版本",
        "未提供", "不适用", "无法读取",
        "支持特性", "当前解析器未报告已识别特性。",
        "解析详情", "无解析器原始数据。",
        "复制解析明细", "已复制",
        "SimpleReader —— 本地阅读，自由阅读。",
        { "内容与解析", "阅读布局", "资源与样式", "文本与语言" }
    };
}

// 19 个 bookfmt::k* 能力键的双语文案（Book.height 实际定义 19 个；按 key 映射）。
// use_lang=true 时优先取 lang 表的 bookfmt.<key>；缺键时回退内建双语表
// （无头测试用 use_lang=false，不依赖运行目录下有没有 lang/ 文件）。
inline const char* feature_label(const std::string& key, bool english = false, bool use_lang = true)
{
    struct Entry { const char* key; const char* zh; const char* en; };
    static const Entry kTable[] = {
        { bookfmt::kEncryption,     "内容加密 / DRM",     "Encryption / DRM" },
        { bookfmt::kTextLayer,      "可提取文本层",         "Extractable text layer" },
        { bookfmt::kTextZones,      "文本坐标区（可划选）", "Text zones (selectable)" },
        { bookfmt::kScript,         "内嵌脚本（不执行）",   "Embedded scripts (not run)" },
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
        if (key == e.key) {
            if (use_lang) {
                const std::string lk = "bookfmt." + key;
                const char* tr = lang::tr_or(lk.c_str(), nullptr);
                if (tr && lk != tr) return tr;
            }
            return english ? e.en : e.zh;
        }
    }
    return key.c_str();  // 未知键原样展示（已转义）
}

inline std::string lang_or(const char* key, const char* fallback)
{
    const std::string tr = lang::tr(key);
    return (!tr.empty() && tr != key) ? tr : fallback;
}

// 版本号对哪些容器格式「不适用」：CBZ/TXT/HTML/Markdown 没有版本声明字段。
// （CBZ 无版本、HTML/Markdown 无版本；与各解析器 format_info 的实际情况一致。）
inline bool version_not_applicable(const std::string& format_name)
{
    std::string up;
    up.reserve(format_name.size());
    for (char c : format_name) {
        up.push_back((c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c);
    }
    return up == "CBZ" || up == "TXT" || up == "HTML" || up == "MARKDOWN";
}

// UTF-8 截断到最多 max_chars 个码点；发生截断时尾部加 U+2026（…）。
inline std::string truncate_utf8(const std::string& s, std::size_t max_chars)
{
    std::size_t chars = 0;
    for (std::size_t i = 0; i < s.size(); ) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (i + step > s.size()) step = 1;
        ++chars;
        if (chars > max_chars) {
            return s.substr(0, i) + "\xE2\x80\xA6";
        }
        i += step;
    }
    return s;
}

// 由 BookFormatInfo 生成变量。use_lang=true 时以 lang 表覆盖内建回退；
// book_lang 非空时 <html lang> 用书语言（而非 UI 语言）。
inline BookInfoVars vars_from(const BookFormatInfo& info, bool english, bool use_lang,
                              const std::string& book_lang = "", bool copied = false)
{
    const LabelSet s = labels(english);
    BookInfoVars v;
    const std::string ui_lang = use_lang && !lang::current_code().empty()
        ? lang::current_code()
        : (english ? lang::kEnUS : lang::kZhCN);
    v.lang = book_lang.empty() ? ui_lang : book_lang;
    v.title           = s.title;
    v.hint            = s.hint;
    v.format_label    = s.format_label;
    v.version_label   = s.version_label;
    v.features_label  = s.features_label;
    v.raw_label       = s.raw_label;
    v.copy_label      = copied ? s.copied : s.copy;
    v.copy_class      = copied ? "copied" : "";
    v.footer          = s.footer;

    if (use_lang) {
        v.title          = lang_or("ui.bookinfo.title", s.title);
        v.hint           = lang_or("ui.bookinfo.hint", s.hint);
        v.format_label   = lang_or("ui.bookinfo.format", s.format_label);
        v.version_label  = lang_or("ui.bookinfo.version", s.version_label);
        v.features_label = lang_or("ui.bookinfo.features", s.features_label);
        v.raw_label      = lang_or("ui.bookinfo.raw", s.raw_label);
        v.copy_label     = lang_or(copied ? "ui.bookinfo.copied" : "ui.bookinfo.copy",
                                   copied ? s.copied : s.copy);
        v.footer         = lang_or("ui.bookinfo.footer", s.footer);
    }

    const char* group_keys[kGroupCount] = {
        "ui.bookinfo.group_content", "ui.bookinfo.group_layout",
        "ui.bookinfo.group_resources", "ui.bookinfo.group_text"
    };
    std::array<std::string, kGroupCount> group_labels;
    for (int i = 0; i < kGroupCount; ++i) {
        group_labels[static_cast<std::size_t>(i)] = use_lang
            ? lang_or(group_keys[i], s.group[i])
            : std::string(s.group[i]);
    }

    // 三态：未提供 / 无法读取 / 不适用（空值不再一律塌成「无」）。
    const std::string unreadable = use_lang
        ? lang_or("ui.bookinfo.unreadable", s.state_unreadable) : s.state_unreadable;
    const std::string not_provided = use_lang
        ? lang_or("ui.bookinfo.not_provided", s.state_not_provided) : s.state_not_provided;
    const std::string not_applicable = use_lang
        ? lang_or("ui.bookinfo.not_applicable", s.state_not_applicable) : s.state_not_applicable;

    if (info.format_name.empty()) {
        v.format_name = unreadable;
        v.format_class = "state";
    } else {
        v.format_name = info.format_name;
        v.format_class = "";
    }

    if (!info.format_version.empty()) {
        v.version = info.format_version;
        v.version_class = "";
    } else if (info.format_name.empty()) {
        v.version = unreadable;
        v.version_class = "state";
    } else if (version_not_applicable(info.format_name)) {
        v.version = not_applicable;
        v.version_class = "state";
    } else {
        v.version = not_provided;
        v.version_class = "state";
    }

    // features → 本地化标签，按 4 组渲染；每组只渲染非空组，单组 ≤6 颗。
    if (info.features.empty()) {
        const std::string nf = use_lang ? lang_or("ui.bookinfo.no_features", s.no_features)
                                        : s.no_features;
        v.features_html = "<p class=\"muted\">" + escape_html(nf) + "</p>";
    } else {
        std::array<std::vector<std::string>, kGroupCount> buckets;
        for (const auto& key : info.features) {
            const int g = feature_group(key);
            const std::string label = feature_label(key, english, use_lang);
            const std::string elabel = escape_html(label);
            // 已知键只显示本地化标签（机器键在解析明细里出现一次，不再重复）；
            // 未知键无本地化文案，胶囊里只放 <code> 原键（text2 墨色）。
            std::string item = "<li>";
            if (label == key) item += "<code>" + escape_html(key) + "</code>";
            else item += "<span>" + elabel + "</span>";
            item += "</li>";
            buckets[static_cast<std::size_t>(g)].push_back(std::move(item));
        }
        std::string rows;
        for (int g = 0; g < kGroupCount; ++g) {
            const auto& items = buckets[static_cast<std::size_t>(g)];
            if (items.empty()) continue;
            rows += "<div class=\"tag-group\"><div class=\"tag-group-title\">"
                  + escape_html(group_labels[static_cast<std::size_t>(g)])
                  + "</div><ul class=\"tags\">";
            for (const auto& item : items) rows += item;
            rows += "</ul></div>";
        }
        v.features_html = std::move(rows);
    }

    // raw_info 键值表（map 有序，键/值一律转义；空值显式标注「未提供」）。
    if (info.raw_info.empty()) {
        const std::string nr = use_lang ? lang_or("ui.bookinfo.no_raw", s.no_raw)
                                        : s.no_raw;
        v.raw_html = "<p class=\"muted\">" + escape_html(nr) + "</p>";
    } else {
        std::string rows = "<table>";
        for (const auto& kv : info.raw_info) {
            std::string val_html;
            if (kv.second.empty()) {
                val_html = "<span class=\"state\">" + escape_html(not_provided) + "</span>";
            } else {
                val_html = escape_html(truncate_utf8(kv.second, 120));
            }
            rows += "<tr><td class=\"k\"><code>" + escape_html(kv.first)
                  + "</code></td><td class=\"v\">" + val_html + "</td></tr>";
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
inline BookInfoVars vars_from_book(const BookFormatInfo& info,
                                   const std::string& book_lang = "", bool copied = false)
{
    const bool english = lang::current_code().rfind("zh", 0) != 0;
    return vars_from(info, english, true, book_lang, copied);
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
        {"format_class",   escape_html(v.format_class)},
        {"version_label",  escape_html(v.version_label)},
        {"version",        escape_html(v.version)},
        {"version_class",  escape_html(v.version_class)},
        {"features_label", escape_html(v.features_label)},
        {"features_html",  v.features_html},   // 拼装阶段已逐字段转义
        {"raw_label",      escape_html(v.raw_label)},
        {"raw_html",       v.raw_html},        // 拼装阶段已逐字段转义
        {"copy_label",     escape_html(v.copy_label)},
        {"copy_class",     escape_html(v.copy_class)},
        {"footer",         escape_html(v.footer)},
    };
    return render_template_once(template_html(), subs);
}

// 无头测试便捷入口：显式语言，不依赖 lang 表初始化。
inline std::string book_info_page_html(const BookFormatInfo& info, bool english,
                                       const std::string& book_lang = "")
{
    return book_info_page_html(vars_from(info, english, false, book_lang));
}

// 当前语言入口（app 侧接线）。
inline std::string book_info_page_html(const BookFormatInfo& info,
                                       const std::string& book_lang = "",
                                       bool copied = false)
{
    return book_info_page_html(vars_from_book(info, book_lang, copied));
}

} // namespace bookinfopage
