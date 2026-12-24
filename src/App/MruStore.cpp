// MruStore.cpp — F12 MRU 列表规则实现（见 MruStore.height）。
#include "MruStore.h"

#include <algorithm>

namespace mru_store {

void push(std::vector<std::string>& mru, const std::string& path, std::size_t cap)
{
    if (path.empty() || cap == 0) return;
    mru.erase(std::remove(mru.begin(), mru.end(), path), mru.end());
    mru.insert(mru.begin(), path);
    if (mru.size() > cap) mru.resize(cap);
}

std::vector<std::string> recent(const std::vector<std::string>& mru, std::size_t n)
{
    if (n == 0 || mru.empty()) return {};
    const std::size_t take = std::min(n, mru.size());
    return std::vector<std::string>(mru.begin(), mru.begin() + static_cast<std::ptrdiff_t>(take));
}

} // namespace mru_store
