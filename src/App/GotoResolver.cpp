// GotoResolver.cpp —— 快速跳转输入解析实现（纯逻辑，见头文件里的歧义口径）。
#include "GotoResolver.h"

#include <algorithm>
#include <cctype>

namespace goto_jump {
namespace {

std::string trim(const std::string& s)
{
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

// 纯 ASCII 数字串 → 值；含非数字（含全角）返回 false。
bool parse_uint(const std::string& s, int& out)
{
    if (s.empty()) return false;
    int v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
        if (v > 100000000) return false;   // 溢出保护：远超任何书的规模
    }
    out = v;
    return true;
}

// 「第12章 / 第12回 / 第12节 / 12章」→ 章节号。识别失败返回 false。
bool parse_chapter(const std::string& s, int& out)
{
    std::string t = s;
    auto strip_prefix = [&t](const char* p) {
        const std::string pre(p);
        if (t.compare(0, pre.size(), pre) == 0) {
            t = t.substr(pre.size());
            return true;
        }
        return false;
    };
    strip_prefix("\xE7\xAC\xAC");   // 「第」UTF-8
    std::size_t i = 0;
    while (i < t.size() && t[i] >= '0' && t[i] <= '9') ++i;
    if (i == 0) return false;
    const std::string digits = t.substr(0, i);
    const std::string tail = t.substr(i);
    // 允许的后缀：空、章、回、节、卷（各自 UTF-8 三字节）
    const bool ok_tail = tail.empty() || tail == "\xE7\xAB\xA0" || tail == "\xE5\x9B\x9E" ||
                         tail == "\xE8\x8A\x82" || tail == "\xE5\x8D\xB7";
    if (!ok_tail) return false;
    return parse_uint(digits, out);
}

Candidate page_candidate(int page) { Candidate c; c.kind = Kind::page; c.page = page; c.label = "跳到第 " + std::to_string(page) + " 页"; return c; }
Candidate chapter_candidate(int chapter) { Candidate c; c.kind = Kind::chapter; c.chapter = chapter; c.label = "跳到第 " + std::to_string(chapter) + " 章"; return c; }
Candidate percent_candidate(double ratio, int percent) { Candidate c; c.kind = Kind::percent; c.ratio = ratio; c.label = "跳到全书 " + std::to_string(percent) + "%"; return c; }

std::string range_error(int max_value, const char* unit)
{
    return std::string("超出范围：本书只有 ") + std::to_string(max_value) + " " + unit;
}

} // namespace

Result resolve(const std::string& input, bool paged_book, int page_count, int chapter_count)
{
    Result r;
    const std::string s = trim(input);
    if (s.empty()) {
        r.error = "请输入页码、百分比或章节号";
        return r;
    }

    // 1) 百分比：必须以 % 结尾（也接受全角 ％）
    if (s.back() == '%' || s.compare(s.size() >= 3 ? s.size() - 3 : s.size(), 3, "\xEF\xBC\x85") == 0) {
        std::string body = s;
        if (!body.empty() && body.back() == '%') body.pop_back();
        else if (body.size() >= 3) body.resize(body.size() - 3);
        int percent = 0;
        if (!parse_uint(trim(body), percent)) {
            r.error = "百分比要写成数字 + %（例如 35%）";
            return r;
        }
        if (percent <= 0 || percent > 100) {
            r.error = "百分比要在 1 到 100 之间";
            return r;
        }
        r.candidates.push_back(percent_candidate(percent / 100.0, percent));
        return r;
    }

    // 2) 明确的章节写法：第12章 / 12回 / 第3节 …（必须有「第」前缀或单位后缀，
    //    否则纯数字要走下一条的歧义口径，不能被当成本书不存在的第 300 章拒掉）
    const bool has_marker = s.compare(0, 3, "\xE7\xAC\xAC") == 0 ||
                            (s.size() >= 3 &&
                             (s.compare(s.size() - 3, 3, "\xE7\xAB\xA0") == 0 ||
                              s.compare(s.size() - 3, 3, "\xE5\x9B\x9E") == 0 ||
                              s.compare(s.size() - 3, 3, "\xE8\x8A\x82") == 0 ||
                              s.compare(s.size() - 3, 3, "\xE5\x8D\xB7") == 0));
    {
        int chapter = 0;
        if (has_marker && parse_chapter(s, chapter)) {
            if (chapter <= 0) {
                r.error = "章节号要从 1 开始";
                return r;
            }
            if (chapter > chapter_count) {
                r.error = range_error(chapter_count, "章");
                return r;
            }
            r.candidates.push_back(chapter_candidate(chapter));
            return r;
        }
    }

    // 3) 纯数字：页族书同时给「页码」与「章节号」两种解释；流式书只给章节号。
    int value = 0;
    if (!parse_uint(s, value)) {
        r.error = "无法识别：请输入 123、35% 或 第12章";
        return r;
    }
    if (value <= 0) {
        r.error = "序号要从 1 开始";
        return r;
    }
    if (paged_book && page_count > 0 && value <= page_count) r.candidates.push_back(page_candidate(value));
    if (chapter_count > 0 && value <= chapter_count) r.candidates.push_back(chapter_candidate(value));
    if (r.candidates.empty()) {
        const int max_value = paged_book ? std::max(page_count, chapter_count) : chapter_count;
        r.error = range_error(max_value, paged_book ? "页" : "章");
    }
    return r;
}

int default_candidate_index(const Result& r, bool paged_book)
{
    if (r.candidates.empty()) return -1;
    // 纯数字且两种解释都在时：页族书默认页码，其余默认章节。
    if (paged_book) {
        for (std::size_t i = 0; i < r.candidates.size(); ++i)
            if (r.candidates[i].kind == Kind::page) return static_cast<int>(i);
    }
    for (std::size_t i = 0; i < r.candidates.size(); ++i)
        if (r.candidates[i].kind == Kind::chapter) return static_cast<int>(i);
    return 0;
}

} // namespace goto_jump
