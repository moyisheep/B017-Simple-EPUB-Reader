// shelf_list.cpp — G1 书架消费端过滤实现（见 shelf_list.h）。
#include "shelf_list.h"

#include <filesystem>
#include <system_error>
#include <unordered_set>

namespace fs = std::filesystem;

namespace shelf_list {
namespace {

std::string base_name(const std::string& p)
{
    const size_t slash = p.find_last_of("/\\");
    return slash != std::string::npos ? p.substr(slash + 1) : p;
}

}  // namespace

std::vector<Entry> filter(const std::vector<std::string>& shelf,
                          const std::vector<std::string>& mru)
{
    std::unordered_set<std::string> mruSeen(mru.begin(), mru.end());
    std::unordered_set<std::string> seen;
    std::vector<Entry> out;

    for (const std::string& p : shelf) {
        if (p.empty()) continue;
        if (mruSeen.count(p) || seen.count(p)) continue;
        seen.insert(p);

        std::error_code ec;
        const fs::path fp = fs::u8path(p);
        if (!fs::exists(fp, ec)) continue;
        if (!fs::is_regular_file(fp, ec)) continue;

        out.push_back(Entry{p, base_name(p)});
    }
    return out;
}

}  // namespace shelf_list
