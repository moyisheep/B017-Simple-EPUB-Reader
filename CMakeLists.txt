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
    # MSVC CRT 弃用告警（getenv 等 C4996）：项目统一用 std::getenv 保持两平台同源，
    # 不引入 Windows 专属 _dupenv_s；在公共编译层关闭该组弃用提示。
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    # 第三方头统一按外部头处理：/external:W0 抑制其内部告警（具体目录登记见
    # cmake/deps.cmake 的 /external:I），自有 src/ 源码保持默认告警等级。
    add_compile_options(/external:W0)
    # 源码统一 UTF-8（无 BOM 也不会按本地代码页误判，避免 C4819 截断多字节字符）。
    add_compile_options(/utf-8)
    # 已强制 /utf-8 后 C4819（源字符集不可表示）不再有诊断价值；C4005 为 vendored
    # 头（winsock2.h / gumbo.h）的宏重定义噪声，两平台行为一致、无实际风险。
    add_compile_options(/wd4819 /wd4005)
    # Skia 头固有告警（/external:W0 对以下码不生效）：C4251 dll 接口、C4201 匿名
    # 联合、C4244 int32→float 常量、C4267 size_t 窄化。自有源码的窄化转换均已
    # 在代码中显式 static_cast；全部 target（含测试）共用同一第三方头口径。
    add_compile_options(/wd4251 /wd4201 /wd4244 /wd4267)
    # winsock2.h 需先于 windows.h 进入 TU（见 cmake/app_wx.cmake 的 /FI），而
    # windows.h 的 min/max 宏会破坏 std::max/clamp；统一关掉这两个宏。
    add_compile_definitions(NOMINMAX)
endif()


# ---- 选项（声明处；后端解析与依赖见 cmake/deps.cmake）----
# 书内 JavaScript 已退役（2026-12-19，见 docs/decisions/retire-js.md）：无 JS 引擎、
# 无 qjs 依赖、无相关开关。
option(SIMPLEADER_BUILD_WX "构建 wxWidgets UI 壳 app_wx（唯一主壳）" ON)
option(SIMPLEADER_BUILD_TESTS "构建测试目标（默认关闭，主应用构建不触发测试编译）" OFF)
option(SIMPLEADER_ENABLE_AVX2 "落屏 RGB24→32 位转换启用 AVX2（仅该文件 /arch:AVX2，运行期 CPUID 守卫）" ON)
option(SIMPLEADER_ENABLE_TEST_HOOKS "编译无头测试钩子（仅开发/自测构建开启，Release 默认不含）" OFF)
# 语料级批量回归（epub_corpus_open）：把工作区外的 EPUB 语料整体打开一遍，产出 CSV。
# 默认 OFF：语料目录不在仓库内，构建与常规 ctest 都不应依赖它。
option(SR_ENABLE_CORPUS_TESTS "构建语料级批量打开回归目标 epub_corpus_open（需配合 SR_CORPUS_DIR/--corpus 使用）" OFF)

# 链接时优化 LTCG（/GL + /LTCG）：跨模块内联 + 死代码消除。原作者注释称运行时 +5%、
# 体积 -10%（本轮未重新测量，按注释引用）。**默认 OFF**：/GL 会让每个 TU 的编译成本
# 涨一个数量级（render 库单个 TU 可从 1 分钟级涨到 10 分钟以上），日常开发/验证用
# 普通 /O2 即可（编译快一个数量级）。只有最终发布打包才开：
#   cmake --preset windows-x64-release-lto
option(SR_ENABLE_LTCG "Release 启用 LTCG（打包口径；日常请保持 OFF）" OFF)
if(SR_ENABLE_LTCG)
    if(MSVC AND CMAKE_BUILD_TYPE STREQUAL "Release")
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
        message(STATUS "LTCG: ON（发布打包口径，编译时间显著变长）")
    else()
        message(STATUS "LTCG: 请求开启但条件不满足（需 MSVC + Release），忽略")
    endif()
endif()
set(SIMPLEADER_BACKEND "auto" CACHE STRING "渲染后端: auto | software | skia")
set_property(CACHE SIMPLEADER_BACKEND PROPERTY STRINGS auto software skia)

# sanitizer / 纯解析树（2026-12-19 从 cmake/tests.cmake 提到此处）：
# ON 时只构建 core（解析器）+ 其测试，跳过 render/appcore/app_wx，缩短 ASan 树构建时间，
# 也让"中性测试"这条名实相副。ASan 运行期部署见 cmake/asan.cmake。
option(SIMPLEADER_CORE_TESTS_ONLY "仅构建/注册 core 中性测试目标（sanitizer 树）" OFF)
if(SIMPLEADER_CORE_TESTS_ONLY AND SIMPLEADER_BUILD_WX)
    message(STATUS "SIMPLEADER_CORE_TESTS_ONLY=ON：自动关闭 app_wx（sanitizer 树不构建 wx UI 壳）")
    set(SIMPLEADER_BUILD_WX OFF)
endif()

# pdfium.dll 的存在性保证（构建期取、本地缓存；dll 不进 git 历史）。
# 必须排在其它 include 之前：它用 add_compile_definitions 注入 SR_HAS_PDFIUM。
include(cmake/pdfium.cmake)
include(cmake/deps.cmake)
include(cmake/htmlcore.cmake)
include(cmake/core.cmake)
if(NOT SIMPLEADER_CORE_TESTS_ONLY)
    include(cmake/render.cmake)
    include(cmake/appcore.cmake)
endif()
include(cmake/app_wx.cmake)
if(SIMPLEADER_BUILD_TESTS)
    include(cmake/tests.cmake)
endif()
include(cmake/deploy.cmake)