# 由 2026-11-30 结构重组从原单文件 app/CMakeLists.txt 机械拆分（行为等价，目标名不变）。

# 可观测性批：崩溃 meta 静态快照（版本 / git 短哈希 / 构建类型）编译期注入。
find_package(Git QUIET)
if(GIT_EXECUTABLE)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    OUTPUT_VARIABLE SR_GIT_HASH
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
if(NOT SR_GIT_HASH)
    set(SR_GIT_HASH "unknown")
endif()

# ---- 编译器分支：MSVC 沿用 vcxproj 开关，其余编译器用等价告警级别 ----
if(MSVC)
    cmake_policy(SET CMP0091 NEW)
    # vcxproj 运行时库：Release=/MD, Debug=/MDd
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    add_compile_options(
        "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/W4>"
        "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/utf-8>"
        "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/permissive->"
        "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/W4>"
        "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/utf-8>"
        "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/permissive->"
    )
else()
    add_compile_options(-Wall -Wextra)
endif()

# ---- 字符集：仅 Windows 需要 UNICODE 宏 ----
if(WIN32)
    add_compile_definitions(UNICODE _UNICODE)
    # E2：wx/msw/wrapwin.h 要求 winsock2.h 先于 windows.h（否则 sockaddr 等双重定义，
    # 全量重建时在 wx_main.cpp 等暴露）。工程无人用 Winsock，定义 _WINSOCKAPI_ 让
    # windows.h 跳过 winsock.h，wx 的 winsock2.h 先序逻辑自洽，任意 include 顺序均安全。
    add_compile_definitions(_WINSOCKAPI_)
endif()

# ---------------------------------------------------------------------------
# 渲染后端选择（batch26 / 跨平台步骤 5 阶段 A）
#   SIMPLEADER_BACKEND = auto | software | skia（默认 auto，回滚开关 = 显式 software）：
#     auto    ：Windows→software（D2D 主路径不变）；Linux→探测 unofficial-skia，
#               找到即用 skia，找不到回退 software（并提示）。
#     software：SoftwareBackend（历史行为，Windows/Linux 通用离屏通道）
#     skia    ：Linux app_wx 与 HeadlessRenderer 通道走 SkiaBackend+SkiaMetrics
#               （batch22 缺口 #1/#2/#3/#4/#6 由 Skia 原生覆盖）；Windows app_wx
#               保持 D2D 主路径不变，skia 仅接入 test_skia_render 对照测试。
#   Windows 依赖：vcpkg skia（classic 模式 x64-windows-rel，见 batch26 报告）；
#   Linux 依赖：vcpkg x64-linux 或直编产物（~/skia-install）经 CMAKE_PREFIX_PATH 接入。
# ---------------------------------------------------------------------------
if(NOT DEFINED SIMPLEADER_BACKEND OR SIMPLEADER_BACKEND STREQUAL "")
    set(SIMPLEADER_BACKEND "auto")
endif()
set(SIMPLEADER_BACKEND "${SIMPLEADER_BACKEND}" CACHE STRING "渲染后端: auto | software | skia" FORCE)
set(SIMPLEADER_SKIA OFF)
if(SIMPLEADER_BACKEND STREQUAL "skia")
    find_package(unofficial-skia CONFIG REQUIRED)
    set(SIMPLEADER_SKIA ON)
    message(STATUS "SimpleReader render backend: skia (unofficial-skia: ${unofficial-skia_DIR})")
elseif(SIMPLEADER_BACKEND STREQUAL "auto")
    # batch31 替换 R1：auto = 探测 unofficial-skia（两平台一致），找到即用 skia
    #（用户决策：开始替换 SoftwareBackend/D2D 引入 skia；D2D 路径暂时取消），
    # 找不到回退 software（Windows GUI 仍走 D2DBackend——回滚开关）
    find_package(unofficial-skia CONFIG QUIET)
    if(unofficial-skia_FOUND)
        set(SIMPLEADER_SKIA ON)
        message(STATUS "SimpleReader render backend: skia (auto-detected: ${unofficial-skia_DIR})")
    else()
        if(WIN32)
            set(SIMPLEADER_SKIA OFF)
            message(STATUS "SimpleReader render backend: software (auto; Windows GUI 回退 D2D 主路径——skia 未安装，回滚口保留)")
        else()
            message(STATUS "SimpleReader render backend: software (auto; unofficial-skia 未找到，如需 skia 请安装或设 SIMPLEADER_BACKEND=skia)")
        endif()
    endif()
else()
    message(STATUS "SimpleReader render backend: software")
endif()

# skia 模式转发头（software_backend.h → skia_backend.h）：生成到二进制目录并置于
# include 路径 src/render/ 之前，使既有 #include "software_backend.h"（src/ui/wx_portable_host.cpp、
# headless_renderer.cpp、src/tests/test_linux_book_smoke.cpp）零改动落到 Skia 后端。
set(SR_SKIA_SHIM_DIR ${CMAKE_CURRENT_BINARY_DIR}/skia_shim)
if(SIMPLEADER_SKIA)
    file(MAKE_DIRECTORY ${SR_SKIA_SHIM_DIR})
    file(WRITE "${SR_SKIA_SHIM_DIR}/software_backend.h" "\
// 生成头（CMake configure 产物，SIMPLEADER_BACKEND=skia）：software_backend.h 转发到
// skia_backend.h，SoftwareRenderTarget 别名 SkiaRenderTarget（src/ui/** 源码零改动切后端）。
#pragma once
#include \"skia_backend.h\"
namespace render {
using SoftwareRenderTarget = SkiaRenderTarget;
using DecodedImage = SkiaDecodedImage;
inline std::unique_ptr<IMetrics> create_software_metrics() { return create_skia_metrics(); }
inline std::unique_ptr<SoftwareRenderTarget> create_software_target(int w, int h) {
    return create_skia_target(w, h);
}
} // namespace render
")
endif()

# ---- 依赖 ----
# miniz / tinyxml2 / lunasvg / BLAKE3 / Boost.Algorithm / cmark-gfm / stb 在仓库中没有源码副本
# （已全树确认），与现有 vcxproj 时代的构建一致，全部经 vcpkg 提供；gumbo 例外：
# vcpkg 有 gumbo 端口但无 CMake config，且现有 litehtml.vcxproj 直接内嵌 gumbo 源码，
# 因此 core 仍按 litehtml.vcxproj 编译内嵌 gumbo 源码，不链接 vcpkg 的 gumbo。
# pdfium 不进 vcpkg：运行时 LoadLibraryW("pdfium.dll") 动态加载，链接期零依赖；
# 预编译 DLL 在 third_party/pdfium/，由 app_wx 的 POST_BUILD 步骤部署（对齐 vcxproj 的 xcopy）。
# ---- Linux 依赖来源（M-4 实测 Debian 12，见 docs/reports/batch13-linux-build.md）----
#   miniz / lunasvg / blake3 / qjs(quickjs-ng)：源码构建安装到 /usr/local（miniz 自带
#   CONFIG；lunasvg 2.3.9 上游不导出 config、BLAKE3 c 版无导出 → 手写 config）；
#   tinyxml2 / Boost / cmark-gfm(+extensions)：apt 系统包（tinyxml2/Boost 自带 CONFIG，
#   cmark-gfm 系列手写 config）；freetype / sqlite3 / wxGTK3：apt 系统包无 CONFIG，
#   走 CMake 内置模块（FindFreetype/FindSQLite3/FindwxWidgets）。
if(WIN32)
    find_package(miniz CONFIG REQUIRED)                 # miniz::miniz
    find_package(tinyxml2 CONFIG REQUIRED)              # tinyxml2::tinyxml2
    find_package(lunasvg CONFIG REQUIRED)               # lunasvg::lunasvg
    find_package(Freetype CONFIG REQUIRED)              # Freetype::Freetype
    find_package(unofficial-sqlite3 CONFIG REQUIRED)    # unofficial::sqlite3::sqlite3
    find_package(cmark-gfm CONFIG REQUIRED)             # libcmark-gfm
    find_package(cmark-gfm-extensions CONFIG REQUIRED)  # libcmark-gfm-extensions
    find_package(blake3 CONFIG REQUIRED)                # BLAKE3::blake3
    find_package(Boost CONFIG REQUIRED)                 # Boost::boost（仅头文件用法：boost/algorithm/string.hpp）
    set(SR_SQLITE_TARGET unofficial::sqlite3::sqlite3)
else()
    find_package(miniz CONFIG REQUIRED)                 # /usr/local/lib/cmake/miniz → miniz::miniz
    find_package(tinyxml2 CONFIG REQUIRED)              # apt libtinyxml2-dev → tinyxml2::tinyxml2
    find_package(lunasvg CONFIG REQUIRED)               # /usr/local/lib/cmake/lunasvg（手写）→ lunasvg::lunasvg
    find_package(Freetype MODULE REQUIRED)              # apt libfreetype-dev 无 config → FindFreetype → Freetype::Freetype
    find_package(cmark-gfm CONFIG REQUIRED)             # /usr/local/lib/cmake/cmark-gfm（手写）→ libcmark-gfm
    find_package(cmark-gfm-extensions CONFIG REQUIRED)  # /usr/local/lib/cmake/cmark-gfm-extensions（手写）→ libcmark-gfm-extensions
    find_package(blake3 CONFIG REQUIRED)                # /usr/local/lib/cmake/blake3（手写）→ blake3::blake3
    find_package(Boost CONFIG REQUIRED)                 # apt libboost-dev → Boost::boost
    find_package(SQLite3 REQUIRED)                      # apt libsqlite3-dev 无 config → FindSQLite3 → SQLite::SQLite3
    set(SR_SQLITE_TARGET SQLite::SQLite3)
endif()
# stb 无 CMake config，仅头文件；PATH_SUFFIXES stb 兼容 apt libstb-dev 的 /usr/include/stb 布局
find_path(STB_INCLUDE_DIR stb_image.h PATH_SUFFIXES stb REQUIRED)

# toml++ v3.4.0 单头（third_party/tomlpp/toml.hpp，设置持久化引擎；无 CMake config）
set(SR_TOMLPP_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/tomlpp)

# JS 执行引擎：quickjs-ng（vcpkg 端口 qjs）。缺失时降级为「不执行脚本」，
# 保证未安装 JS 依赖的环境仍能构建阅读器主体。
if(SIMPLEADER_ENABLE_JS)
    find_package(qjs CONFIG QUIET)
    if(NOT qjs_FOUND)
        message(WARNING
            "SIMPLEADER_ENABLE_JS=ON 但未找到 quickjs-ng（qjs CONFIG）；"
            "本轮将禁用 JS 执行，章节仍可正常阅读。安装 vcpkg 端口 quickjs-ng 后重新配置即可启用。")
    endif()
endif()
if(SIMPLEADER_ENABLE_JS AND qjs_FOUND)
    set(SIMPLEADER_JS_ENABLED TRUE)
else()
    set(SIMPLEADER_JS_ENABLED FALSE)
endif()