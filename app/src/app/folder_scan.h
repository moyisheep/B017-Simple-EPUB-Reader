// FolderScan.h — F12：文件夹递归扫描导入（中性数据面，std::filesystem，无 wx）。
//
// 白名单扩展名与打开对话框一致（epub/mobi/azw/azw3/prc/djvu/txt/html/htm/xhtml/
// md/chm/cbz/cbr，另含工厂支持的 pdf）。后台线程调用 scan()，进度经回调回投 UI；
// 支持 cancel 原子标志在目录项之间中止。
#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace folder_scan {

struct Options {
    bool recursive = true;        // true=递归子目录；false=仅顶层
    std::size_t maxResults = 5000;
};

// 扩展名（小写、含点）是否为可导入图书。
bool is_supported(const std::string& path);

// 扫描 root：返回命中的绝对路径（UTF-8，按遍历顺序）。root 不存在/不可读返回空。
// progress 可选：(已扫描目录项数, 已命中数)；cancel 可选：置 true 后尽快中止。
std::vector<std::string> scan(
    const std::string& root,
    const Options& opt = Options{},
    const std::function<void(std::size_t scanned, std::size_t found)>& progress = nullptr,
    const std::atomic<bool>* cancel = nullptr);

} // namespace folder_scan
