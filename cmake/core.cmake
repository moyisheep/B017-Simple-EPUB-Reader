# 由 2026-11-30 结构重组从原单文件 CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：目录/文件统一 snake_case 与职责分域（见 docs/src-layout-2026-11-30.md）。

# ---------------------------------------------------------------------------
# core 静态库 = src/Book/*.cpp（纯数据/容器/持久化层；ScrollMetrics 在 appcore、SvgCache 在 render/tests）
# litehtml/gumbo 已拆至 htmlcore（第三方代码极少改，独立编译加速增量构建）
# ---------------------------------------------------------------------------
set(CORE_BOOK_SOURCES
    src/Book/RarUnpack.cpp
    src/Engine/stb_image_impl.cpp
    src/Engine/FontDecode.cpp
    src/Engine/FootnoteNotes.cpp
    src/Book/DjvuIw44.cpp
    src/Core/Breadcrumbs.cpp
)

# Book 全量源集（batch14 起两平台通用：text_util.h 收敛 platform 层，调用点
# 经 os_path/fopen_utf8 边界，PDFBook 的 pdfium 加载按 _WIN32 分支 dlopen；
# M-4 时代的 WIN32 门已移除——此前失败清单见 docs/reports/batch13-linux-build.md §4）
list(APPEND CORE_BOOK_SOURCES
    src/Book/BookFactory.cpp
    src/Book/CbzBook.cpp
    src/Book/CbrBook.cpp
    src/Book/PDFLexer.cpp
    src/Book/PDFFilter.cpp
    src/Book/PDFXref.cpp
    src/Book/PDFObjectStream.cpp
    src/Book/PDFResolver.cpp
    src/Book/PDFPages.cpp
    src/Book/PDFOutline.cpp
    src/Book/PDFMetadata.cpp
    src/Book/PDFDocument.cpp
    src/Book/PDFCMap.cpp
    src/Book/PDFFont.cpp
    src/Book/PDFContentLexer.cpp
    src/Book/PDFContent.cpp
    src/Book/PDFText.cpp
    src/Book/PDFRaster.cpp
    src/Book/PDFFontFile.cpp
    src/Book/PDFImage.cpp
    src/Book/PDFCrypt.cpp
    src/Book/PDFSecurityHandler.cpp
    src/Book/CHMBook.cpp
    src/Book/CssCompat.cpp
    src/Book/DjvuBook.cpp
    src/Book/DjvuCodec.cpp
    src/Book/EPUBBook.cpp
    src/Book/HtmlBook.cpp
    src/Book/MarkdownBook.cpp
    src/Book/MobiBook.cpp
    src/Book/MobiImage.cpp
    src/Book/RubyMarkup.cpp
    src/Book/TxtBook.cpp
    src/Book/WordCount.cpp
    src/Book/BookPosition.cpp
    src/Book/PlainText.cpp
)

# PDF 后端临时开关（M4）：默认仍走 pdfium 动态加载；-DSR_PDF_BACKEND=pdfdoc 切换到自研库。
set(SR_PDF_BACKEND "pdfium" CACHE STRING "PDF backend: pdfium | pdfdoc")
if(SR_PDF_BACKEND STREQUAL "pdfdoc")
    list(APPEND CORE_BOOK_SOURCES src/Book/PdfBookDoc.cpp)
else()
    list(APPEND CORE_BOOK_SOURCES src/Book/PdfBook.cpp)
endif()

add_library(core STATIC
    ${CORE_BOOK_SOURCES}
)
if(SR_PDF_BACKEND STREQUAL "pdfdoc")
    target_compile_definitions(core PUBLIC SR_PDF_BACKEND_DOC=1)
endif()
# 崩溃行号（SIMP-68 前置）：Release 也带 PDB。
if(MSVC)
    target_compile_options(core PRIVATE $<$<CONFIG:Release>:/Zi>)
endif()

source_group("book" FILES ${CORE_BOOK_SOURCES})

# 包含目录：Book 头文件（PUBLIC，供 app_wx/tests 使用）
# litehtml 头文件经 htmlcore PUBLIC 传递，core 无需重复声明
target_include_directories(core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    PRIVATE
        ${STB_INCLUDE_DIR}
)

# src/Book 源码用到的第三方库统一挂在 core 上（PUBLIC），app_wx 经传递自动获得。
# htmlcore：litehtml HTML 渲染引擎（Book 格式解析器依赖，经此 PUBLIC 传递头文件）
# platform（batch14）：src/Book/TextUtil.h 经 plat:: 做 UTF/代码页转换与文件路径边界，
# core 的所有消费方（app_wx/tests）经此传递获得 platform 库与 platform.h 头路径。
# PUBLIC 仅保留头文件级依赖（EPUBBook.h 公开包含 miniz/tinyxml2/blake3）；
# FreeType/cmark 仅实现文件使用，保持 PRIVATE 收缩头文件与链接面。
target_link_libraries(core
    PUBLIC
        htmlcore
        platform
        miniz::miniz
        tinyxml2::tinyxml2
        BLAKE3::blake3
        ${SR_SQLITE_TARGET}
    PRIVATE
        # FontDecode（woff/woff2 → sfnt）直接调 FreeType sfnt 表接口。
        Freetype::Freetype
        libcmark-gfm
        libcmark-gfm-extensions
)

# vcxproj 语言标准：Book=stdcpp20，ReadingRecorder=stdcpp17。
# 合并进单个 core 后统一用 C++17（htmlcore 已独立，core 不再需要 C++20）
target_compile_features(core PUBLIC cxx_std_17)
set_target_properties(core PROPERTIES C_STANDARD 11)

# ---------------------------------------------------------------------------
# recorder 静态库 = ReadingRecorder.vcxproj（C++17，依赖 sqlite3）
# batch15：reading_recorder.cpp 的 windows.h 浅依赖已去除（sqlite3_open16 改
# u16string、REC_DEBUG 改 std::getenv，见批13 失败清单闭环），目标两平台全量编译。
# 2026-12-01：StatsModel 随统计域归入 src/Stats（源集路径更新，目标名不变）。
# ---------------------------------------------------------------------------
add_library(recorder STATIC
    src/Book/ReadingRecorder.cpp
    src/Book/StatsModel.cpp
    src/Book/StatsModelRows.cpp
    src/Book/DbSignature.cpp
    src/Book/ReadingStats.cpp
)
target_include_directories(recorder
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_link_libraries(recorder
    PUBLIC
        ${SR_SQLITE_TARGET}
        core          # 迁移留痕用 obs::crumb（src/Core/Breadcrumbs.cpp 归 core 库）
)
target_compile_definitions(recorder PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_features(recorder PUBLIC cxx_std_17)
set(SR_RECORDER_TARGET recorder)

# ---------------------------------------------------------------------------
# platform 适配层（E7 跨平台，见 docs/cross-platform-plan.md 步骤 1）
# UTF 转换为纯标准实现；win32/linux 后端按平台各留一份（各自整文件被条件编译隔离）
# ---------------------------------------------------------------------------
# 平台后端按目标平台择一编译：platform_win32.cpp 内含 #error 硬拒绝非 Windows，
# 不能再无条件加入。两侧均整文件条件编译隔离，UTF 转换共用纯标准实现。
set(PLATFORM_SOURCES src/Platform/Utf.cpp
                     src/Platform/FontEnum.cpp
                     src/Platform/UiFont.cpp
                     src/Platform/MemoryBudget.cpp)
if(WIN32)
    list(APPEND PLATFORM_SOURCES src/Platform/PlatformWin32.cpp
                                 src/Platform/DynamicLibWin32.cpp
                                 src/Platform/CrashHandlerWin32.cpp)
else()
    list(APPEND PLATFORM_SOURCES src/Platform/PlatformLinux.cpp
                                 src/Platform/DynamicLibPosix.cpp
                                 src/Platform/CrashHandlerLinux.cpp)
endif()

add_library(platform STATIC ${PLATFORM_SOURCES})
target_include_directories(platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform)
target_compile_features(platform PUBLIC cxx_std_17)
# 崩溃 meta 静态字段编译期注入（版本/哈希/构建类型；构建时间取 __DATE__/__TIME__）。
target_compile_definitions(platform PUBLIC
    SR_APP_VERSION="${PROJECT_VERSION}"
    SR_GIT_HASH="${SR_GIT_HASH}"
    SR_BUILD_TYPE="$<CONFIG>")
# batch14：platform 自身实现用到 winmm（timeSetEvent/TimeKillEvent，精确定时器），
# 声明在 platform 接口上——任何拉入 platform_win32.obj 的消费方（含经 core 传递的
# test_headless_render/test_formats_and_render）自动获得 winmm，不再依赖各 exe 手动补链。
if(WIN32)
    target_link_libraries(platform PUBLIC winmm dbghelp)
endif()
# 字体族枚举（FontEnum.cpp）走 SDL_EnumerateDirectory + FreeType。
find_package(SDL3 CONFIG QUIET)
if(TARGET SDL3::SDL3)
    target_link_libraries(platform PUBLIC SDL3::SDL3)
endif()
if(TARGET Freetype::Freetype)
    target_link_libraries(platform PRIVATE Freetype::Freetype)
endif()
