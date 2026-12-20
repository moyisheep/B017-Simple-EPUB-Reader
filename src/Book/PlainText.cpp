#include "PlainText.h"

#include <cctype>

namespace booktext {

std::string from_html(std::string_view html)
{
    std::string out;
    out.reserve(html.size());
    bool in_tag = false;
    int block = 0; // 1=<style> 2=<script>：整块文本不进纯文本
    for (size_t i = 0; i < html.size(); ++i) {
        const char ch = html[i];
        if (ch == '<') {
            size_t j = i + 1;
            bool close = false;
            if (j < html.size() && html[j] == '/') { close = true; ++j; }
            while (j < html.size() && std::isspace(static_cast<unsigned char>(html[j]))) ++j;
            size_t k = j;
            while (k < html.size() && std::isalpha(static_cast<unsigned char>(html[k]))) ++k;
            std::string tag;
            for (size_t t = j; t < k; ++t)
                tag += static_cast<char>(std::tolower(static_cast<unsigned char>(html[t])));
            if (close) { if (tag == "style" || tag == "script") block = 0; }
            else       { if (tag == "style") block = 1; else if (tag == "script") block = 2; }
            in_tag = true;
            continue;
        }
        if (ch == '>') { in_tag = false; continue; }
        if (in_tag) continue;
        if (block) continue;
        if (ch == '&') {
            if (html.compare(i, 5, "&amp;") == 0) { out += '&'; i += 4; continue; }
            if (html.compare(i, 4, "&lt;") == 0) { out += '<'; i += 3; continue; }
            if (html.compare(i, 4, "&gt;") == 0) { out += '>'; i += 3; continue; }
            if (html.compare(i, 6, "&nbsp;") == 0) { out += ' '; i += 5; continue; }
            if (html.compare(i, 6, "&quot;") == 0) { out += '"'; i += 5; continue; }
        }
        out += ch;
    }
    // 折叠空白
    std::string plain;
    plain.reserve(out.size());
    bool last_space = true;
    for (const char c : out) {
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!last_space) { plain += ' '; last_space = true; }
        } else {
            plain += c;
            last_space = false;
        }
    }
    return plain;
}

} // namespace booktext
