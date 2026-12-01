// TocThumbCache.h — F15：目录章节缩略图的有界 LRU 缓存（中性数据面，不依赖 wx）。
//
// wx 层（panels.cpp）惰性生成缩略图像素后 put 进来；缓存按「书路径 + spine」
// 组合键去重，容量默认 24，超限时淘汰最久未访问项。可无头测试。
#pragma once

#include <cstdint>
#include <list>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace toc_thumb {

struct Thumb {
    int w = 0;
    int h = 0;
    std::vector<std::uint8_t> rgb;   // 紧凑 RGB（每行 w*3 字节，无 padding）
};

class BoundedCache {
public:
    explicit BoundedCache(std::size_t capacity = 24);

    // 命中返回 true 并把像素拷贝到 out（同时把该键提到最近使用端）；未命中 false。
    bool get(const std::string& key, Thumb& out);

    // 写入/覆盖；超过容量时淘汰最久未使用项。
    void put(const std::string& key, Thumb thumb);

    void clear();
    std::size_t size() const { return map_.size(); }
    std::size_t capacity() const { return cap_; }
    void set_capacity(std::size_t capacity);

private:
    std::size_t cap_;
    std::list<std::string> lru_;   // front = 最近使用
    std::unordered_map<std::string,
                       std::pair<std::list<std::string>::iterator, Thumb>> map_;
};

// 组合键：书路径（UTF-8）+ spine 下标，避免不同书的同 spine 串图。
std::string make_key(const std::string& bookPath, int spine);

} // namespace toc_thumb
