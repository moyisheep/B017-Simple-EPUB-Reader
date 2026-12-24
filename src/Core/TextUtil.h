#pragma once

// Core/TextUtil.h —— 纯标准库文本转义（core / render / appcore / app_wx 共用）。
// 全仓唯一 HTML/XML 转义实现（C26：同一事实只留一份权威实现）。
// 实体表固定 &amp; &lt; &gt; &quot; &#39;：&#39; 在 HTML4 / HTML5 / XML / XHTML 都有效，
// &apos; 只在 XML / XHTML 有效。旧 Core/ToolsText.cpp 的 &apos; 是漂移，已并回这里。
// 差异轴只有「转不转双引号、转不转单引号」两档，由 HtmlEscape 枚举给出，共享体不按调用方分支。

#include <string>

namespace textutil {

enum class HtmlEscape {
    Markup,     // & < >
    Attribute,  // & < > "
    Full,       // & < > " '
};

inline void append_escaped_html(std::string& out, const std::string& s, HtmlEscape mode)
{
    const bool quote = mode != HtmlEscape::Markup;
    const bool apos = mode == HtmlEscape::Full;
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': if (quote) out += "&quot;"; else out.push_back(c); break;
        case '\'': if (apos) out += "&#39;"; else out.push_back(c); break;
        default: out.push_back(c); break;
        }
    }
}

inline std::string escape_html(const std::string& s, HtmlEscape mode = HtmlEscape::Full)
{
    std::string out;
    out.reserve(s.size() + 16);
    append_escaped_html(out, s, mode);
    return out;
}

}  // namespace textutil
