# 由 2026-11-30 结构重组从原单文件 CMakeLists.txt 机械拆分（行为等价，目标名不变）。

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
# 渲染后端（2026-11-30 SoftwareBackend 退役后：Skia 为唯一渲染后端）
#   历史上的 auto/software 回退分支与 skia_shim 转发头生成机制已随
#   SoftwareBackend（software_backend.* / math_raster_stub.cpp）一并退役，
#   详见 docs/backend-retirement-2026-11-30.md。两平台一致要求
#   unofficial-skia CONFIG REQUIRED：找不到即 configure 硬失败，不存在运行时
#   后端切换或 software 降级（后端选择本就是纯编译期机制）。
#   Windows：混合 triplet 配方（x64-windows-rel 取 skia，CMAKE_PREFIX_PATH 指向
#            x64-windows 取 wxwidgets/quickjs/cmark-gfm 等），见 BUILD-CMAKE.md
#            §9 与 CMakePresets.json 的 windows-x64-skia-release preset。
#   Linux  ：vcpkg x64-linux 源码构建，或直编产物（cmake/skia-linux-build.sh，
#            产出 ~/skia-install）经 -DCMAKE_PREFIX_PATH 接入，见 BUILD-CMAKE.md §9。
# ---------------------------------------------------------------------------
set(SIMPLEADER_BACKEND "skia" CACHE STRING "渲染后端（SoftwareBackend 退役后固定 skia）" FORCE)
find_package(unofficial-skia CONFIG REQUIRED)
set(SIMPLEADER_SKIA ON)
message(STATUS "SimpleReader render backend: skia (unofficial-skia: ${unofficial-skia_DIR})")

# 第三方头告警隔离（仅 MSVC）：把 vcpkg 各 triplet 的 include 与 skia include 登记为
# /external:I，配合顶层 /external:W0，使 vendored 头内告警不进入构建日志；自有 src/
# 源码告警仍完整可见。CMake 3.21 的 SYSTEM 关键字对 MSVC 不生成 /external:I，故显式登记。
if(MSVC)
    set(SR_EXTERNAL_INCLUDE_DIRS "")
    if(DEFINED VCPKG_INSTALLED_DIR)
        foreach(_sr_triplet "${VCPKG_TARGET_TRIPLET}" x64-windows x64-windows-rel)
            if(_sr_triplet AND IS_DIRECTORY "${VCPKG_INSTALLED_DIR}/${_sr_triplet}/include")
                list(APPEND SR_EXTERNAL_INCLUDE_DIRS "${VCPKG_INSTALLED_DIR}/${_sr_triplet}/include")
            endif()
        endforeach()
    endif()
    get_target_property(_sr_skia_includes unofficial::skia::skia INTERFACE_INCLUDE_DIRECTORIES)
    if(_sr_skia_includes)
        foreach(_sr_inc IN LISTS _sr_skia_includes)
            if(IS_ABSOLUTE "${_sr_inc}" AND IS_DIRECTORY "${_sr_inc}")
                list(APPEND SR_EXTERNAL_INCLUDE_DIRS "${_sr_inc}")
            endif()
        endforeach()
    endif()
    list(REMOVE_DUPLICATES SR_EXTERNAL_INCLUDE_DIRS)
    foreach(_sr_dir IN LISTS SR_EXTERNAL_INCLUDE_DIRS)
        add_compile_options("/external:I${_sr_dir}")
    endforeach()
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
    # Freetype 不再由应用直接链接（SoftwareBackend 退役后无 ft2build.h 直接使用）；
    # freetype.dll 经 skia → harfbuzz 传递进入运行时闭包（deploy 脚本按 PE 导入表解析）。
    find_package(unofficial-sqlite3 CONFIG REQUIRED)    # unofficial::sqlite3::sqlite3
    find_package(cmark-gfm CONFIG REQUIRED)             # libcmark-gfm
    find_package(cmark-gfm-extensions CONFIG REQUIRED)  # libcmark-gfm-extensions
    find_package(blake3 CONFIG REQUIRED)                # BLAKE3::blake3
    # vcpkg 的 blake3 目标声明 INTERFACE_COMPILE_FEATURES=cxx_std_20，会把 core/app_wx
    # 悄悄抬回 C++20（MSVC 16.11 在 litehtml style.cpp 上会病态编译 10+ 分钟）。
    # blake3 对外是纯 C API，C++17 完全可用，这里清掉该传递要求。
    if(TARGET BLAKE3::blake3)
        set_target_properties(BLAKE3::blake3 PROPERTIES INTERFACE_COMPILE_FEATURES "")
    endif()
    find_package(Boost CONFIG REQUIRED)                 # Boost::boost（仅头文件用法：boost/algorithm/string.hpp）
    set(SR_SQLITE_TARGET unofficial::sqlite3::sqlite3)
else()
    find_package(miniz CONFIG REQUIRED)                 # /usr/local/lib/cmake/miniz → miniz::miniz
    find_package(tinyxml2 CONFIG REQUIRED)              # apt libtinyxml2-dev → tinyxml2::tinyxml2
    find_package(lunasvg CONFIG REQUIRED)               # /usr/local/lib/cmake/lunasvg（手写）→ lunasvg::lunasvg
    # Freetype 不再由应用直接链接（同 Windows 分支）；skia（fontconfig/harfbuzz 链）
    # 仍传递依赖 freetype，apt libfreetype-dev 包不应卸载。
    find_package(cmark-gfm CONFIG REQUIRED)             # /usr/local/lib/cmake/cmark-gfm（手写）→ libcmark-gfm
    find_package(cmark-gfm-extensions CONFIG REQUIRED)  # /usr/local/lib/cmake/cmark-gfm-extensions（手写）→ libcmark-gfm-extensions
    find_package(blake3 CONFIG REQUIRED)                # /usr/local/lib/cmake/blake3（手写）→ blake3::blake3
    find_package(Boost CONFIG REQUIRED)                 # apt libboost-dev → Boost::boost
    find_package(SQLite3 REQUIRED)                      # apt libsqlite3-dev 无 config → FindSQLite3 → SQLite::SQLite3
    set(SR_SQLITE_TARGET SQLite::SQLite3)
endif()
# 容器字体解码（woff/woff2 → sfnt）：FontDecode 直接使用 FreeType 的 sfnt 表接口，
# 解压能力取决于 freetype 构建（vcpkg 与 apt 均默认带 zlib/brotli，覆盖 WOFF/WOFF2）。
find_package(Freetype REQUIRED)

# SDL 渲染后端（替代 Skia）：HarfBuzz shaping + fontconfig 系统字体枚举（跨平台）。
find_package(harfbuzz CONFIG REQUIRED)
find_package(Fontconfig REQUIRED)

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
