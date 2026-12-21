# Simple Reader

一个简单的阅读器，支持 EPUB / MOBI / DjVu / CHM / CBR / CBZ

## 开发说明
使用AI辅助开发（当贝AI，Kimi K2, DeepSeekV3/R1，问小白, DeepSeekV3.2），人工调试加优化功能，估计可能存在许多问题，暂时懒优化了

## 📌 功能
- 分页模式（A4/Letter/自定义页型 + 20mm 边距，块边界吸附切页；菜单「设置→分页模式」切换，连续模式保留）
- PDF 阅读（pdfium 动态加载，third_party/pdfium/pdfium.dll 随程序分发）
- 阅读统计（设置→阅读统计：总时长/今日/连续天数/近 7 日柱状图/每本书 Top10）
- 多语言界面（assets/lang/ 语言包，按系统语言自动加载）
- TXT 大文件虚拟化（128KB 分块）、目录层级树（EPUB/MOBI/CHM）
- EPUB 阅读器
- MOBI 阅读器（无压缩 / PalmDOC / HUFF-CDIC；真实目录；插图；CP1252/UTF-8；支持 .mobi/.azw/.azw3/.prc；DRM 文件除外）
- MOBI/AZW3 完善（纯 KF8 独立支持；HUFF/CDIC 记录计数修复；CNCX 目录标题；kindle:flow 资源；图像懒加载）
- CHM 帮助文档阅读器（.chm：ITSF v2/v3 容器；自研 LZX 解压；.hhc 目录；主题内图像/ CSS 服务；GBK/UTF-8 编码自动转换；主题间跳转）
- CBR 漫画阅读器（.cbr：RAR4/RAR5 容器解析；store 直通；LZSS/PPMd 压缩解包；solid 顺序链；加密条目明确拒绝）
- CBZ 漫画阅读器
- DjVu 阅读器（文本层渲染、元数据、多页；自研解码器支持 JB2/MMR 掩码、IW44 背景/前景小波（含渐进分片）、FGbz 调色板与内嵌 JPEG，扫描页直接出图）
- 可指定字体、调整字体大小、行高、页面宽度和页面缩放
- 支持SVG渲染
- 支持MathML渲染（有点慢）
- 点击预览（点击图片弹出窗口查看大图， 右键取消）
- 悬浮预览（鼠标悬停某些页内跳转链接时，弹出窗口预览）
- 性能优化（滚动动画 60fps、EPUB 资源缓存 LRU 零拷贝、字数统计移至加载线程、章节拼接内存预留）
- `.zip`/`.rar` 按容器魔数兜底识别为 CBZ/CBR


## ⚠️ 已知限制

各格式解析器内置了防畸形/恶意文件的硬上限（数值取自代码常量）。达到上限时的行为分两类：**拒绝**（打开失败或该条目读取失败）与**截断**（超出部分不显示）。

| 格式 | 上限 |
|------|------|
| CBZ | 页数 10000（超出截断）；单页解压 256MB；页缓存 256MB / 64 页（LRU） |
| CBR | 页数 10000（超出截断）；单条目解压 512MB；页缓存 256MB；仅 RAR4/RAR5，RAR3 专有过滤器/音频块与 RAR 头部加密（`-hp`）不支持 |
| PDF | 页数 20000（超出截断）；单页输出最大边长 1600px 且 ≤ 4000 万像素（自动降采样）；页面缓存 96MB / 12 页 |
| DjVu | 页数 20000（超出拒绝）；单页渲染最大边长 16384 且 ≤ 4000 万像素；输出 PNG 最大边长 2400px |
| EPUB | 单条目解压 128MB；资源缓存 96MB；整本累计解压 8GiB 或压缩比超过 200:1 后拒绝后续解压 |
| CHM | 单条目解压 128MB；条目数 200000；LZX 帧缓存 48MB；主题缓存 48MB |
| MOBI | 单记录解压 1MB；EXTH 10000 条；INDX 单链记录 50000 条、累计 200000 条（超出按损坏处理） |
| TXT | 分块目标 128KB / 无换行硬上限 512KB（自动切块，不丢内容）；渲染缓存 16MB / 12 块 |
| HTML | 单个本地资源 64MB |

DRM/加密内容（EPUB 内容加密、MOBI 加密记录）会明确报“加密”并拒绝打开。

**CSS 不支持的特性**（写了等于没写，不要按浏览器行为预期）：`transform`、`transition`/`animation`、`filter`、`text-shadow`、`text-overflow`、`word-break`/`overflow-wrap`、`letter-spacing`/`word-spacing`、`writing-mode`/`direction`（竖排/RTL 排版）、`@page`/`page-break-*`、`@container` 查询、`position:sticky`、以及 `prefers-color-scheme` 等媒体特性。**暗色主题必须走 `user_styles` 注入**（`var(--sr-*)`），写 `@media (prefers-color-scheme: dark)` 永远不生效。细节与完整媒体特性清单见 [docs/css-support-limits.md](docs/css-support-limits.md)。
书内 JavaScript 已退役（2026-12-19，见 `docs/decisions/retire-js.md`）：不执行任何书内脚本。交互式 EPUB 组件（自测题、拖拽练习等）与 CHM 话题内的脚本交互不支持；MathJax 的 `<script>` 不执行，数学内容走原生 MathML 路径。

GUI 自测 `tabs_orchestrator` 的断言全过，但进程在写完成绩后的退出期偶发 `Access violation`（既有问题，与 JS 退役无关：退役前的基线树 `d964a979` 同样复现）。根因判断：自测在 `wxEVT_TIMER` 回调栈内直接调 `wxTheApp->ExitMainLoop()`，退出期仍会触达已析构的宿主对象；该崩溃只影响自测进程退出码，不影响正常阅读，后续单独修。


## ⌨️ 快捷键

### 文档操作
| 快捷键               | 功能                |
|----------------------|---------------------|
| `F5`                 | 重新加载文档        |
| `Ctrl + O`           | 打开文件            |
| `Tab`                | 切换目录窗口        |

### 字体调整
| 快捷键               | 功能                |
|----------------------|---------------------|
| `Ctrl + +`/`Ctrl + =`| 增大字体            |
| `Ctrl + -`           | 减小字体            |
| `Ctrl + Backspace`   | 重置字体大小        |

### 行高调整
| 快捷键                     | 功能                |
|----------------------------|---------------------|
| `Ctrl + Shift + +`         | 增加行高            |
| `Ctrl + Shift + -`         | 减少行高            |
| `Ctrl + Shift + Backspace` | 重置行高            |

### 页面宽度
| 快捷键               | 功能                |
|----------------------|---------------------|
| `Alt + +`            | 增加页面宽度        |
| `Alt + -`            | 减少页面宽度        |
| `Alt + Backspace`    | 重置页面宽度        |

### 视图缩放
| 操作方式               | 功能                |
|-----------------------|---------------------|
| `Ctrl + 鼠标滚轮上`   | 放大文档            |
| `Ctrl + 鼠标滚轮下`   | 缩小文档            |
| `Ctrl + 鼠标中键点击`        | 重置缩放比例        |

### 编辑
| 快捷键       | 功能        |
|--------------|-------------|
| `Ctrl + C`   | 复制文本    |


### 使用到的第三方库
（版本与许可证的权威来源是 [third_party/README.md](third_party/README.md)；本表只做概览）

| 库名称 | 版本 | 许可证 | 简介 | 源码地址 |
|---|---|---|---|---|
| [miniz](https://github.com/richgel999/miniz) | 3.1.0 | MIT | ZIP 压缩 | GitHub |
| [tinyxml2](https://github.com/leethomason/tinyxml2) | 11.0.0 | **zlib** | XML 解析 | GitHub |
| [LunaSVG](https://github.com/sammycage/lunasvg) | 3.4.0 | MIT | SVG 渲染 | GitHub |
| [PlutoVG](https://github.com/sammycage/plutovg) | 1.3.0 | MIT | 2D 路径光栅化（LunaSVG 依赖） | GitHub |
| [litehtml](https://github.com/litehtml/litehtml) | vendored | BSD 3-Clause | HTML/CSS 排版 | GitHub |
| [Gumbo](https://github.com/google/gumbo-parser) | 0.14.1 | Apache 2.0 | HTML5 解析（litehtml 内嵌） | GitHub |
| [BLAKE3](https://github.com/BLAKE3-team/BLAKE3) | 1.8.1 | CC0 1.0（本项目采用）/ Apache 2.0 | 哈希 | GitHub |
| [stb_image](https://github.com/nothings/stb) | 2024-07-29 | Public Domain / MIT | 图像解码 | GitHub |
| [FreeType](https://www.freetype.org/) | 2.13.3 | FTL | 字形光栅化 | 官网 |
| [HarfBuzz](https://github.com/harfbuzz/harfbuzz) | 11.3.3 | Old MIT | 文本整形 | GitHub |
| [fontconfig](https://www.freedesktop.org/wiki/Software/fontconfig/) | 2.15.0 | MIT 式 | 系统字体枚举 | 官网 |
| [Expat](https://github.com/libexpat/libexpat) | 2.7.1 | MIT | XML 解析（fontconfig 依赖） | GitHub |
| [SQLite](https://www.sqlite.org/) | 3.50.4 | Public Domain | 嵌入式数据库 | 官网 |
| [SDL3](https://github.com/libsdl-org/SDL) | 3.2.22 | zlib | 窗口/事件/文件抽象 | GitHub |
| [cmark-gfm](https://github.com/github/cmark-gfm) | 0.29.0.13 | BSD 2-Clause | Markdown 解析 | GitHub |
| [toml++](https://github.com/marzer/tomlplusplus) | 3.4.0 | MIT | 配置解析 | GitHub |
| [Boost.Algorithm](https://www.boost.org/) | 1.88.0 | Boost Software License 1.0 | 字符串工具（头文件） | 官网 |
| [libpng](http://www.libpng.org/) | 1.6.50 | libpng-2.0 | PNG 解码（FreeType 依赖） | 官网 |
| [zlib](https://zlib.net/) | 1.3.1 | zlib | 压缩（FreeType 依赖） | 官网 |
| [bzip2](https://sourceware.org/bzip2/) | 1.0.8 | bzip2-1.0.6 | 压缩（FreeType 依赖） | 官网 |
| [Brotli](https://github.com/google/brotli) | 1.1.0 | MIT | WOFF2 解压（FreeType 依赖） | GitHub |
| [PDFium](https://pdfium.googlesource.com/pdfium/) | 160.0.8165.0 | BSD 3-Clause | PDF 渲染（含 18 份捆绑件声明） | Gerrit |

> 已移除：Skia（2026-12-17 移除，改 SDL/FreeType 软件光栅）、wxWidgets（同日由 SDL3 + 兼容层替换）、
> ICU（当前不经任何依赖进入二进制）。

### 使用到的Windows库
| 库名称              | 许可证       | 简介                  |
|------------------------|---------------|------------------------------|
| Windows SDK            | Proprietary   | Core Windows API             |
| DirectX 11/Direct2D    | Proprietary   | Graphics rendering           |
| GDI+                   | Proprietary   | Legacy graphics              |
| WIC (Windows Imaging)  | Proprietary   | Image codecs                 |
| MSVC Runtime           | Proprietary   | C++ standard library         |


## 其他
- 阅读统计以及设置保存在 文档/Simple EPUB Reader/data/*.db
- 若启用epub自带字体，会把epub字体临时解压在 AppData/Local/Temp/epub_book/


## 许可证
See [LICENSE](LICENSE) for details.

Third-party library licenses are listed in [NOTICE](NOTICE);
per-component versions, obligations and the verbatim license texts live in
[third_party/README.md](third_party/README.md) and `third_party/licenses/`.

*最后更新时间: 2026-11-18*

> 本次更新：新增 CHM 与 CBR 支持，完善 MOBI/AZW3（纯 KF8）支持，性能与结构优化，详见 [优化说明.md](优化说明.md)。
