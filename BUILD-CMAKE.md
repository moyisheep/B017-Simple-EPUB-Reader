# SimpleReader —— CMake 构建说明（M1-C7）

本文档对应本次新增的 CMake 骨架（`CMakeLists.txt`、`vcpkg.json`、`CMakePresets.json`）。
现有 `SimpleReader.sln` / `*.vcxproj` 构建保持不变，CMake 路线为过渡期并行路线。

> **2026-11-23 目录重组**：全部源码目录统一移入 `src/`
> （`src/Book`、`src/SimpleReader`、`src/ui`、`src/render`、`src/platform`、`src/js`、
> `src/jsproto`、`src/MML2SVG`、`src/ReadingRecorder`、`src/tests`）；
> 第三方统一在 `third_party/`（`third_party/litehtml`、`third_party/pdfium`、
> `third_party/tomlpp`）。`docs/`、`testdata/`、`lang/`、构建树位置不变；
> 下文 `Book/`、`litehtml/` 等旧路径按新布局对应到 `src/Book/`、`third_party/litehtml/`。

## 前置条件

- Visual Studio 2019（v142 工具集，与现有 vcxproj 一致；本机已装 VS2019 Community 16.11）
- CMake ≥ 3.20（本机 3.21.3）
- vcpkg 位于 `C:\Users\MoYi-Sheep\AppData\Local\Programs\vcpkg`，
  且 classic 模式 `x64-windows` 已安装所需包（现有 vcxproj 构建即使用该目录下的头文件/库，
  见历史构建日志对 `installed\x64-windows\include` 的引用）。

## 配置与构建

```bat
:: 配置（Release；验证到 configure 一层）
cmake -S . -B build-cmake --preset windows-x64-release

:: 配置（Debug）
cmake -S . -B build-cmake --preset windows-x64-debug

:: 完整构建（可选，不在本里程碑验证范围内）
cmake --build build-cmake --config Release
```

生成器为 Visual Studio 16 2019 / x64（多配置生成器，Debug/Release 共用 `build-cmake` 目录，
构建时用 `--config` 选择）。三个 target：

| CMake target | 类型 | 来源 vcxproj | 内容 |
|---|---|---|---|
| `core` | STATIC | Book + litehtml + MML2SVG | Book/*.cpp（14 个）、litehtml src/*.cpp（60 个）、内嵌 gumbo src/*.c（12 个，按 litehtml.vcxproj）、MML2SVG.cpp |
| `recorder` | STATIC | ReadingRecorder | ReadingRecorder.cpp（C++17，依赖 sqlite3） |
| `app_win` | WIN32 EXE | SimpleReader | SimpleReader/*.cpp（20 个）+ resource.rc，`wWinMain` 入口，SubSystem=Windows |

## 依赖说明

### vcpkg（vcpkg.json 声明）

任务指定的 7 个依赖：`miniz`、`tinyxml2`、`gumbo`、`lunasvg`、`freetype`、`sqlite3`、`wxwidgets`。

另根据源码实际 `#include` 证据补充 4 个（否则 manifest 路线下无法编译）：
`blake3`（`<blake3.h>`）、`cmark-gfm`（`<cmark-gfm.h>` 及扩展）、`boost-algorithm`
（`<boost/algorithm/string.hpp>`，仅头文件）、`stb`（`<stb_image.h>`，仅头文件）。

特例说明：

- **gumbo**：vcpkg 有 gumbo 端口（已装 0.12.3）但该端口不提供 CMake config；
  且现有 litehtml.vcxproj 一直直接内嵌 gumbo C 源码。因此 `core` 按 vcxproj 内嵌编译
  gumbo 源码，**不链接** vcpkg 的 gumbo 库；vcpkg.json 中仍按任务要求声明。
- **miniz / tinyxml2 / lunasvg / BLAKE3 / Boost.Algorithm**：全树检索确认仓库内没有这些库的
  源码/头文件副本（不是 vcxproj 内嵌形式），与 vcxproj 时代一致走 vcpkg（头文件来自
  `installed\x64-windows\include`），故不存在"照旧内嵌"的问题。
- **wxwidgets**：已在 vcpkg.json 声明（任务要求），当前源码没有任何 wx include，
  CMakeLists 暂不 `find_package`，留待后续接入。
- **sqlite3**：vcpkg 的 `sqlite3` 端口不带 CMake config，用 `unofficial-sqlite3` 的
  config（target `unofficial::sqlite3::sqlite3`）；manifest 里声明的是同一端口族。

### pdfium（不进 vcpkg）

- `PDFBook.cpp` 运行时 `LoadLibraryW(L"pdfium.dll")` 动态加载全部 `FPDF_*`，
  **链接期零依赖**，不使用导入库。
- 预编译 DLL 位于 `third_party/pdfium/pdfium.dll`（头文件在 `third_party/pdfium/include`，当前源码未直接 include）。
- `app_win` 的 POST_BUILD 步骤把 `pdfium.dll` 与 `lang/` 语言包拷贝到输出目录，
  对齐 SimpleReader.vcxproj 的 `xcopy` PostBuildEvent。

## 与 vcxproj 设置的对应关系

| 设置 | vcxproj 现状 | CMake 骨架 |
|---|---|---|
| 工具集 | v142 | 生成器 Visual Studio 16 2019（=v142） |
| 字符集 | Unicode（全部工程） | `UNICODE _UNICODE` 全局定义 |
| 编码 | `/utf-8`（全部工程） | `/utf-8`（C/C++） |
| 一致性模式 | ConformanceMode=true | `/permissive-` |
| 警告等级 | W3（全部工程） | **W4（按 M1-C7 任务要求，非对齐项）** |
| 语言标准 | Book/SimpleReader=stdcpp20；litehtml/MML2SVG/ReadingRecorder=stdcpp17 | core 统一 C++20（含 litehtml/MML2SVG 部分，向上兼容）；recorder C++17 |
| 运行时库 | SimpleReader 显式 MultiThreadedDLL，其余默认 | `/MD`、`/MDd`（CMAKE_MSVC_RUNTIME_LIBRARY） |
| 预处理器定义 | WIN32/_CONSOLE/_DEBUG/NDEBUG | 由 CMake 按子系统/配置自动处理，不显式定义 |
| PostBuild | xcopy lang 包 + pdfium.dll | POST_BUILD `copy_directory` + `copy_if_different` |

## 已知差异与遗留问题

1. **只验证到 configure 层**：未执行完整编译/链接；编译期与链接期问题（如 C++20 对
   litehtml 源码的影响、系统库链接列表是否齐全）待首次构建验证。
2. **vcpkg DLL 运行时依赖**：x64-windows 三元组下 miniz/tinyxml2/blake3/cmark-gfm/
   lunasvg/freetype/sqlite3 均为动态库，构建后需随 exe 部署（vcpkg 工具链在 Windows 下
   构建时会自动 applocal 部署）；运行期未验证。
3. **manifest 模式**：presets 当前设 `VCPKG_MANIFEST_MODE=OFF`（classic 模式，直接用
   已装好的 `installed\x64-windows`，与 vcxproj 时代构建一致）。如需切换 manifest 模式，
   删除该缓存变量即可（首次 configure 会触发 vcpkg 按 vcpkg.json 安装到
   `build-cmake/vcpkg_installed`）。
4. `vcpkg.json` 中 wxwidgets 声明与实际源码使用脱节（源码暂未用 wx），属任务要求的前瞻声明。
