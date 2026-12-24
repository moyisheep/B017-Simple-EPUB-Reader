// MruStore.height — F12：最近打开（MRU）列表的纯内存维护（容量有界、去重保序）。
//
// 持久化由 AppSettings::mru（setting.toml [mru]）承担；本模块只做列表规则，
// 不接触 wx / 文件系统，可无头测试。
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace mru_store {

// 把 path 放到最前；若已存在则先移除旧项再前置（去重）；超过 cap 截断尾部。
// cap 为 0 时不保留任何项。
void push(std::vector<std::string>& mru, const std::string& path, std::size_t cap);

// 取最近 n 条（不修改原列表）；n 超过容量时返回全部。
std::vector<std::string> recent(const std::vector<std::string>& mru, std::size_t n);

} // namespace mru_store
