// ImageIdTable.h —— 测试/探针容器的图片 id 表（上游 97a0c1ba 起 load_image 返回 id）。
//
// 生产容器用 render::LitehtmlContainerBase 里那份（带锁、与图片缓存同键）；这里给独立
// 测试容器一份最小等价实现，键仍是各容器自己的 "base|src"，避免测试为了一个映射去拖
// 生产容器基类。锁在测试里也保留：ctor 期的文档解析可能多线程触发。
#pragma once

#include "litehtml/types.h"

#include <mutex>
#include <string>
#include <unordered_map>

namespace testutil {

class ImageIdTable
{
public:
    litehtml::uint_ptr id_for(const std::string& key)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = ids_.find(key);
        if (it != ids_.end()) return it->second;
        const litehtml::uint_ptr id = next_id_++;
        ids_.emplace(key, id);
        urls_.emplace(id, key);
        return id;
    }

    std::string key_of(litehtml::uint_ptr id) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = urls_.find(id);
        return it == urls_.end() ? std::string() : it->second;
    }

private:
    mutable std::mutex                                  mutex_;
    std::unordered_map<std::string, litehtml::uint_ptr> ids_;
    std::unordered_map<litehtml::uint_ptr, std::string> urls_;
    litehtml::uint_ptr                                  next_id_ = 1;
};

} // namespace testutil
