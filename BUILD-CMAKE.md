# SimpleReader —— CMake 构建说明（2026-11-30 结构重组后）

本文件对应重组后的 CMake 构建体系。**仓库根是 CMake 根目录**（`CMakeLists.txt`、
`CMakePresets.json`、`vcpkg.json` 均在仓库根），源码与第三方依赖也全部在仓库根内。

> 旧手写 `*.vcxproj` / `*.sln` 已在 CMake 全量构建验证通过后退役到
> `../残留待删/retired-vcxproj/`（仅移动、未删除），CMake 是唯一构建路线。

---

## 1. 重组后的目录布局（仓库根）

```
（仓库根 = CMake 根）
├─ src/                 # 全部源码（book/home/i18n/js/jsproto/math/platform/recorder/render/search/stats/stb_glue/tests/theme/ui/util；分类与完整映射见 docs/src-layout-2026-11-30.md）
├─ third_party/         # litehtml / pdfium / tomlpp
├─ assets/
│  ├─ res/              # homepage.html 等运行期资源
│  └─ lang/             # en-US.lang / zh-CN.lang
├─ data/                # ★ 测试样本与 fixture（见第 2 节）
├─ cmake/               # 拆分后的构建脚本（见第 5 节）
├─ CMakeLists.txt       # 顶层：只保留 project / 选项 / include
├─ CMakePresets.json
├─ vcpkg.json
├─ README.md / LICENSE / NOTICE / BUILD-CMAKE.md / .gitignore
├─ build-win-skia/      # ★ 主构建树（Skia 唯一后端，gitignore，不入库）；旧 build-win/（software 后端）退役失效
├─ docs/                # 项目文档（含 docs/reorg-map-2026-11-30.md 结构映射清单）
├─ 残留待删/            # 构建残留 / 旧工程文件归集（只移动、不删除，待后续清理）
├─ .git/
└─ .gitignore
```

### 2. data/ 布局约定（重要）

- **仓库根本体编译自包含**：把整个仓库根文件夹拷到另一台装好依赖（VS2019 + vcpkg +
  wxWidgets 等）的机器，即可 `configure + build` 出 `app_wx.exe` 与全部测试 exe，
  **编译/链接不依赖 `data/`**。
- **测试运行期样本在仓库根 `data/`**。
  CTest 通过 CMake 变量 `SR_TESTDATA_DIR` 定位样本，默认值为
  `${CMAKE_SOURCE_DIR}/data`，可用 `-DSR_TESTDATA_DIR=<绝对路径>` 覆盖。
- 若只拷贝仓库根而缺失 `data/`：`app_wx.exe` 正常构建运行；CTest 中依赖样本的
  用例（如 `headless_render`、`formats_and_render`）会因找不到样本而 `[SKIP]`/失败，
  这是本布局约定下的预期现象；把 `data/` 放回仓库根即可恢复。
- `data/fixtures/` 为多格式集成测试 fixture 目录（当前可为空，缺失分区自动 `[SKIP]`）。

---

## 3. 前置条件（Windows 本机验证口径）

- **Visual Studio 2019 Community（v142 工具集，16.11）**，含 C++ 桌面开发 workload。
- **必须使用 VS2019 自带的 CMake 完整路径**（已探测确认存在）：

  ```
  C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe
  ```

  > ⚠️ **禁止直接使用 PATH 上的裸 `cmake` 命令**：PATH 中的 CMake 3.21.3 会触发
  > FujitsuClang 识别异常（`The C compiler identification is ... Fujitsu` 之类误判），
  > 导致 configure 失败。下文统一用 `$cmake` 变量指向 VS2019 自带 cmake。

- **vcpkg（classic 模式）**：本机位于
  `C:\Users\MoYi-Sheep\AppData\Local\Programs\vcpkg`，`x64-windows` 三元组已装好
  wxwidgets / qjs(quickjs-ng) / cmark-gfm / blake3 / lunasvg / tinyxml2 / miniz /
  freetype / sqlite3 / boost 等。当前为 **classic 模式（`VCPKG_MANIFEST_MODE=OFF`）**，
  保持现状即可构建，不要切 manifest 模式。
- **Skia 为唯一渲染后端（2026-11-30 SoftwareBackend 退役后）**：两平台均
  `find_package(unofficial-skia CONFIG REQUIRED)`，**缺失即 configure 硬失败**，不再有
  software/auto 回退。Windows 用**混合 triplet**：`x64-windows-rel` 取 unofficial-skia/
  skia.dll 及其伴随 DLL，`CMAKE_PREFIX_PATH` 指向 `x64-windows` 取 wxwidgets/quickjs/
  cmark-gfm（配方见第 9 节，preset `windows-x64-skia-release`）。Linux 用 vcpkg `x64-linux`
  或直编脚本 `cmake/skia-linux-build.sh`（见第 9 节）。
- **`VCPKG_ROOT` 会话级设置**：仅在当前 PowerShell 窗口设置，**不改系统环境变量、不改 PATH**：

  ```powershell
  $env:VCPKG_ROOT = "C:\Users\MoYi-Sheep\AppData\Local\Programs\vcpkg"
  ```

  `CMakePresets.json` 中工具链路径已改为 `$env{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake`，
  不再硬编码本机绝对路径。

---

## 4. 配置 / 构建 / 测试（Windows，PowerShell，Skia 唯一后端）

以下命令均在 **仓库根** 内执行；主构建树为 `build-win-skia`（已加入 `.gitignore`）。
旧的 `build-win`（software 后端）在 SoftwareBackend 退役后**失效**，不再作为主树。

```powershell
# 0) 会话级环境（每个新 PowerShell 窗口都要先设）
$env:VCPKG_ROOT = "C:\Users\MoYi-Sheep\AppData\Local\Programs\vcpkg"
$cmake = "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
cd "C:\Users\MoYi-Sheep\Desktop\SimpleReader_AI\SimpleReader_ChatGPT_V1\SimpleReader"

# 1) configure（Release；VS2019 多配置生成器；混合 triplet 取 skia + x64-windows 依赖）
& $cmake -S . -B build-win-skia -G "Visual Studio 16 2019" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows-rel `
  -DCMAKE_PREFIX_PATH="$env:VCPKG_ROOT/installed/x64-windows" `
  -DVCPKG_MANIFEST_MODE=OFF `
  -DSIMPLEADER_BACKEND=skia `
  -DSIMPLEADER_ENABLE_JS=ON `
  -DSIMPLEADER_BUILD_WX=ON

# 2) Release 全量构建（app_wx.exe + 全部已启用测试 exe）
& $cmake --build build-win-skia --config Release --parallel

# 3) 全量 CTest（VS 多配置生成器必须带 -C Release）
& $cmake -E chdir build-win-skia ctest -C Release --output-on-failure
# 或直接用同目录 ctest.exe：
#   & "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe" -C Release --output-on-failure
```

> 若 `app_wx.exe` 最终链接报 LNK1104（文件被运行中的 SimpleReader 进程占用），**不要杀用户进程**：
> 测试目标（CTest）不依赖 app_wx，可先构建/运行测试；待进程退出后单独重链 app_wx 即可。

### 4.1 使用 Preset（等价写法，推荐）

```powershell
# Windows x64（构建树 build-cmake；preset 内工具链走 $env:VCPKG_ROOT）
& $cmake --preset windows-x64-release
& $cmake --build --preset windows-x64-release
& $cmake -E chdir build-cmake ctest -C Release --output-on-failure
```

> **2026-12-19：`windows-x64-skia-base` / `windows-x64-skia-release` 已删除。**
> Skia 后端已在 `cmake/deps.cmake:45` 被强制为 `sdl`（`SIMPLEADER_BACKEND` FORCE sdl），
> 那两个 preset 的 `x64-windows-rel` 混合 triplet 与 `CMAKE_PREFIX_PATH=.../skia-install`
> 不再有消费方，留着只会误导。`linux-x64-*` 同步去掉了同样的 skia 前缀。
> 本节 §9 与 §10 中的 skia 内容保留为历史记录。

### 4.2 Linux / WSL（新增 preset，本机 Windows 不执行）

```bash
export VCPKG_ROOT=/path/to/vcpkg
cmake --preset linux-x64-release     # Unix Makefiles，构建树 build-linux，triplet x64-linux
cmake --build --preset linux-x64-release
ctest --test-dir build-linux --output-on-failure

# WSL 专用 preset（构建树 build-wsl，其余继承 linux-x64-base）
cmake --preset wsl-x64-release
cmake --build --preset wsl-x64-release
```

> Linux 门控测试 `linux_book_smoke`（`test_linux_book_smoke.cpp`）仅在
> `CMAKE_SYSTEM_NAME STREQUAL "Linux"` 时构建并注册；Windows 下不定义该目标，不影响 Windows 套件。

---

## 5. CMake 脚本拆分（行为等价，目标名不变）

顶层 `CMakeLists.txt` 只保留 `project()`、选项声明与 `include()`；具体实现拆到 `cmake/`：

| 文件 | 职责 |
|---|---|
| `cmake/deps.cmake` | git 短哈希注入、MSVC/非 MSVC 编译选项、UNICODE 字符集、Skia 唯一后端（unofficial-skia REQUIRED，缺失硬失败）、vcpkg/系统依赖 `find_package`、stb/toml++ 路径、quickjs-ng(JS) 开关 |
| `cmake/core.cmake` | 静态库 `core`（Book + litehtml + 内嵌 gumbo + MML2SVG）、`recorder`、`sr_js`、`platform` |
| `cmake/app_wx.cmake` | 唯一主壳 `app_wx`（WIN32 GUI 分支 / Linux 分支；POST_BUILD 部署 pdfium.dll、lang、res） |
| `cmake/tests.cmake` | `enable_testing()`、`SR_TESTDATA_DIR` 变量、include 四个测试分域文件 |
| `cmake/tests_parsers.cmake` | 解析器/格式/安全/转换域测试 |
| `cmake/tests_djvu.cmake` | DjVu 专项域（当前为空桩，待后续新增） |
| `cmake/tests_render.cmake` | 渲染后端/排版出图/性能探针域测试 |
| `cmake/tests_host.cmake` | 宿主/UI 模型/设置/记录/JS 引擎/平台域测试（含 Linux 门控 `linux_book_smoke`） |
| `cmake/deploy.cmake` | ALL 目标 `sr_deploy_runtime`：依赖全部 EXE，对输出目录求依赖并集后调用部署脚本 |
| `cmake/deploy_runtime_dlls.cmake` | `file(GET_RUNTIME_DEPENDENCIES)` 递归闭包 + 来源分类 + 显式 pdfium；同名多目录冲突非致命（见第 10 节） |

### 5.1 21 个测试/探针目标的分域归属

| 分域文件 | 目标 |
|---|---|
| `tests_parsers.cmake` | `test_mathml_to_tex`、`test_font_obfuscation`、`test_media_fallback`、`test_hardening`、`debt_s2_probe`（非 CTest）、`test_formats_and_render` |
| `tests_djvu.cmake` | （空桩；多格式集成在 `test_formats_and_render`） |
| `tests_render.cmake` | `test_headless_render`（Skia 后端，保留 TXTBook 章节用例）、`test_skia_render`（Skia + 平台分目录 golden 基准）、`test_math_raster`、`test_perf_baseline`（非 CTest，Skia） |
| `tests_host.cmake` | `test_utf`、`test_settings_toml`、`test_homepage_template`、`test_fullbook_search`、`test_selection_model`、`test_palette_catalog`、`test_breadcrumbs`、`test_locale_fallback`、`test_recorder_migration`、`test_jsproto`、`test_js_chapter`；另含 Linux 门控 `test_linux_book_smoke` |

> 后续多个并行任务各自只改自己的分域文件（`tests_parsers/djvu/render/host.cmake`），
> 避免在同一文件冲突；新增测试在对应分域文件内 `add_executable + add_test`。

---

## 6. 依赖与运行期部署（要点）

- **vcpkg classic 模式**：`VCPKG_MANIFEST_MODE=OFF`，直接使用 `installed/x64-windows`；
  `vcpkg.json` 仍声明依赖清单（manifest 模式切换时可用）。
- **pdfium 不进 vcpkg**：`pdf_book.cpp` 运行时 `LoadLibraryW("pdfium.dll")` 动态加载，
  链接期零依赖；预编译 DLL 在 `third_party/pdfium/`，由 `app_wx` 的 POST_BUILD 拷贝到输出目录。
- **gumbo**：vcpkg 端口无 CMake config，`core` 按 litehtml.vcxproj 内嵌编译 gumbo C 源码，不链接 vcpkg gumbo。
- **JS 引擎**：`SIMPLEADER_ENABLE_JS=ON` 时经 vcpkg `qjs`（quickjs-ng）启用 `sr_js` 与
  `test_jsproto`/`test_js_chapter`；找不到 qjs 时自动降级为不执行脚本（仅 WARNING）。
- **渲染后端（唯一 Skia）**：SoftwareBackend 已于 2026-11-30 退役（源文件 `git mv` 至
  `../残留待删/retired-software-backend/`，保留相对结构、未物理删除）。`deps.cmake` 两平台
  强制 `find_package(unofficial-skia CONFIG REQUIRED)`，`SIMPLEADER_BACKEND` 被 `FORCE` 为 `skia`；
  无 auto/software 回退、无 skia_shim 转发头生成。应用自身不再直接链接 Freetype（freetype 经
  skia/harfbuzz 传递进入运行时 DLL 闭包）。

---

## 7. 本机验证记录（2026-11-30，build-win，VS2019 自带 cmake）

> 本节由重组验证实际执行后回填，见 `docs/reorg-map-2026-11-30.md` 的构建/CTest 证据摘要。
>
> **2026-11-30 退役更新**：本节 software 树（build-win，17/17）为 SoftwareBackend 退役前的历史记录；
> Skia 唯一后端退役后的实测（构建 / CTest / DLL 闭包 / 挂起项）见
> `../docs/backend-retirement-2026-11-30.md`，主构建树为 `build-win-skia`。

- configure：✅ 退出码 0（VS2019 MSVC 19.29，software 后端，`SR_TESTDATA_DIR=../testdata`，当时口径；现为 `data/`）。
- Release 全量构建：✅ EXIT 0；产物 20 个 EXE / 25 个 DLL（见第 10 节）。
- 全量 CTest：✅ **17/17 通过**，Total Test time 14.94s（日志 `build-win/ctest-crashfix-full.log`）。
- skia 后端另见第 9 节：`build-win-skia` 构建 EXIT 0、CTest **19/19**（20.11s）。
- 完整旧→新映射、残留清单与证据见 `docs/reorg-map-2026-11-30.md`。

---

## 8. 首页 / 退出 / 开书冒烟脚本 `scripts/verify-home-stay.ps1`

三阶段：Phase1 首页停留（默认 120s，Win32 枚举 `#32770` 与异常标题、扫新 dump）；
Phase2 多次启动-优雅退出（覆盖退出析构路径）；Phase3 EPUB/PDF/TXT 开书冒烟。
默认隔离 `SR_SETTINGS_DIR` 与 `[storage] data_dir` 到 `-SettingsDir`，不污染用户 Documents 数据目录。

- **口径（2026-11-30 用户决定）**：Phase1 首页空闲 wx 异常对话框为**已知挂起缺陷**，默认标
  `KNOWN-SUSPENDED`、不计新增失败；进程早退 / 新 `sr_crash_*.dmp` 仍判 FAIL。
  `-StrictHome` 把 Phase1 对话框转为硬 FAIL（修复后验收用）；Phase2/3 出现对话框一律 FAIL。
- 脚本存为 **UTF-8 with BOM**，Windows PowerShell 5.1（`powershell -File`）与 pwsh 7 均解析通过。

```powershell
# software 树（默认 ExeDir=build-win/Release）
powershell -ExecutionPolicy Bypass -File scripts\verify-home-stay.ps1 -HomeStaySeconds 120
# 修复后硬验收：
powershell -ExecutionPolicy Bypass -File scripts\verify-home-stay.ps1 -StrictHome -HomeStaySeconds 120
# skia 树
powershell -ExecutionPolicy Bypass -File scripts\verify-home-stay.ps1 `
  -ExeDir build-win-skia\Release -SettingsDir build-win-skia\verify-skia-settings `
  -HomeStaySeconds 20 -QuickCycles 1
```

常用参数：`-ExeDir`、`-TestData`、`-HomeStaySeconds`、`-QuickCycles`、`-SkipBooks`、
`-SettingsDir`、`-NoIsolateData`、`-StrictHome`。

---

## 9. Skia 唯一后端：Windows 混合 triplet 配方（主路线）与 Linux 获取

> 2026-11-30 SoftwareBackend 退役后，本节配方即**唯一** Windows 构建路线；`build-win-skia`
> 为主构建树。等价 preset：`windows-x64-skia-release`（见 §4.1）。

本机 `x64-windows-rel` 有 unofficial-skia/skia.dll + icu/harfbuzz/图像依赖（26 DLL），
缺 wxwidgets/quickjs/cmark-gfm；`x64-windows` 依赖全（113 DLL）但无 skia。混合配方：
目标 triplet 用 `x64-windows-rel`（取 skia），`CMAKE_PREFIX_PATH` 指向 `x64-windows`（取 wx/quickjs/cmark）。

```powershell
$env:VCPKG_ROOT = "C:\Users\MoYi-Sheep\AppData\Local\Programs\vcpkg"
$cmake = "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
cd "C:\Users\MoYi-Sheep\Desktop\SimpleReader_AI\SimpleReader_ChatGPT_V1\SimpleReader"

& $cmake -S . -B build-win-skia -G "Visual Studio 16 2019" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows-rel `
  -DCMAKE_PREFIX_PATH="$env:VCPKG_ROOT/installed/x64-windows" `
  -DVCPKG_MANIFEST_MODE=OFF `
  -DSIMPLEADER_BACKEND=skia `
  -DSIMPLEADER_ENABLE_JS=ON -DSIMPLEADER_BUILD_WX=ON

& $cmake --build build-win-skia --config Release --parallel
& "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe" `
  --test-dir build-win-skia -C Release --output-on-failure
```

- 退役前基线（2026-11-30 重组后、SoftwareBackend 退役前）：22 EXE / 30 DLL，CTest 19/19
  （含 `test_skia_render`、`test_math_raster`）；`skia.dll/harfbuzz*.dll` 仅在 skia 树。
  退役后的 EXE/DLL/CTest 实测数以 `../docs/backend-retirement-2026-11-30.md` 为准。
- 部署脚本 `deploy_runtime_dlls.cmake` 已适配混合 triplet：同名 DLL 多目录冲突非致命
  （`CONFLICTING_DEPENDENCIES_PREFIX`），`DIRECTORIES` 仅放 vcpkg bin 根，roots 去重保序。
- quickjs 在本机为静态链接，运行期无需 quickjs.dll。

### 9.1 Linux 预编译 Skia 获取 / 安装（二选一）

Linux 同样强制 `unofficial-skia CONFIG REQUIRED`。两种获取方式：

**方式 A：vcpkg `x64-linux`（推荐，与 Windows 同源）**

```bash
export VCPKG_ROOT=/path/to/vcpkg
# 经典模式（与 Windows 一致 VCPKG_MANIFEST_MODE=OFF）：先安装 skia 及其依赖
"$VCPKG_ROOT/vcpkg" install unofficial-skia:x64-linux
# 配置 / 构建 / 测试（preset 见 §4.2，构建树 build-linux）
cmake --preset linux-x64-release
cmake --build --preset linux-x64-release
ctest --test-dir build-linux --output-on-failure
```

**方式 B：直编 Skia 134（绕过 vcpkg x64-linux 的依赖构建/磁盘压力）**

活动脚本已固化在 `cmake/skia-linux-build.sh`（原 `残留待删/build-cmake/skia-linux-build.sh`）：

```bash
# 1) 系统依赖（apt，Debian/Ubuntu）
sudo apt-get install -y build-essential ninja-build pkg-config \
  libfreetype-dev libfontconfig1-dev zlib1g-dev libpng-dev
# 2) 准备 ~/skia-src（解包 google-skia aefbd940  tar.gz）与 Linux gn（~/gn-src/out/gn）
# 3) 直编并安装到 ~/skia-install（include/skia + lib/libskia.a + unofficial-skiaConfig.cmake）
bash cmake/skia-linux-build.sh
# 4) 接入 CMake（CMAKE_PREFIX_PATH 指向直编产物；其余 wx/quickjs 等仍由 vcpkg/系统提供）
cmake -S . -B build-linux -G "Unix Makefiles" \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DVCPKG_TARGET_TRIPLET=x64-linux -DVCPKG_MANIFEST_MODE=OFF \
  -DCMAKE_PREFIX_PATH="$HOME/skia-install" -DSIMPLEADER_BACKEND=skia
cmake --build build-linux --config Release -j
```

> 直编脚本生成的手写 `unofficial-skiaConfig.cmake` 以 `unofficial::skia::skia` 目标名对齐
> vcpkg，`INTERFACE_LINK_LIBRARIES` 仅用原始库名（freetype/fontconfig/z/png/dl），不依赖
> `Freetype::Freetype` CMake 目标。Linux 侧若 skia 依赖缺失且无法在免确认、合理代价内补齐，
> 按 `../docs/backend-retirement-2026-11-30.md` 的挂起清单登记，不阻塞 Windows 交付。

---

## 10. Release DLL 依赖闭包精简（software：保留 25 / 移出 324）

旧逻辑 glob 整个 vcpkg `bin`（`x64-windows/bin` 113 DLL，含 SDL/sfml/raylib/glfw/sciter/音频/WebView2 等无关项）。
新逻辑 `cmake/deploy_runtime_dlls.cmake` 用 `file(GET_RUNTIME_DEPENDENCIES)` 递归求真实导入闭包，
按来源分类（vcpkg bin 拷贝 / OUT_DIR 已就位 / 系统 DLL 跳过），并显式拷贝运行期 `LoadLibrary` 的 `pdfium.dll`。

- software Release 最终 **25 个 DLL**：blake3、brotlicommon、brotlidec、bz2、cmark-gfm-extensions、cmark-gfm、
  freetype、jpeg62、liblzma、libpng16、libsharpyuv、libwebp、libwebpdecoder、libwebpdemux、lunasvg、miniz、
  pcre2-16、pdfium、plutovg、sqlite3、tiff、tinyxml2、wxbase331u_vc_x64_custom、wxmsw331u_core_vc_x64_custom、zlib1。
- 被移出的 **324 个 DLL** 仅移动到 `../残留待删/release-dlls-excess/`（未删除）；精简后 CTest 17/17、冒烟通过。
- 同一脚本对 software/skia 双后端通用，skia 闭包自动包含 skia/harfbuzz 等，无需硬编码后端清单。

---

## 11. 已知问题与归档

- **首页空闲 wx 异常弹窗（挂起未修）**：`std::bad_function_call`（空 `std::function`），
  完整线索 / dump / cdb 脚本 / 复现与重启排查见
  [`../docs/known-issue-home-idle-exception-2026-11-30.md`](../docs/known-issue-home-idle-exception-2026-11-30.md)。
  验证脚本已将其隔离为 KNOWN-SUSPENDED，勿与新增异常混淆。
- **退出期静态析构崩溃（已修，保留）**：历史上 `software_backend.cpp` / `skia_metrics.cpp` 的函数内
  static 单例改为堆上永不释放（`static auto* reg = new T(); return *reg;`），修复退出时 `delete_font`
  访问已销毁 map；SoftwareBackend 退役后该修复在 `skia_metrics.cpp` 中继续生效。
- 结构重组完整映射、残留清单、双后端证据与挂起事项见
  [`../docs/reorg-map-2026-11-30.md`](../docs/reorg-map-2026-11-30.md)。

---

## 12. Sanitizer 常驻通道（ASan / UBSan，2026-12-19）

越界/UAF/未定义行为只在特定输入下才崩，常规 CTest 抓不到。这里提供一条**常驻**的
sanitizer 构建 + ctest 通道，把这类缺陷变成会亮红的回归。

### 12.1 树形与开关

两个 preset 都是"只构建 core（解析器）+ 只依赖 core 的测试"：

| preset | 平台/编译器 | 标志 | 构建树 |
| --- | --- | --- | --- |
| `windows-x64-asan` | Windows / VS2022 MSVC | `/fsanitize=address`（MSVC 无 UBSan） | `build-asan` |
| `linux-x64-asan` | Linux / WSL、gcc 或 clang | `-fsanitize=address,undefined -fno-omit-frame-pointer -g` | `build-linux-asan` |

它们共同固定这些缓存变量：

```
SIMPLEADER_BUILD_TESTS=ON        # 启用测试
SIMPLEADER_CORE_TESTS_ONLY=ON    # 跳过 render/appcore/app_wx，只编 core + 中性测试
SIMPLEADER_BUILD_WX=OFF
SIMPLEADER_ENABLE_JS=OFF         # 不拉 quickjs-ng，避免把 JS 木马面混进解析通道
SR_ENABLE_ASAN=ON                # 部署 asan 动态运行时 + 补 /Zi + 打 sanitizer 标签
```

`sanitizer` 标签集合（`ctest -L sanitizer` 单选、`-LE sanitizer` 排除）：

- `fuzz_parsers`、`largefile_e2e`（`cmake/tests_fuzz.cmake`）
- `parser_fuzz`、`rar_unpack`、`parser_security`、`mobi`、`chm`、`epub_boundary`、
  `pdf`、`pdf_stream`、`container_stream`、`mobi_css`、`epub_toc`、`book_errors`
  （`cmake/tests_parsers_core.cmake`，与常规树共用同一份清单）

CTest 环境由 `sr_register_sanitizer_tests` 统一注入：
`ASAN_OPTIONS=detect_leaks=0:abort_on_error=1:allocator_may_return_null=1`、
`UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`。
`detect_leaks=0` 是有意的：解析器存在一次性泄漏点（见 §11 的单例口径），
泄漏单独跟踪，不让整条通道长期红着——**它检的是越界/UAF/UB，不是内存泄漏**。

### 12.2 跑法（Windows）

```powershell
$env:VCPKG_ROOT = "C:\Users\MoYi-Sheep\AppData\Local\Programs\vcpkg"
& "C:\Program Files\CMake\bin\cmake.exe" --preset windows-x64-asan
& "C:\Program Files\CMake\bin\cmake.exe" --build --preset windows-x64-asan     # /m:2，别抢核
& "C:\Program Files\CMake\bin\ctest.exe" --preset windows-x64-asan -L sanitizer
```

构建树默认 `build-asan/`（被 `.gitignore` 的 `build-*/` 覆盖）。磁盘紧张时可
`--preset windows-x64-asan -B ~/.capy/work/build-asan` 把树放到仓库外。

### 12.3 实现位置

- `cmake/asan.cmake`：`sr_test_deploy_runtime(<target>)` 把三方 DLL、`pdfium.dll`
  以及（ASan 树）`clang_rt.asan_dynamic-x86_64.dll` + 同工具集 `vcruntime/msvcp`
  拷到测试 exe 目录；`sr_register_sanitizer_tests(<test>...)` 打标签与注入环境。
  工具集目录从 `CMAKE_CXX_COMPILER` 推导，VS2019/VS2022 都适用（旧版硬编码 VS2019 路径）。
- `SR_ENABLE_ASAN` 只负责"运行期部署与标签"；**sanitizer 编译/链接标志必须来自 preset**
  （`CMAKE_C/CXX_FLAGS`）——core/htmlcore/platform 是静态库，必须在全树层面加标志。

### 12.4 Linux 通道的前置依赖

`linux-x64-asan` 需要 `.wsl-deps/` 之外的系统依赖（Debian/Ubuntu）：

```bash
sudo apt install build-essential cmake pkg-config \
     libtinyxml2-dev libboost-dev libharfbuzz-dev libfontconfig1-dev \
     libfreetype-dev libsqlite3-dev libstb-dev cmark-gfm-dev  # cmark-gfm 若 apt 无则源码装
# 源码安装（上游无 CONFIG 导出）：miniz、lunasvg、blake3 → /usr/local，见 §9/§4.2 的坑位说明
```

Linux 主线的构建树由跨平台线程维护；本文件只约定 sanitizer 通道消费它。

---

## 13. 性能基线回归（`tests/perf/perf-baseline.json`，2026-12-19）

性能数字此前只靠手测（`SR_PAINT_STATS`、口口相传的 "51→92fps"），回退无声。
`test_perf_baseline` 现在带阈值比较，注册为 CTest **`perf_baseline`**（`LABELS perf`）。

### 13.1 测什么

固定输入（`data/` 里已有的五格式语料，不引入新大文件），离屏 `HeadlessRenderer` 路径，
窗口 900×680，逐帧复现宿主 `on_paint` 全链路（begin → clear → draw → end → rgba 读回）：

| 基线字段 | 含义 |
| --- | --- |
| `open_ms` | 开书 + 解析（`BookFactory::create` + `load`） |
| `layout_ms` | 首屏排版 |
| `first_paint_ms` | 首帧 begin→读回 |
| `frame_p50_ms` / `frame_p95_ms` | 滚动帧耗时分位 |
| `draw_mean_ms` | 单帧绘制（draw-only，隔离光栅本体） |
| `switch_mean_ms` | 翻章排版均值 |

### 13.2 阈值口径

- 自校准：先取本轮所有指标 `cur/base` 的**中位数**当「本机整体变慢倍数」`k`
  （夹在 1–8 之间），判定用 `cur/base/k > scale`。4 核机器上并行构建/杀毒扫描会把整轮
  一起放大（实测同一棵树 `open_ms` 13→310ms，ratio 24），这样只抓「单个指标相对恶化」，
  不会因为同时有别的构建就把整条通道刷红。
- 判定：归一化后 `> scale` 记 FAIL；`cur` 同时超过 `base × scale + 3ms` 且归一化后
  `> 1.5` 记接近阈值的警告。
- `scale`：Release **2.0**、Debug **3.0**（`SR_PERF_SCALE` 可覆写，须 >1）。
- **默认 advisory**：超阈值只打印 `WARN`、**exit 0**；`SR_PERF_STRICT=1` 才 exit 1。
  这台 4 核机同时跑别的构建时计时不可信，让红灯常亮只会训练人忽略它。
- 基线元数据记录 `platform / build_type / cpu / cores / view / frames / git / recorded_at`；
  平台、核数或构建类型与当前不一致 → 自动降级为"只报告"，避免换机器背锅。
- 每本书跑 `SR_PERF_PASSES` 次（默认 2）逐指标取**最小值**：单次计时偶发尖峰不算回归。
- 退出码：默认 0（通过/仅警告）；`SR_PERF_STRICT=1` 且超阈值时 1。

### 13.3 跑法与录基线

```powershell
# 只跑性能回归（常规 ctest 里排除它：ctest -LE perf）
ctest -R perf_baseline -C Release --output-on-failure

# 训练/重录基线（换机器、换构建类型、有意优化后）
test_perf_baseline.exe <repo>/data <build>/test-perf-baseline --update-baseline
# 等价：$env:SR_PERF_UPDATE=1

# 只复测单个格式 / 换帧数
$env:SR_PERF_FILTER="EPUB"; $env:SR_PERF_FRAMES=25
# 换基线文件
$env:SR_PERF_BASELINE="D:\base\perf.json"
```

输出：stdout 的 `PERF | ...` 行（逐书全字段）+ `PERF-GATE | ...` 行（逐指标判定），
以及构建树 `test-perf-baseline/perf-baseline-current.json`（与基线同格式，可直接 diff）。

基线文件本身入库（`tests/perf/perf-baseline.json`），一次改动即可在 PR 里看到性能取舍。

> 入库这份基线是在 **LTCG=ON** 的树上录的（当时默认还没改成 opt-in）；默认口径 LTCG=OFF
> 通常慢约 5%，所以它当上界看。`meta.git` / `meta.recorded_at` 属于信息性字段，
> 已删除以免与默认构建口径混淆；`meta.note` 里写了录制条件与重录方法。

---

## 14. LTCG 改为 opt-in（2026-12-19）

`CMakeLists.txt` 原来在 Release 下无条件开 `CMAKE_INTERPROCEDURAL_OPTIMIZATION`，
导致每个 TU 带 `/GL` 编译——`render` 库单个 TU 就能从 1 分钟级涨到 10 分钟以上，
5% 的运行时收益换来一个数量级的构建时间。

现在：

| 场景 | 命令 | LTCG |
| --- | --- | --- |
| 日常开发 / 验证 / ctest | `cmake --preset windows-x64-release` | **OFF**（普通 `/O2`） |
| 最终发布打包 | `cmake --preset windows-x64-release-lto` | ON（`/GL` + `/LTCG`） |

开关是 `-DSR_ENABLE_LTCG=ON`（默认 OFF），只有 MSVC + Release 组合才生效，否则打印一行
提示后忽略。`+5% 运行时 / -10% 体积` 的出处在原 `CMakeLists.txt` 注释，本轮没有重新测。

> 注：VS 多配置生成器下这个开关**照样生效**（preset 显式设了 `CMAKE_BUILD_TYPE=Release`，
> 实测 68 个 `.vcxproj` 都带 `WholeProgramOptimization=true`），不是只影响 Ninja/Make。
