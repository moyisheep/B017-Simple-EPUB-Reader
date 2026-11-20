# jsproto — quickjs-ng JS 引擎独立原型（不依赖主项目，不修改主项目任何文件）
#
# 构建（见 docs/analysis/jsproto-design.md 第 1 节）：
#   cmake -S jsproto -B jsproto/build -G "Visual Studio 16 2019" -A x64 ^
#     -DCMAKE_TOOLCHAIN_FILE=C:/Users/MoYi-Sheep/AppData/Local/Programs/vcpkg/scripts/buildsystems/vcpkg.cmake ^
#     -DVCPKG_TARGET_TRIPLET=x64-windows ^
#     -DVCPKG_MANIFEST_MODE=OFF
#   cmake --build jsproto/build --config Release
#   jsproto\build\Release\jsproto_tests.exe
#
# quickjs-ng 来源说明（2026-11-20 实测）：
#   - 本机仅 VS2019（MSVC 14.29），缺 C11 <stdatomic.h>（VS2022 17.5+ 才有），
#     quickjs-ng 0.10.1 端口从源码 manifest 构建会失败（quickjs-libc.c 等）；
#   - 同一 vcpkg 安装的 classic 树已装好 quickjs-ng 0.10.1（include/quickjs.h +
#     lib/qjs.lib + debug/lib/qjs.lib），故配置时 VCPKG_MANIFEST_MODE=OFF 直接复用；
#   - jsproto/vcpkg.json 仍保留 manifest 清单：VS2022 环境下去掉 MANIFEST_MODE=OFF
#     即可切回 manifest 隔离安装。
cmake_minimum_required(VERSION 3.20)
project(jsproto LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 包名/target 名以实际安装为准（实测 vcpkg 端口 quickjs-ng 0.10.1）：
# find_package(qjs CONFIG REQUIRED)，imported target `qjs`（静态库），头文件 <quickjs.h>
find_package(qjs CONFIG REQUIRED)

add_executable(jsproto_tests
    src/main.cpp
    src/mini_dom.cpp
    src/js_engine.cpp
    src/js_bindings.cpp
)

target_include_directories(jsproto_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(jsproto_tests PRIVATE qjs)

if(MSVC)
    target_compile_options(jsproto_tests PRIVATE /W4 /permissive- /utf-8)
    # 看门狗/内存墙测试的输出字符集与安全提示，避免 C4996 报警干扰
    target_compile_definitions(jsproto_tests PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
