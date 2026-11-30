// ============================================================================
// Breadcrumbs —— 中性环形面包屑（可观测性批）
//
// 固定容量 N=64，线程安全轻量互斥；关键动作（开书/关书、解析、渲染、浮层唤出、
// 设置切换、resize/主题切换）埋点入环。崩溃时快照随 meta 一并落盘，供事后复盘
// 崩溃前最后一段动作序列。纯标准库，零 wx / Win32 命中。
// ============================================================================
#pragma once

#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

namespace obs {

class Breadcrumbs {
public:
    static constexpr size_t kCapacity = 64;

    static Breadcrumbs& instance();

    // 追加一条（category 短分类，message UTF-8 细节）；超容量丢弃最旧一条。
    void push(const std::string& category, const std::string& message);

    // 快照：旧 → 新，每条形如 "[HH:MM:SS] category: message"。
    std::vector<std::string> snapshot() const;

    void clear();

private:
    Breadcrumbs() = default;
    mutable std::mutex mtx_;
    std::vector<std::string> ring_;
};

// 便利入口（等价 Breadcrumbs::instance().push(...)）。
void crumb(const std::string& category, const std::string& message);
std::vector<std::string> crumb_snapshot();

} // namespace obs
