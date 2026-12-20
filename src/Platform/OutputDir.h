// OutputDir.h — 探针/测试产物的默认输出目录（中性层，header-only）。
//
// 由来（2026-12-20）：用户多次在源码根看到散落的 `test-output/`、`css_probe.ppm`，
// 根因是「谁在哪个目录跑，产物就落在哪」——默认值取 CWD。默认路径改为临时目录，
// 保证无论在哪个 cwd 启动都不会污染仓库。
//
// 取值优先级：
//   1. SR_TEST_OUT —— 显式指定，原样返回（不加 leaf，保持既有语义：调用方拿到的就是最终目录）；
//   2. SR_OUT_DIR  —— 显式指定基目录，再拼 leaf；
//   3. 缺省        —— <系统临时目录>/SimpleReader-out[/leaf]，目录自动创建。
#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>

namespace plat {

inline std::filesystem::path output_dir(const char* leaf = nullptr) {
    namespace fs = std::filesystem;
    if (const char* env = std::getenv("SR_TEST_OUT"); env != nullptr && *env != '\0')
        return fs::u8path(env);
    fs::path base;
    if (const char* env = std::getenv("SR_OUT_DIR"); env != nullptr && *env != '\0')
        base = fs::u8path(env);
    else
        base = fs::temp_directory_path() / "SimpleReader-out";
    if (leaf != nullptr && *leaf != '\0') base /= leaf;
    std::error_code ec;
    fs::create_directories(base, ec);
    return base;
}

} // namespace plat
