// FolderScan.cpp — F12 文件夹递归扫描实现（见 FolderScan.h）。
#include "folder_scan.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>
#include <unordered_set>

namespace folder_scan {

namespace fs = std::filesystem;

namespace {

const std::unordered_set<std::string>& supported_exts()
{
    static const std::unordered_set<std::string> exts = {
        ".epub", ".mobi", ".azw", ".azw3", ".prc", ".djvu", ".djv",
        ".txt", ".html", ".htm", ".xhtml", ".md", ".chm",
        ".cbz", ".cbr", ".pdf"
    };
    return exts;
}

std::string path_to_utf8(const fs::path& p)
{
    // C++20 下 path::u8string() 返回 std::u8string（char8_t），统一转回 std::string。
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

std::string lower_ext(const fs::path& p)
{
    std::string ext = path_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

} // namespace

bool is_supported(const std::string& path)
{
    if (path.empty()) return false;
    return supported_exts().count(lower_ext(fs::u8path(path))) > 0;
}

std::vector<std::string> scan(
    const std::string& root,
    const Options& opt,
    const std::function<void(std::size_t, std::size_t)>& progress,
    const std::atomic<bool>* cancel)
{
    std::vector<std::string> out;
    if (root.empty()) return out;

    std::error_code ec;
    fs::path rootPath = fs::u8path(root);
    if (!fs::exists(rootPath, ec) || !fs::is_directory(rootPath, ec)) return out;

    std::size_t scanned = 0;
    auto tick = [&]() {
        if (progress && (scanned % 64 == 0)) progress(scanned, out.size());
    };

    if (opt.recursive) {
        fs::recursive_directory_iterator it(rootPath,
            fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;
        for (; !ec && it != end; ++it) {
            if (cancel && cancel->load()) break;
            ++scanned;
            tick();
            std::error_code sec;
            if (it->is_regular_file(sec) && is_supported(path_to_utf8(it->path()))) {
                out.push_back(path_to_utf8(it->path()));
                if (out.size() >= opt.maxResults) break;
            }
        }
    } else {
        fs::directory_iterator it(rootPath, ec);
        fs::directory_iterator end;
        for (; !ec && it != end; ++it) {
            if (cancel && cancel->load()) break;
            ++scanned;
            tick();
            std::error_code sec;
            if (it->is_regular_file(sec) && is_supported(path_to_utf8(it->path()))) {
                out.push_back(path_to_utf8(it->path()));
                if (out.size() >= opt.maxResults) break;
            }
        }
    }
    if (progress) progress(scanned, out.size());
    return out;
}

} // namespace folder_scan
