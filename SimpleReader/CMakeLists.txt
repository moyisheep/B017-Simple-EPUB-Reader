# SimpleReader —— CMake 顶层（2026-11-30 结构重组后 SimpleReader/ 为 CMake 根；Windows + Linux 双平台）
# 本文件只保留 project / 选项 / include；依赖、核心源集、app_wx、测试分别在 cmake/ 下。
cmake_minimum_required(VERSION 3.20)

project(SimpleReader VERSION 1.0.0 LANGUAGES C CXX)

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