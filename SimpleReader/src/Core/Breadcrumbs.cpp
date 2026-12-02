#include "Breadcrumbs.h"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace obs {

namespace {

std::string now_hhmmss()
{
    const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

} // namespace

Breadcrumbs& Breadcrumbs::instance()
{
    static Breadcrumbs inst;
    return inst;
}

void Breadcrumbs::push(const std::string& category, const std::string& message)
{
    std::lock_guard<std::mutex> lk(mtx_);
    std::string line = "[" + now_hhmmss() + "] ";
    line += category.empty() ? "?" : category;
    line += ": ";
    line += message;
    ring_.push_back(std::move(line));
    if (ring_.size() > kCapacity)
        ring_.erase(ring_.begin());
}

std::vector<std::string> Breadcrumbs::snapshot() const
{
    std::lock_guard<std::mutex> lk(mtx_);
    return ring_;
}

void Breadcrumbs::clear()
{
    std::lock_guard<std::mutex> lk(mtx_);
    ring_.clear();
}

void crumb(const std::string& category, const std::string& message)
{
    Breadcrumbs::instance().push(category, message);
}

std::vector<std::string> crumb_snapshot()
{
    return Breadcrumbs::instance().snapshot();
}

} // namespace obs
