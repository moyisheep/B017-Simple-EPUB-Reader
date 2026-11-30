// LocaleFallback.cpp —— 纯标准库实现，见 LocaleFallback.h。
#include "locale_fallback.h"

#include <clocale>
#include <string>

namespace srlocale {

namespace {

std::string saved_locale()
{
    const char* cur = std::setlocale(LC_ALL, nullptr);
    return cur ? std::string(cur) : std::string("C");
}

} // namespace

bool default_locale_available()
{
    const char* r = std::setlocale(LC_ALL, "");
    return r != nullptr;
}

bool probe_locale(const std::string& name)
{
    if (name.empty()) return false;
    const std::string prev = saved_locale();
    const char* r = std::setlocale(LC_ALL, name.c_str());
    const bool ok = r != nullptr;
    std::setlocale(LC_ALL, prev.c_str());
    return ok;
}

std::string pick_fallback(const std::vector<std::string>& candidates,
                          bool (*probe)(const std::string&))
{
    for (const auto& c : candidates) {
        if (probe && probe(c)) return c;
    }
    return {};
}

} // namespace srlocale
