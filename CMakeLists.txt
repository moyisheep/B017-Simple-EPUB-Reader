# SimpleReader —— CMake 顶层（布局扁平化后仓库根为 CMake 根；Windows + Linux 双平台）
# 本文件只保留 project / 选项 / include；依赖、核心源集、app_wx、测试分别在 cmake/ 下。
cmake_minimum_required(VERSION 3.20)

project(SimpleReader VERSION 1.0.0 LANGUAGES C CXX)

# 全项目 C++17（用户 2026-12-03 拍板）：MSVC 16.11 的 C++20 前端在 litehtml
# 新版 style.cpp 上会病态膨胀（单 TU 10+ 分钟）；且本项目实际只用到少量 C++20
# 便利 API（contains/starts_with/ends_with），已改用 CxxCompat 提供。
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 并行编译：VS 生成器会把整目标的源文件塞进一次 cl 调用（串行编译，core 91 个文件
# 约 8–10 分钟，表现为"构建看着卡住"）。/MP 让 cl 内部分进程并行，头文件变更后的
# 全量重建时间降到 ~1/4。仅 MSVC；其他编译器忽略。
if(MSVC)
    add_compile_options(/MP)
endif()

# ---- 选项（声明处；后端解析与依赖见 cmake/deps.cmake）----
option(SIMPLEADER_ENABLE_JS "启用 EPUB 章节 JavaScript 执行（quickjs-ng 沙箱）" ON)
option(SIMPLEADER_BUILD_WX "构建 wxWidgets UI 壳 app_wx（唯一主壳）" ON)
set(SIMPLEADER_BACKEND "auto" CACHE STRING "渲染后端: auto | software | skia")
set_property(CACHE SIMPLEADER_BACKEND PROPERTY STRINGS auto software skia)

include(cmake/deps.cmake)
include(cmake/core.cmake)
include(cmake/app_wx.cmake)
include(cmake/tests.cmake)
include(cmake/deploy.cmake)