// MediaFallback.h —— EPUB 媒体元素降级占位（A5-5）中性层。
//
// litehtml 不识别 video / audio / iframe，原元素渲染为空白且无任何提示。本模块在章节
// HTML 进入排版前，把这三类元素整体替换为可读占位 <span>（类名 sr-media-fallback），
// 标注媒体类型；不拉起播放器/外部浏览器，不伪造图形。纯标准库，零平台 / 后端依赖。
#pragma once

#include <cctype>
#include <string>

namespace srhtml {

namespace detail {

inline bool ci_eq(char a, char b) {
    return std::tolower(static_cast<unsigned char>(a)) ==
           std::tolower(static_cast<unsigned char>(b));
}

// 定位形如 <video ...> 的开标签起点（后随空白/`>`/`/`）；返回 npos 表示无。
inline size_t find_tag_open(const std::string& html, size_t from, const char* tag) {
    const size_t tlen = std::string(tag).size();
    for (size_t i = from; i + 1 + tlen <= html.size(); ++i) {
        if (html[i] != '<') continue;
        bool match = true;
        for (size_t k = 0; k < tlen; ++k)
            if (!ci_eq(html[i + 1 + k], tag[k])) { match = false; break; }
        if (!match) continue;
        const char nxt = i + 1 + tlen < html.size() ? html[i + 1 + tlen] : '>';
        if (nxt == ' ' || nxt == '>' || nxt == '/' || nxt == '\t' || nxt == '\n')
            return i;
    }
    return std::string::npos;
}

// 定位 </tag> 闭标签（大小写不敏感）。
inline size_t find_tag_close(const std::string& html, size_t from, const char* tag) {
    const size_t tlen = std::string(tag).size();
    for (size_t i = from; i + 2 + tlen <= html.size(); ++i) {
        if (html[i] != '<' || html[i + 1] != '/') continue;
        bool match = true;
        for (size_t k = 0; k < tlen; ++k)
            if (!ci_eq(html[i + 2 + k], tag[k])) { match = false; break; }
        if (match && html[i + 2 + tlen] == '>') return i;
    }
    return std::string::npos;
}

} // namespace detail

// 把整段 HTML 中 video / audio / iframe 元素替换为占位文本 span。返回新 HTML 与计数。
struct MediaFallbackResult {
    std::string html;
    int video = 0;
    int audio = 0;
    int iframe = 0;
};

inline MediaFallbackResult replace_media_placeholders(const std::string& html) {
    MediaFallbackResult r;
    r.html = html;

    struct Tag { const char* name; const char* label; int* count; };
    const Tag tags[] = {
        { "video",  "视频",   &r.video },
        { "audio",  "音频",   &r.audio },
        { "iframe", "嵌入页面", &r.iframe },
    };

    std::string out;
    size_t from = 0;
    bool changed = false;
    while (from < r.html.size()) {
        size_t best = std::string::npos;
        const Tag* best_tag = nullptr;
        for (const auto& t : tags) {
            const size_t p = detail::find_tag_open(r.html, from, t.name);
            if (p != std::string::npos && (best == std::string::npos || p < best)) {
                best = p;
                best_tag = &t;
            }
        }
        if (best == std::string::npos) break;

        size_t open_end = r.html.find('>', best);
        if (open_end == std::string::npos) break;
        const bool self_closed = r.html[open_end - 1] == '/';
        size_t close_end = open_end + 1;
        if (!self_closed) {
            const size_t c = detail::find_tag_close(r.html, open_end + 1, best_tag->name);
            if (c == std::string::npos) break;
            close_end = c + 2 + std::string(best_tag->name).size() + 1; // </tag>
        }

        out.append(r.html, from, best - from);
        out += "<span class=\"sr-media-fallback\">[";
        out += best_tag->label;
        out += "]</span>";
        ++(*best_tag->count);
        changed = true;
        from = close_end;
    }
    if (changed) out.append(r.html, from, r.html.size() - from);
    else out = r.html;
    r.html = std::move(out);
    return r;
}

} // namespace srhtml
