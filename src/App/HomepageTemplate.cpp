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
            ";font-family:\"Segoe UI\",\"Microsoft YaHei UI\",sans-serif;"
            "padding:32px;line-height:1.65;font-size:14px;}";
    html += "h1{color:" + v.text + ";font-size:20px;font-weight:600;}";
    html += "p{color:" + v.text2 + ";font-size:13px;}";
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
    replace_all(out, "{{inset}}", v.inset);
    replace_all(out, "{{hover}}", v.hover);
    replace_all(out, "{{title}}", v.title);
    replace_all(out, "{{subtitle}}", v.subtitle);
    replace_all(out, "{{sec_time}}", v.secTime);
    replace_all(out, "{{sec_books}}", v.secBooks);
    replace_all(out, "{{sec_guide}}", v.secGuide);
    replace_all(out, "{{sec_continue}}", v.secContinue);
    replace_all(out, "{{sec_recent}}", v.secRecent);
    replace_all(out, "{{sec_actions}}", v.secActions);
    replace_all(out, "{{total_time}}", v.totalTime);
    replace_all(out, "{{book_count}}", v.bookCount);
    replace_all(out, "{{week_time}}", v.weekTime);
    replace_all(out, "{{month_time}}", v.monthTime);
    replace_all(out, "{{today_time}}", v.todayTime);
    replace_all(out, "{{streak}}", v.streak);
    replace_all(out, "{{lab_week}}", v.labWeek);
    replace_all(out, "{{lab_month}}", v.labMonth);
    replace_all(out, "{{lab_today}}", v.labToday);
    replace_all(out, "{{lab_streak}}", v.labStreak);
    replace_all(out, "{{lab_books}}", v.labBooks);
    replace_all(out, "{{act_open}}", v.actOpen);
    replace_all(out, "{{act_stats}}", v.actStats);
    replace_all(out, "{{act_prefs}}", v.actPrefs);
    replace_all(out, "{{act_font}}", v.actFont);
    replace_all(out, "{{empty_title}}", v.emptyTitle);
    replace_all(out, "{{empty_text}}", v.emptyText);
    replace_all(out, "{{empty_cta}}", v.emptyCta);
    replace_all(out, "{{continue_resume}}", v.continueResume);
    replace_all(out, "{{lab_last}}", v.labLast);
    replace_all(out, "{{last_time}}", v.lastTime);
    replace_all(out, "{{last_title}}", v.lastTitle);
    replace_all(out, "{{last_meta}}", v.lastMeta);
    replace_all(out, "{{guide_menu}}", v.guideMenu);
    replace_all(out, "{{guide_drag}}", v.guideDrag);
    replace_all(out, "{{guide_dblclick}}", v.guideDblclick);
    replace_all(out, "{{continue_block}}", v.continueBlock);
    replace_all(out, "{{stats_block}}", v.statsBlock);
    replace_all(out, "{{actions_block}}", v.actionsBlock);
    replace_all(out, "{{empty_block}}", v.emptyBlock);
    replace_all(out, "{{recent_block}}", v.recentBlock);
    replace_all(out, "{{theme_vars}}", v.themeVars);
    replace_all(out, "{{ui_css}}", v.uiCss);
    replace_all(out, "{{hint}}", v.hint);
    replace_all(out, "{{brand_mark}}", v.brandMark);
    return out;
}

}  // namespace sr_homepage
