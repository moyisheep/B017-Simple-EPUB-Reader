// shelf_list.h — G1 书架消费端：扫描导入书目（[shelf] shelf_paths）的过滤与条目模型。
// 纯中性模块（无 wx / 主壳依赖），供首页渲染与离线 CTest 复用。
#pragma once
#include <string>
#include <vector>

namespace shelf_list {

struct Entry {
    std::string path;  // 原始路径（UTF-8）
    std::string name;  // 文件名（末段）
};

// 过滤 shelf：去空、与 mru 去重、内部去重、剔除失效路径与非普通文件；保持 shelf 原顺序。
std::vector<Entry> filter(const std::vector<std::string>& shelf,
                          const std::vector<std::string>& mru);

}  // namespace shelf_list
