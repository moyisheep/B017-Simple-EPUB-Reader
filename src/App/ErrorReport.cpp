#include "ErrorReport.h"

#include "../Book/LoadFailure.h"
#include "../Core/Lang.h"

#include <cstdio>
#include <vector>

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
    out += "<div class=\"sr-facts-row\"><span class=\"sr-facts-k\">";
    out += escape(key);
    out += "</span><span class=\"sr-facts-v\">";
    out += escape_value ? escape(value) : value;
    out += "</span></div>";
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

std::string format_name(const std::string& file)
{
    const std::size_t dot = file.find_last_of('.');
    if (dot == std::string::npos || dot + 1 >= file.size()) return std::string();
    std::string ext;
    for (std::size_t i = dot + 1; i < file.size(); ++i)
    {
        char c = file[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        ext.push_back(c);
    }
    if (ext == "epub") return "EPUB";
    if (ext == "mobi") return "MOBI";
    if (ext == "azw3" || ext == "azw") return "AZW3";
    if (ext == "pdf") return "PDF";
    if (ext == "djvu" || ext == "djv") return "DjVu";
    if (ext == "chm") return "CHM";
    if (ext == "cbz" || ext == "cb7") return "CBZ";
    if (ext == "cbr") return "CBR";
    if (ext == "txt") return "TXT";
    if (ext == "html" || ext == "htm" || ext == "xhtml") return "HTML";
    if (ext == "md" || ext == "markdown") return "Markdown";
    return std::string();
}

std::string file_leaf(const std::string& path)
{
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string facts_html(const notify::LoadFailureInfo& failure)
{
    std::string out;
    if (!has_any(failure)) return out;

    std::string code = failure.code;
    if (code.empty()) code = bookfail::default_code(failure.kind);

    row(out, tr_or("msg.err.label_stage", "阶段").c_str(), stage_label(failure.stage), true);
    // 文件路径可能很长且无空格；当前 litehtml 不支持 word-break，靠折行 + <br> 兜底。
    row(out, tr_or("msg.err.label_file", "文件").c_str(), wrap_html(failure.file, 56), false);
    row(out, tr_or("msg.err.label_format", "格式").c_str(), format_name(failure.file), true);
    row(out, tr_or("msg.err.label_entry", "条目").c_str(),
        file_leaf(failure.file) == failure.file ? std::string() : file_leaf(failure.file), true);
    row(out, tr_or("msg.err.label_code", "错误码").c_str(), code, true);
    return out;
}

std::string detail_text(const notify::LoadFailureInfo& failure)
{
    if (failure.detail.empty()) return std::string();
    return wrap_columns(failure.detail, 88);
}

std::string detail_summary(const notify::LoadFailureInfo& failure)
{
    std::string code = failure.code;
    if (code.empty()) code = bookfail::default_code(failure.kind);
    const std::string leaf = file_leaf(failure.file);
    if (code.empty()) return leaf;
    if (leaf.empty()) return code;
    return code + " · " + leaf;
}

std::string head_meta(const std::string& file, const std::string& when)
{
    const std::string format = format_name(file);
    if (when.empty()) return format;
    if (format.empty()) return when;
    return format + " · " + when;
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

// 二次断点：路径/URL/句读处优先断行，避免把一段路径从中间劈开。
bool is_break_char(char c)
{
    return c == '/' || c == '\' || c == ':' || c == ';' || c == '.' || c == ',' ||
           c == '-' || c == ' ';
}

// 把一个 UTF-8 段按「列」切成多段（列数按字符计，CJK 也算 1 列：规范 §10.4 的
// 「88 个半角字符」在中文正文里本就是宽松上限，按字符数计不会溢出容器）。
void split_by_columns(const std::string& line, std::size_t columns, std::vector<std::string>& out)
{
    std::size_t i = 0;
    while (i < line.size())
    {
        std::size_t column = 0;
        std::size_t j = i;
        std::size_t last_break = std::string::npos;
        while (j < line.size() && column < columns)
        {
            const unsigned char lead = static_cast<unsigned char>(line[j]);
            std::size_t width = 1;
            if (lead >= 0xF0)      width = 4;
            else if (lead >= 0xE0) width = 3;
            else if (lead >= 0xC0) width = 2;
            if (j + width > line.size()) width = line.size() - j;
            if (is_break_char(line[j])) last_break = j + width;
            j += width;
            ++column;
        }
        if (j >= line.size()) { out.push_back(line.substr(i)); return; }
        // 断点优先：只在后半段找，避免把行切成碎片。
        std::size_t cut = j;
        if (last_break != std::string::npos && last_break > i + columns / 2) cut = last_break;
        out.push_back(line.substr(i, cut - i));
        i = cut;
    }
}

} // namespace

std::string wrap_columns(const std::string& text, std::size_t columns)
{
    if (text.empty() || columns == 0) return text;

    std::vector<std::string> lines;
    std::size_t begin = 0;
    while (true)
    {
        const std::size_t nl = text.find('
', begin);
        const std::string line = text.substr(begin, nl == std::string::npos ? std::string::npos : nl - begin);
        split_by_columns(line, columns, lines);
        if (nl == std::string::npos) break;
        begin = nl + 1;
    }

    std::string out;
    out.reserve(text.size() + lines.size() * 4);
    for (std::size_t i = 0; i < lines.size(); ++i)
    {
        if (i) out += '
';
        out += lines[i];
    }
    return out;
}

} // namespace errorreport
