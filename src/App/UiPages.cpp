#include "UiPages.h"

#include "../Platform/Platform.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>

namespace ui_pages {

namespace {

std::string ui_page_file(const std::string& name)
{
    const std::filesystem::path dir =
        std::filesystem::path(plat::fs_path_from_utf8(plat::exe_dir())) / "ui" / "pages";
    const auto p = dir / (name + ".html");
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool read_utf8_file(const std::string& path, std::string& out)
{
    const std::filesystem::path fp(plat::fs_path_from_utf8(path));
    std::error_code ec;
    const auto sz = std::filesystem::file_size(fp, ec);
    if (ec) return false;
    const auto mt = std::filesystem::last_write_time(fp, ec);
    if (ec) return false;
    const long long mtc = static_cast<long long>(mt.time_since_epoch().count());
    struct Entry { std::uintmax_t sz; long long mtc; std::string content; };
    static std::mutex mtx;
    static std::map<std::string, Entry> cache;
    {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = cache.find(path);
        if (it != cache.end() && it->second.sz == sz && it->second.mtc == mtc) {
            out = it->second.content;
            return !out.empty();
        }
    }
    std::ifstream in(fp, std::ios::binary);
    if (!in.is_open()) return false;
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
    {
        std::lock_guard<std::mutex> lk(mtx);
        Entry& e = cache[path];
        e.sz = sz;
        e.mtc = mtc;
        e.content = content;
    }
    out = std::move(content);
    return !out.empty();
}

const std::string* find_var(const std::vector<std::pair<std::string, std::string>>& vars,
                            const std::string& key)
{
    for (const auto& kv : vars) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

std::string html_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(c);
        }
    }
    return out;
}

} // namespace

std::string load(const std::string& name)
{
    for (char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) || c == '_' || c == '-')) return {};
    }
    std::string loaded;
    if (read_utf8_file(ui_page_file(name), loaded)) return loaded;
    return {};
}

std::string render(const std::string& tpl, const char* required_marker,
                   const std::vector<std::pair<std::string, std::string>>& vars)
{
    if (tpl.empty()) return {};
    if (required_marker && *required_marker && tpl.find(required_marker) == std::string::npos) {
        return {};
    }
    std::string out;
    out.reserve(tpl.size() + 512);
    std::size_t pos = 0;
    while (pos < tpl.size()) {
        const std::size_t open = tpl.find("{{", pos);
        if (open == std::string::npos) {
            out.append(tpl, pos, std::string::npos);
            break;
        }
        const std::size_t close = tpl.find("}}", open + 2);
        if (close == std::string::npos) {
            out.append(tpl, pos, std::string::npos);
            break;
        }
        out.append(tpl, pos, open - pos);
        const std::string key = tpl.substr(open + 2, close - open - 2);
        if (const std::string* v = find_var(vars, key)) out += *v;
        else out.append(tpl, open, close + 2 - open);
        pos = close + 2;
    }
    return out;
}

std::string missing_page(const std::string& name)
{
    const std::string path = ui_page_file(name);
    std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head>"
        "<body><div style=\"padding:32px;font-family:'Segoe UI','Microsoft YaHei UI',sans-serif;\">"
        "<h1 style=\"font-size:18px;font-weight:600;\">页面模板缺失 / Template missing</h1>"
        "<p style=\"font-size:13px;\">" + html_escape(name) + ".html</p>"
        "<p style=\"font-size:12px;word-break:break-all;\">" + html_escape(path) + "</p>"
        "</div></body></html>";
    return html;
}

} // namespace ui_pages
