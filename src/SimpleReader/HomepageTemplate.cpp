#include "HomepageTemplate.h"

#include <sstream>

namespace sr_homepage {
namespace {

void replace_all(std::string& src, const std::string& key, const std::string& value)
{
    if (key.empty()) return;
    std::size_t pos = 0;
    while ((pos = src.find(key, pos)) != std::string::npos) {
        src.replace(pos, key.size(), value);
        pos += value.size();
    }
}

}  // namespace

std::string format_total_time(int64_t sec, bool zh)
{
    if (sec < 0) sec = 0;
    const int64_t h = sec / 3600;
    const int64_t m = (sec % 3600) / 60;
    const int64_t s = sec % 60;

    std::ostringstream out;
    if (zh) {
        if (h > 0) {
            out << h << " 小时 " << m << " 分钟";
        } else if (m > 0) {
            out << m << " 分钟 " << s << " 秒";
        } else {
            out << s << " 秒";
        }
    } else {
        if (h > 0) {
            out << h << "h " << m << "m";
        } else if (m > 0) {
            out << m << "m " << s << "s";
        } else {
            out << s << "s";
        }
    }
    return out.str();
}

std::string fallback(const Vars& v)
{
    std::string html;
    html += "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>";
    html += "body{background:" + v.bg + ";color:" + v.text +
            ";font-family:sans-serif;padding:32px;line-height:1.7;}";
    html += "h1{color:" + v.accent + ";font-size:28px;}";
    html += "p{color:" + v.text2 + ";font-size:14px;}";
    html += "</style></head><body>";
    html += "<h1>" + v.title + "</h1>";
    html += "<p>" + v.secTime + "：" + v.totalTime + "</p>";
    html += "<p>" + v.hint + "</p>";
    html += "</body></html>";
    return html;
}

std::string render(const std::string& tpl, const Vars& v)
{
    // 损坏/缺失判定：模板非空且保留 {{title}} 结构标记才视为可用语料。
    if (tpl.empty() || tpl.find("{{title}}") == std::string::npos) {
        return fallback(v);
    }

    std::string out = tpl;
    replace_all(out, "{{bg}}", v.bg);
    replace_all(out, "{{text}}", v.text);
    replace_all(out, "{{text2}}", v.text2);
    replace_all(out, "{{accent}}", v.accent);
    replace_all(out, "{{border}}", v.border);
    replace_all(out, "{{card}}", v.card);
    replace_all(out, "{{title}}", v.title);
    replace_all(out, "{{subtitle}}", v.subtitle);
    replace_all(out, "{{sec_time}}", v.secTime);
    replace_all(out, "{{sec_books}}", v.secBooks);
    replace_all(out, "{{sec_guide}}", v.secGuide);
    replace_all(out, "{{total_time}}", v.totalTime);
    replace_all(out, "{{book_count}}", v.bookCount);
    replace_all(out, "{{guide_menu}}", v.guideMenu);
    replace_all(out, "{{guide_drag}}", v.guideDrag);
    replace_all(out, "{{guide_dblclick}}", v.guideDblclick);
    replace_all(out, "{{hint}}", v.hint);
    return out;
}

}  // namespace sr_homepage
