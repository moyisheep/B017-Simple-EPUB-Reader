# 由 2026-11-30 结构重组从原单文件 CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：源集路径随职责分域更新（见 docs/src-layout-2026-11-30.md）。

if(SIMPLEADER_BUILD_WX)
    # Windows：vcpkg wxwidgets 提供 wxWidgetsConfig.cmake（wx::core/wx::base）；
    # Linux：apt libwxgtk3.2-dev 无 CONFIG → FindwxWidgets 模块（wx-config 探测），
    # 库列表经 SR_WX_LIBS 传入 target_link_libraries。
    if(WIN32)
        find_package(wxWidgets CONFIG QUIET COMPONENTS core base)
        if(NOT wxWidgets_FOUND)
            message(FATAL_ERROR
                "app_wx 是唯一主壳，需要 wxWidgets（Windows: vcpkg wxwidgets / wxMSW；"
                "Linux: apt install libwxgtk3.2-dev）。请安装后重新配置。")
        endif()
        # 标签栏为 wxNotebook（core），未使用 wxAuiNotebook/aui，无需链接 wx::aui。
        set(SR_WX_LIBS wx::core wx::base)
    else()
        find_package(wxWidgets MODULE REQUIRED COMPONENTS core base)
        set(SR_WX_LIBS ${wxWidgets_LIBRARIES})
    endif()

    # -----------------------------------------------------------------------
    # E7/B2 源集分层（03 报告迁移步骤 7 + wx 跨平台方案 §2.3）：三档清晰化——
    #   APP_WX_COMMON_SOURCES  真·可移植（零 windows.h，两平台源集都引用）；
    #   WIN32/Linux 分支        统一走便携宿主 wx_portable_host（B6 起双平台唯一
    #                           宿主；旧壳/tools_win/RenderHost 等簇 B7 物理删除）。
    # B2：commands.cpp 升入 COMMON——命令面经 host_contract.h 中性契约（host::*）
    # 调用，便携宿主在 wx_portable_host 注册 g_host 槽位；依赖符号双平台齐备。
    # 2026-12-01：原杂烩源码按域拆分到 src/ 下 search/stats/i18n/theme/home/util/math。
    # -----------------------------------------------------------------------
    set(APP_WX_COMMON_SOURCES
        src/Core/Theme.cpp
        src/Core/CustomTheme.cpp
        src/Core/SystemAppearance.cpp
        src/App/AppSettings.cpp
        src/App/AppTheme.cpp
        src/App/SettingsWindow.cpp
        src/App/ThemeManager.cpp
        src/Book/StatsCsv.cpp
        src/Book/StatsMarkdown.cpp
        src/Book/ChapterStats.cpp
        src/App/ShortcutHelp.cpp
        src/App/MruStore.cpp
        src/App/Timer.cpp
        src/Core/Lang.cpp
        src/App/Commands.cpp
        src/App/HomepageTemplate.cpp
        src/App/HtmlPanel.cpp
        src/App/HtmlPanelWx.cpp
        src/App/UiScrollBar.cpp
        src/App/UiMenuBar.cpp
        src/App/FootnotePopup.cpp
        src/App/AboutPage.cpp
        src/App/UiCss.cpp
        src/App/UiPages.cpp
        src/Core/FullBookSearch.cpp
        src/Core/SelectionModel.cpp
        src/App/PaletteCatalog.cpp
        src/Core/Breadcrumbs.cpp
        src/Core/LocaleFallback.cpp
        src/Engine/MathLayout.cpp
        src/App/MathElement.cpp
    )

    # B7：旧 Win32 壳 / 旧 D2D/DWrite 后端已物理退役出工作树（源码回溯见本批之前的
    # git 历史）；回滚源集开关一并删除。Windows 与 Linux 统一走中性宿主
    # wx_portable_host，无归档簇编入路径。

    # 双平台中性宿主源集（入口 wx_main_portable.cpp + 宿主七模块：
    # host_state / portable_container / panels / dialogs / find_fullbook /
    # nav_selection / host_contract，共享 host_internal.h）。
    # 渲染经 IRenderTarget/IMetrics 直连 Skia 后端，不经过旧 D2D/DWrite/GDI 上屏通道。
    # 2026-12-01 七模块渐进拆分（docs/audit-parts/02-core-render-structure.md §4.1）：
    # 原 wx_portable_host.cpp 按边界拆为 host_state / portable_container / panels /
    # dialogs / find_fullbook / nav_selection / host_contract 七个 TU，共享内部头
    # host_internal.h；行为等价（机械搬迁，见 docs/host-split-p1-2026-11-30.md）。
    set(APP_WX_PORTABLE_SOURCES
        src/App/WxMainPortable.cpp
        src/App/HostState.cpp
        src/App/PortableContainer.cpp
        src/App/Panels.cpp
        src/App/Dialogs.cpp
        src/App/FindFullBook.cpp
        src/App/NavSelection.cpp
        src/App/HostContract.cpp
        src/App/HostContract_Reading.cpp
        src/App/JobQueue.cpp
        src/App/UiStateStore.cpp
        src/App/BookCache.cpp
        src/App/ChapterTextCache.cpp
        src/App/OpenController.cpp
        src/App/PrelayoutController.cpp
        src/App/TocModel.cpp
        src/App/TocListView.cpp
        src/App/TocPanel.cpp
        src/App/TabsController.cpp
        src/App/TestHooks.cpp
        src/App/HostImageUtil.cpp
        ${APP_WX_COMMON_SOURCES}
        src/Core/ToolsText.cpp
        src/Render/HeadlessRenderer.cpp
    )
    # SoftwareBackend 退役后渲染源集固定为 Skia（Windows/Linux 同源，无回退分支）。
    set(APP_WX_PORTABLE_RENDER
        src/Render/SkiaBackend.cpp
        src/Render/SkiaMetrics.cpp
        src/Render/ReadingLayout.cpp
        src/Engine/MathRasterSkia.cpp
    )

    if(WIN32)
        # ---- 中性宿主（wx_portable_host），旧壳/旧后端退役出源集 ----
        set(APP_WX_SOURCES
            ${APP_WX_PORTABLE_SOURCES}
            ${APP_WX_PORTABLE_RENDER}
        )

        add_executable(app_wx WIN32 ${APP_WX_SOURCES})

        source_group("ui" FILES
            src/App/WxMainPortable.cpp
            src/App/HostState.cpp
            src/App/PortableContainer.cpp
            src/App/Panels.cpp
            src/App/Dialogs.cpp
            src/App/FindFullBook.cpp
            src/App/NavSelection.cpp
            src/App/HostContract.cpp
            src/App/HostContract_Reading.cpp
            src/App/JobQueue.cpp
            src/App/UiStateStore.cpp
            src/App/BookCache.cpp
        src/App/ChapterTextCache.cpp
            src/App/OpenController.cpp
            src/App/PrelayoutController.cpp
            src/App/TocPanel.cpp
            src/App/TabsController.cpp
            src/App/TestHooks.cpp
            src/App/HostImageUtil.cpp
            src/App/HostInternal.h
            src/App/JobQueue.h
            src/App/UiStateStore.h
            src/App/BookCache.h
            src/App/HostImageUtil.h
            src/App/WxPortableHost.h)
        source_group("render" FILES ${APP_WX_PORTABLE_RENDER})

        target_include_directories(app_wx
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src/App
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
                ${CMAKE_CURRENT_SOURCE_DIR}/src/App
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
                ${CMAKE_CURRENT_SOURCE_DIR}/src/App
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
                ${SR_TOMLPP_INCLUDE_DIR}
                ${STB_INCLUDE_DIR}
        )
        target_compile_features(app_wx PRIVATE cxx_std_17)

        target_compile_definitions(app_wx PRIVATE SR_RENDER_BACKEND_SKIA=1)

        target_link_libraries(app_wx
            PRIVATE
                core
                recorder
                ${SR_WX_LIBS}
                unofficial::skia::skia
        )

        # DPI 感知（构建层，源码零平台特定调用）：以含 PerMonitorV2 的应用清单
        # 替代 VS 链接器默认生成清单（默认清单无 dpiAware 条目 → 进程 DPI 未感知，
        # DWM 对客户区位图整体拉伸，菜单/状态栏/文档文字发虚，仅 DWM 原生标题栏清晰）。
        # 清单同时保留 Common-Controls v6 依赖、asInvoker 与 supportedOS 声明，
        # 内容见 assets/res/app.manifest；Linux 分支不参与。
        target_link_options(app_wx PRIVATE
            "/MANIFEST:EMBED"
            "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/assets/res/app.manifest"
        )

        # 运行时部署（lang/res/pdfium/app.ico + 按真实 PE 导入闭包拷贝第三方 DLL）。
        # 2026-11-30 精简：旧逻辑 glob 整个 vcpkg bin/*.dll（约 114 个，含 SDL/sfml/
        # raylib/sciter/WebView2 等无关库），改为 cmake/deploy_runtime_dlls.cmake 递归
        # 解析 app_wx.exe 的导入表闭包，只拷贝实际依赖；pdfium.dll 由源码运行期
        # LoadLibraryExW 加载（不在 PE 导入表），显式保留。全部 EXE 的并集闭包由
        # cmake/deploy.cmake 的 sr_deploy_runtime(ALL) 目标在测试链接后统一处理。
        if(NOT VCPKG_INSTALLED_DIR AND CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg.cmake")
            # 兜底：vcpkg.cmake = <vcpkg>/scripts/buildsystems/vcpkg.cmake
            get_filename_component(_sr_vcpkg_root "${CMAKE_TOOLCHAIN_FILE}" DIRECTORY)
            get_filename_component(_sr_vcpkg_root "${_sr_vcpkg_root}/../.." ABSOLUTE)
            set(VCPKG_INSTALLED_DIR "${_sr_vcpkg_root}/installed")
        endif()
        # vcpkg bin 搜索目录由 deploy_runtime_dlls.cmake 依据 VCPKG_INSTALLED_DIR +
        # VCPKG_TARGET_TRIPLET 内部推导（主 triplet 优先、x64-windows 兜底），无需在此传列表。
        # dumpbin 目录（脚本模式下 file(GET_RUNTIME_DEPENDENCIES) 解析 PE 导入可能需要）。
        get_filename_component(SR_VC_BIN_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
        set(SR_DEPLOY_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/deploy_runtime_dlls.cmake")
        add_custom_command(TARGET app_wx POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/assets/lang
                    $<TARGET_FILE_DIR:app_wx>/lang
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/assets/res
                    $<TARGET_FILE_DIR:app_wx>/res
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/assets/ui
                    $<TARGET_FILE_DIR:app_wx>/ui
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/data/fonts
                    $<TARGET_FILE_DIR:app_wx>/fonts
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll
                    $<TARGET_FILE_DIR:app_wx>
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_CURRENT_SOURCE_DIR}/assets/res/app.ico
                    $<TARGET_FILE_DIR:app_wx>
            COMMAND ${CMAKE_COMMAND}
                    -DOUT_DIR=$<TARGET_FILE_DIR:app_wx>
                    -DVCPKG_INSTALLED_DIR=${VCPKG_INSTALLED_DIR}
                    -DVCPKG_TARGET_TRIPLET=${VCPKG_TARGET_TRIPLET}
                    -DPDFIUM_DLL=${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll
                    -DDUMPBIN_DIR=${SR_VC_BIN_DIR}
                    -DCONFIG=$<CONFIG>
                    -P "${SR_DEPLOY_SCRIPT}"
            COMMENT "Deploy lang/res/pdfium/app.ico + runtime dependency closure (app_wx)"
        )
    else()
        # Linux / macOS：与 Windows 同源中性宿主（wx_portable_host）+ 光栅后端，
        # 无 HWND / D2D / GDI+。B6 起双平台共用 APP_WX_PORTABLE_SOURCES 源集。
        # B2：commands.cpp 随 COMMON 源集双份共享（经 HostContract 中性契约）。
        # SoftwareBackend 退役后 Linux 与 Windows 统一走 SkiaBackend+SkiaMetrics。
        set(APP_WX_SOURCES
            ${APP_WX_PORTABLE_SOURCES}
            ${APP_WX_PORTABLE_RENDER}
        )

        add_executable(app_wx ${APP_WX_SOURCES})

        target_include_directories(app_wx
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src/App
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
                ${CMAKE_CURRENT_SOURCE_DIR}/src/App
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
                ${CMAKE_CURRENT_SOURCE_DIR}/src/App
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/src
                ${SR_TOMLPP_INCLUDE_DIR}
                ${STB_INCLUDE_DIR}
        )
        target_compile_features(app_wx PRIVATE cxx_std_17)

        target_compile_definitions(app_wx PRIVATE SR_RENDER_BACKEND_SKIA=1)
        target_link_libraries(app_wx PRIVATE unofficial::skia::skia)

        target_link_libraries(app_wx
            PRIVATE
                core
                ${SR_RECORDER_TARGET}
                platform
                ${SR_WX_LIBS}
                ${CMAKE_DL_LIBS}
        )
        # FindwxWidgets（模块模式）不提供 wx:: 目标：手动接入 include/宏/旗标
        target_include_directories(app_wx PRIVATE ${wxWidgets_INCLUDE_DIRS})
        target_compile_definitions(app_wx PRIVATE ${wxWidgets_DEFINITIONS})
        target_compile_options(app_wx PRIVATE ${wxWidgets_CXX_FLAGS})

        add_custom_command(TARGET app_wx POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/assets/lang
                    $<TARGET_FILE_DIR:app_wx>/lang
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/assets/res
                    $<TARGET_FILE_DIR:app_wx>/res
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/assets/ui
                    $<TARGET_FILE_DIR:app_wx>/ui
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/data/fonts
                    $<TARGET_FILE_DIR:app_wx>/fonts
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_CURRENT_SOURCE_DIR}/assets/res/app.ico
                    $<TARGET_FILE_DIR:app_wx>
            COMMENT "Deploy lang packs + res + app.ico (app_wx portable)"
        )
    endif()

    if(SIMPLEADER_JS_ENABLED)
        target_link_libraries(app_wx PRIVATE sr_js)
        target_compile_definitions(app_wx PRIVATE SIMPLEADER_HAS_JS=1)
    endif()
endif()
