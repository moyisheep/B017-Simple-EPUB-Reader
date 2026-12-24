# appcore 静态库 —— 不依赖 wx / HostInternal.h 的应用层模块。
# 改 HostContract/Panels 等宿主代码时不重编这些文件。

set(APPCORE_SOURCES
    # src/Core/ —— 搜索/主题/i18n/选区/面包屑
    src/Core/Theme.cpp
    src/Core/CustomTheme.cpp
    src/Core/SystemAppearance.cpp
    src/Core/Lang.cpp
    src/Core/FullBookSearch.cpp
    src/Core/SelectionModel.cpp
    src/Core/LocaleFallback.cpp
    src/Core/ToolsText.cpp
    # src/App/ —— 设置/缓存/模板/命令/工具（无 wx/Host 依赖）
    src/App/AppSettings.cpp
    src/App/AppTheme.cpp
    src/App/ThemeManager.cpp
    src/App/AboutPage.cpp
    src/App/HomepageTemplate.cpp
    src/App/HtmlPanel.cpp
    src/App/MathElement.cpp
    src/App/UiCss.cpp
    src/App/WidgetState.cpp
    src/App/UiPages.cpp
    src/App/ShortcutHelp.cpp
    src/App/Commands.cpp
    src/App/KeyMap.cpp
    src/App/PaletteCatalog.cpp
    src/App/HostImageUtil.cpp
    src/App/JobQueue.cpp
    src/App/UiStateStore.cpp
    src/App/MruStore.cpp
    src/App/Timer.cpp
    src/App/ChapterTextCache.cpp
    src/App/TocModel.cpp
    src/App/GotoBar.cpp
    src/App/GotoCommands.cpp
    src/App/GotoResolver.cpp
    src/App/TocListView.cpp
    src/App/TocHoverTip.cpp
    src/App/ScrollMetrics.cpp
    src/App/FlowPlan.cpp
)

add_library(appcore STATIC ${APPCORE_SOURCES})
# 崩溃行号（SIMP-68 前置）：Release 也带 PDB，app_wx 的 /DEBUG 才能把栈翻成 文件:行。
if(MSVC)
    target_compile_options(appcore PRIVATE $<$<CONFIG:Release>:/Zi>)
endif()

# wx 兼容层（SDL3+Skia 实现）：<wx/...> 命中 src/Platform/SdlCompat/wx 头
target_include_directories(appcore
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/SdlCompat
)

target_include_directories(appcore
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/App
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
        ${SR_TOMLPP_INCLUDE_DIR}
        ${STB_INCLUDE_DIR}
)

target_link_libraries(appcore
    PUBLIC
        core
        platform
    PRIVATE
        render
        lunasvg::lunasvg
)

target_compile_features(appcore PUBLIC cxx_std_17)

# Unity Build：29 文件合并为 ~4 批编译，全量构建提速 30%（增量构建不受影响）
set_target_properties(appcore PROPERTIES
    UNITY_BUILD ON
    UNITY_BUILD_BATCH_SIZE 8
)

if(MSVC)
    target_compile_options(appcore PRIVATE /wd4251 /wd4201 /wd4244 /wd4267)
endif()
