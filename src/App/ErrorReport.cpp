#include "ErrorReport.h"

#include "../Book/LoadFailure.h"
#include "../Book/TextUtil.h"      // bookutil::utf8_clip：按字节预算截断且停在整字符边界
#include "../Core/Lang.h"

#include <cstdio>

#ifndef SR_APP_VERSION
#define SR_APP_VERSION "1.0.0"
#endif
#ifndef SR_BUILD_TYPE
#define SR_BUILD_TYPE "Release"
#endif

namespace errorreport {
namespace {

std::string escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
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

void row(std::string& out, const char* key, const std::string& value, bool escape_value)
{
    if (value.empty()) return;
    out += "<tr><td class=\"err-k\">";
    out += escape(key);
    out += "</td><td class=\"err-v\">";
    out += escape_value ? escape(value) : value;
    out += "</td></tr>";
}

// 表格单元格内的软换行：按**原始**字符折行后逐段转义，再用 <br> 连接。
// 直接对已转义文本折行会把 `&amp;` 之类的实体从中间切断（`&am<br>p;` 是坏 HTML）。
std::string wrap_html(const std::string& text, std::size_t columns)
{
    if (text.empty() || columns == 0) return escape(text);

    std::string out;
    out.reserve(text.size() + text.size() / columns * 4 + 8);

    std::size_t column = 0;
    std::string segment;
    segment.reserve(columns * 2);

    for (std::size_t i = 0; i < text.size();) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::size_t width = 1;
        if (lead >= 0xF0)      width = 4;
        else if (lead >= 0xE0) width = 3;
        else if (lead >= 0xC0) width = 2;
        if (i + width > text.size()) width = text.size() - i;

        if (column >= columns) {
            out += escape(segment);
            out += "<br>";
            segment.clear();
            column = 0;
        }
        segment.append(text, i, width);
        ++column;
        i += width;
    }
    out += escape(segment);
    return out;
}

bool has_any(const notify::LoadFailureInfo& f)
{
    return f.kind != 0 || f.stage != 0 || !f.code.empty() || !f.file.empty() ||
           !f.message.empty() || !f.detail.empty();
}

// 事件文本的一行（key: value），空值不出行。
void line(std::string& out, const std::string& key, const std::string& value)
{
    if (value.empty()) return;
    out += key;
    out += ": ";
    out += value;
    out += '\n';
}

std::string tr_or(const char* key, const char* fallback)
{
    return std::string(lang::tr_or(key, fallback));
}

} // namespace

std::string stage_label(int stage)
{
    const char* code = bookfail::stage_name(static_cast<bookfail::LoadErrorStage>(stage));
    if (!code || !*code) return std::string();
    const std::string key = std::string("msg.err.stage.") + code;
    return std::string(lang::tr_or(key.c_str(), code));
}

std::string meta_rows(const notify::LoadFailureInfo& failure)
{
    std::string out;
    if (!has_any(failure)) return out;

    std::string code = failure.code;
    if (code.empty()) code = bookfail::default_code(failure.kind);

    row(out, tr_or("msg.err.label_code", "错误码").c_str(), code, true);
    row(out, tr_or("msg.err.label_stage", "失败阶段").c_str(), stage_label(failure.stage), true);
    // 文件路径可能很长且无空格；当前 litehtml 不支持 word-break，靠折行 + <br> 兜底，
    // 避免长路径把 auto 宽度表撑破容器。列宽见 error.html 的 .err-meta。
    row(out, tr_or("msg.err.label_file", "涉及文件").c_str(), wrap_html(failure.file, 48), false);
    return out;
}

std::string tech_block(const notify::LoadFailureInfo& failure)
{
    if (failure.detail.empty()) return std::string();
    return wrap_columns(failure.detail, 80);
}

std::string report_text(const notify::LoadFailureInfo& failure, const std::string& time_text)
{
    std::string out = tr_or("msg.err.report_title", "SimpleReader 错误报告");
    out += '\n';

    std::string code = failure.code;
    if (code.empty()) code = bookfail::default_code(failure.kind);

    line(out, tr_or("msg.err.report_app", "版本"),
         std::string(SR_APP_VERSION) + " / " SR_BUILD_TYPE);
    line(out, tr_or("msg.err.report_time", "时间"), time_text);
    line(out, tr_or("msg.err.label_code", "错误码"), code);
    line(out, tr_or("msg.err.label_stage", "失败阶段"), stage_label(failure.stage));
    line(out, tr_or("msg.err.label_file", "涉及文件"), failure.file);
    line(out, tr_or("msg.err.report_message", "消息"), failure.message);
    line(out, tr_or("msg.err.report_detail", "技术细节"), failure.detail);
    return out;
}

namespace {

// 「从尾部保留」时把起点前移到 UTF-8 字符起始。utf8_clip 只处理尾部回退
// （正向截断），而路径收敛是保留文件名、砍父目录前缀，起点同样不能落在
// 多字节序列中间——否则中文目录/文件名会产出非法 UTF-8，下游按 UTF-8
// 解析得到替换符或整串判空（实测 367 条真实路径里 86 条踩中）。
std::size_t utf8_align_start(const std::string& s, std::size_t pos)
{
    while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) ++pos;
    return pos;
}

} // namespace

std::string shorten_path(const std::string& path, std::size_t max_len)
{
    if (path.empty() || max_len == 0) return std::string();
    std::string p = path;
    for (char& c : p) {
        if (c == '\\') c = '/';
    }
    while (!p.empty() && p.back() == '/') p.pop_back();
    if (p.size() <= max_len) return p;

    const std::size_t last = p.rfind('/');
    const std::string name = (last == std::string::npos) ? p : p.substr(last + 1);
    std::string parent;
    if (last != std::string::npos) {
        const std::size_t prev = (last == 0) ? std::string::npos : p.rfind('/', last - 1);
        parent = (prev == std::string::npos) ? p.substr(0, last) : p.substr(prev + 1, last - prev - 1);
    }
    // 「最近一级目录 + 文件名」先试一次。
    const std::string tail = parent.empty() ? name : parent + "/" + name;
    if (tail.size() + 3 <= max_len) return "..." + tail;
    // 文件名自己就超了：只保留结尾，起点对齐到字符边界。
    if (name.size() + 3 >= max_len) {
        const std::size_t from = utf8_align_start(name, name.size() - (max_len - 3));
        return bookutil::utf8_clip("..." + name.substr(from), max_len);
    }
    const std::size_t keep = max_len - 3 - 1 - name.size();   // "..." + 父目录尾 + "/" + 文件名
    const std::size_t from = utf8_align_start(parent, parent.size() - keep);
    return bookutil::utf8_clip("..." + parent.substr(from) + "/" + name, max_len);
}

std::string wrap_columns(const std::string& text, std::size_t columns)
{
    if (text.empty() || columns == 0) return text;

    std::string out;
    out.reserve(text.size() + text.size() / columns + 8);

    std::size_t column = 0;
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::size_t width = 1;
        if (lead >= 0xF0)      width = 4;
        else if (lead >= 0xE0) width = 3;
        else if (lead >= 0xC0) width = 2;
        if (i + width > text.size()) width = text.size() - i;   // 截断尾字节原样输出

        const char ch = text[i];
        if (ch == '\n') {
            out += '\n';
            column = 0;
            i += 1;
            continue;
        }
        if (column >= columns) {
            out += '\n';
            column = 0;
        }
        out.append(text, i, width);
        ++column;
        i += width;
    }
    return out;
}

} // namespace errorreport
