# third_party —— 第三方组件、版本与分发义务

本文件是**唯一权威清单**：任何「这个 DLL 是谁、什么版本、什么许可、分发时要带什么」的问题
都在这里回答，不再散落在 `NOTICE` / `README.md` / 关于页三处各自维护（三处曾经漂移过：
`NOTICE` 漏了 10 个真进二进制的组件，却多列了 ICU / wxWidgets / Skia 三个已删除依赖）。

## 一次性口径

- 版本一律取自构建机 `vcpkg/installed/vcpkg/status`（`Package` / `Version` 行），
  vendored 的取随源码带的 `VERSION.txt` 或头内版本宏。
- **版本快照日期：2026-12-21**。重构方法：`awk '/^Package:/{p=$2} /^Version:/{v=$2} /^Status: install ok installed/ && p=="<port>"{print v}'` 读 `vcpkg/installed/vcpkg/status`。
  注意：本仓库 `vcpkg.json` **没有 `builtin-baseline`**，所以这些版本是「那次构建实际用到什么」，
  不是清单锁定的版本；要让它们可复算，需要给 `vcpkg.json` 加 baseline（已挂账 B5）。
  复核时若与本表不一致，说明 vcpkg 树被升级过，按下面的刷新流程重取并同步 `NOTICE`。
- 许可证文本放在 `third_party/licenses/<port>.txt`，逐字来自
  `vcpkg/installed/x64-windows/share/<port>/copyright`（或用 vendored 目录自带的 `LICENSE`）。
  **不要改写、不要截断**。
- 「随二进制」列指该组件是否出现在 `app_wx.exe` 的运行时闭包里
  （判据：构建后 `Release/` 目录里的 DLL 集合，或 `cmake/deploy_runtime_dlls.cmake` 的导入表解析结果）。
- 刷新流程：`vcpkg` 升级后重跑
  `for p in <port 列表>; do cp "$VCPKG_ROOT/installed/x64-windows/share/$p/copyright" third_party/licenses/$p.txt; done`
  并同步本表与 `NOTICE` 的版本号。

## A. vcpkg 提供、随二进制分发

| 组件 | 版本 | 许可证 | 来源 | 随二进制 | 分发义务 | 文本 |
|---|---|---|---|---|---|---|
| freetype | 2.13.3 | FTL（本项目取 FTL，不用 GPLv2） | https://www.freetype.org/ | `freetype.dll` | **文档中必须致谢**，串见下 | `licenses/freetype.txt` |
| harfbuzz | 11.3.3 | Old MIT | https://github.com/harfbuzz/harfbuzz | `harfbuzz.dll` | 版权+两段免责须出现在所有副本 | `licenses/harfbuzz.txt` |
| fontconfig | 2.15.0 | MIT 式 | https://www.freedesktop.org/wiki/Software/fontconfig/ | `fontconfig-1.dll` | 版权+许可须出现在 supporting documentation | `licenses/fontconfig.txt` |
| expat | 2.7.1 | MIT | https://github.com/libexpat/libexpat | `libexpat.dll` | 附声明 | `licenses/expat.txt` |
| libpng | 1.6.50 | libpng-2.0 | https://www.libpng.org/ | `libpng16.dll` | 二进制须复现版权+免责 | `licenses/libpng.txt` |
| zlib | 1.3.1 | zlib | https://zlib.net/ | `zlib1.dll` | 附声明、不得歪曲来源 | `licenses/zlib.txt` |
| bzip2 | 1.0.8 | bzip2-1.0.6 | https://sourceware.org/bzip2/ | `bz2.dll` | 二进制须在文档中复现版权+条件+免责 | `licenses/bzip2.txt` |
| brotli | 1.1.0 | MIT | https://github.com/google/brotli | `brotlidec.dll`、`brotlicommon.dll` | 附声明 | `licenses/brotli.txt` |
| sdl3 | 3.2.22 | zlib | https://github.com/libsdl-org/SDL | `SDL3.dll` | 附声明、不得歪曲来源、不得移除声明 | `licenses/sdl3.txt` |
| sqlite3 | 3.50.4 | Public Domain | https://www.sqlite.org/ | `sqlite3.dll` | 无 | `licenses/sqlite3.txt` |
| lunasvg | 3.4.0 | MIT | https://github.com/sammycage/lunasvg | `lunasvg.dll` | 附声明 | `licenses/lunasvg.txt` |
| plutovg | 1.3.0 | MIT | https://github.com/sammycage/plutovg | `plutovg.dll` | 附声明 | `licenses/plutovg.txt` |
| miniz | 3.1.0 | MIT | https://github.com/richgel999/miniz | `miniz.dll` | 附声明 | `licenses/miniz.txt` |
| tinyxml2 | 11.0.0 | **zlib**（不是 MIT） | https://github.com/leethomason/tinyxml2 | `tinyxml2.dll` | 附声明、不得歪曲来源 | `licenses/tinyxml2.txt` |
| cmark-gfm | 0.29.0.13 | BSD-2-Clause | https://github.com/github/cmark-gfm | `cmark-gfm.dll`、`cmark-gfm-extensions.dll` | 二进制须复现版权+条件+免责 | `licenses/cmark-gfm.txt` |
| blake3 | 1.8.1 | CC0-1.0（本项目选此）/ Apache-2.0 | https://github.com/BLAKE3-team/BLAKE3 | `blake3.dll` | 选 CC0 → 无义务；双授权原文照抄保留 | `licenses/blake3.txt` |
| stb_image | 2024-07-29 | Public Domain / MIT | https://github.com/nothings/stb | 编入 exe | 附声明 | `licenses/stb.txt` |
| dirent | 1.26 | MIT | https://github.com/tronkko/dirent | 编入 `fontconfig-1.dll` | 附声明 | `licenses/dirent.txt` |

## B. 仓内 vendored 源码（编进二进制）

| 组件 | 版本 | 许可证 | 来源 | 分发义务 | 文本 |
|---|---|---|---|---|---|
| litehtml | 未记录（建议补 `VERSION.txt`） | BSD-3-Clause | https://github.com/litehtml/litehtml | 二进制须复现版权+条件+免责 | `litehtml/LICENSE`（= `licenses/litehtml.txt`） |
| gumbo | 0.14.1 / 2026-09-27 | Apache-2.0 | https://github.com/google/gumbo-parser | 附许可证全文 | `litehtml/src/gumbo/LICENSE`（= `licenses/gumbo.txt`） |
| toml++ | 3.4.0 | MIT | https://github.com/marzer/tomlplusplus | 声明须随副本 | 全文在 `tomlpp/toml.hpp` 头注释（= `licenses/toml++.txt`） |
| pdfium | 160.0.8165.0 | BSD-3-Clause | https://pdfium.googlesource.com/pdfium/ | 二进制须复现版权+条件+免责 | `pdfium/LICENSE` + `pdfium/licenses/`（18 份捆绑件） |

## C. 只进源码、不进二进制的依赖

| 组件 | 版本 | 许可证 | 说明 |
|---|---|---|---|
| boost (algorithm/string) | 1.88.0 | BSL-1.0 | 当前源码已无 `boost/` 引用（`grep -rn 'boost/' src/` 零命中），`find_package(Boost)` 仍挂着；BSL 明文豁免 object code 形态，二进制包不产生义务 |

## D. 字体

| 组件 | 许可证 | 义务 | 文本 |
|---|---|---|---|
| STIX General ×4（`data/fonts/*.otf`） | STIX Fonts License（基于 SIL OFL） | 不得删版权/商标；改版须改名；单个字体不得单独售卖；条款须随字体附上 | `data/fonts/LICENSE-STIX.txt`；副本随发布面走 `third_party/stix/LICENSE-STIX.txt` |

## E. 必须随二进制分发的文件（打包清单，`B1` 落地后由构建自动复制）

1. `LICENSE`（项目 MIT）
2. `NOTICE`（本仓库根）
3. `licenses/*.txt` — 上表所有「文本」列的原文（19 份 vcpkg + litehtml + gumbo + toml++ + pdfium）
4. `licenses/pdfium-third-party/` — `third_party/pdfium/licenses/` 的 18 份
5. `fonts/LICENSE-STIX.txt`

## F. 变更记录

- 2026-12-21：建立本清单（许可证合规审计）。同批修正：`NOTICE` 删去已移除的 ICU / wxWidgets / Skia（Skia 2026-12-17 移除，wxWidgets 同日由 SDL3 替换），补入 SDL3 / HarfBuzz / fontconfig / Expat / plutovg / Brotli / bzip2 / libpng / zlib / dirent，tinyxml2 许可证由 MIT 更正为 zlib。
