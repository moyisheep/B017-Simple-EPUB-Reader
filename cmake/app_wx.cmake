# 由 2026-11-30 结构重组从原单文件 CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：源集路径随职责分域更新（见 docs/src-layout-2026-11-30.md）。

if(SIMPLEADER_BUILD_WX)
    # 2026-12-17：SDL3 替换 wxWidgets。兼容层（src/Platform/SdlCompat）通过
    # wx/*.h 兼容头与 SDL3+Skia 实现承接 App 层既有 wx API；vcpkg 提供
    # SDL3Config.cmake（SDL3::SDL3 别名指向 SDL3-shared）。
    find_package(SDL3 CONFIG REQUIRED)
    set(SR_WX_LIBS SDL3::SDL3)
    set(SR_WX_LIBS SDL3::SDL3)

    # -----------------------------------------------------------------------
    # widgets：SDL3 原生控件层（跨平台，零 wx 符号）。窗口/事件/定时器/剪贴板走
    # SDL3，光栅与文本走自绘软件画布 + FreeType。层级：platform -> render -> widgets -> app。
    # 迁移期间与 sdl_compat 并存，迁完删 sdl_compat。
    # -----------------------------------------------------------------------
    set(SR_UI_SOURCES
        src/Widgets/Loop.cpp
        src/Widgets/Text.cpp
        src/Widgets/Window.cpp
        src/Widgets/WindowCapture.cpp
        src/Widgets/WindowProbe.cpp
        src/Widgets/WindowScale.cpp
        src/Widgets/SoftCanvas.cpp
        src/Widgets/TextInput.cpp
        src/Widgets/Menu.cpp
    )
    add_library(widgets STATIC ${SR_UI_SOURCES})
    target_include_directories(widgets
        PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/src/Widgets
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/App
            ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
            ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
            ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
            ${SR_TOMLPP_INCLUDE_DIR}
            ${STB_INCLUDE_DIR}
    )
    target_compile_definitions(widgets PRIVATE SR_RENDER_BACKEND_SDL=1)
    target_compile_features(widgets PUBLIC cxx_std_17)
    target_link_libraries(widgets
        PRIVATE platform render
        PUBLIC  ${SR_WX_LIBS}
    )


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
        src/App/SettingsWindow.cpp
        src/App/StatsWindow.cpp
        src/App/StatsPageData.cpp
        src/App/StatsWords.cpp
        src/App/StatNumberFormat.cpp
        src/App/Draw.cpp
        src/App/TabStripView.cpp
        src/App/FontPicker.cpp
        src/App/HtmlPanelWx.cpp
        src/Book/StatsCsv.cpp
        src/Book/StatsMarkdown.cpp
        src/Book/ChapterStats.cpp
        src/App/FootnotePopup.cpp
        src/App/ImageViewer.cpp
        src/App/ScrollBar.cpp
        src/App/ScrollBarPaint.cpp
        src/App/ScrollMarks.cpp
        src/App/MenuBar.cpp
        src/App/Splitter.cpp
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
        src/App/HoverTooltip.cpp
        src/App/HostContract.cpp
        src/App/SelectionAutoScroll.cpp
        src/App/FindBar.cpp
        src/App/Cursor.cpp
        src/App/WindowTitle.cpp
        src/App/HostContract_Reading.cpp
        src/App/HostNav.cpp
        src/App/HostPaint.cpp
        src/App/HostMetrics.cpp
        src/App/HostScroll.cpp
        src/App/ReadingView.cpp   # SIMP-22：阅读视图接缝（flow/paged/fxl 分派实现）
        src/App/HostSettings.cpp
        src/App/BookCache.cpp
        src/App/OpenController.cpp
        src/App/PrelayoutController.cpp
        src/App/TocPanel.cpp
        src/App/HomePanel.cpp
        src/App/NoticePage.cpp
        src/App/TabsController.cpp
        src/App/TestHooks.cpp
        src/App/TestHooksPart1.cpp
        src/App/TestHooksPart2.cpp
        src/App/TestHooksPart3.cpp
        src/App/TestHooksPart4.cpp
        src/App/ErrorReport.cpp   # 错误报告格式化（错误页 / 剪贴板共用）
        ${APP_WX_COMMON_SOURCES}
    )

    if(WIN32)
        # ---- 中性宿主（wx_portable_host），旧壳/旧后端退役出源集 ----
        set(APP_WX_SOURCES
            ${APP_WX_PORTABLE_SOURCES}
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
            src/App/HoverTooltip.cpp
            src/App/HostContract.cpp
            src/App/SelectionAutoScroll.cpp
        src/App/FindBar.cpp
        src/App/Cursor.cpp
        src/App/WindowTitle.cpp
            src/App/HostContract_Reading.cpp
            src/App/HostNav.cpp
            src/App/HostPaint.cpp
            src/App/JobQueue.cpp
            src/App/StateStore.cpp
            src/App/BookCache.cpp
        src/App/ChapterTextCache.cpp
            src/App/OpenController.cpp
            src/App/PrelayoutController.cpp
            src/App/TocPanel.cpp
            src/App/HomePanel.cpp
            src/App/NoticePage.cpp
            src/App/TabsController.cpp
            src/App/TestHooks.cpp
            src/App/HostImageUtil.cpp
            src/App/HostInternal.h
            src/App/JobQueue.h
            src/App/StateStore.h
            src/App/BookCache.h
            src/App/HostImageUtil.h
            src/App/WxPortableHost.h)

        # include 目录：src/App,Core,Book,Engine,Render,Platform 已通过
        # core/appcore/render/platform 的 PUBLIC 接口传递，无需重复声明。
        # 仅保留第三方私有头（stb/tomlpp 在上游是 PRIVATE）。
        target_include_directories(app_wx
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Widgets
                ${SR_TOMLPP_INCLUDE_DIR}
                ${STB_INCLUDE_DIR}
        )
        target_compile_features(app_wx PRIVATE cxx_std_17)

        # 预编译头 PCH：内容见 src/Pch/AppPch.h 的注释（wx 兼容层 + STL +
        # App 层高频第三方）。App 自有头不进 PCH（按天改，留在 TU 里让 PCH 更稳）。
        target_precompile_headers(app_wx PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src/Pch/AppPch.h"
        )

        target_compile_definitions(app_wx PRIVATE SR_RENDER_BACKEND_SDL=1)
        if(SIMPLEADER_ENABLE_TEST_HOOKS)
            target_compile_definitions(app_wx PRIVATE SR_ENABLE_TEST_HOOKS=1)
            # SIMP-31：诊断命令通道只在打开测试钩子的构建里编译。生产构建既不编译
            # 这两个 TU、也不链接它们的字符串——管道名与命令名在二进制里搜不到。
            target_sources(app_wx PRIVATE
                src/Platform/DiagChannel.cpp
                src/App/DiagCommands.cpp)
        endif()

        target_link_libraries(app_wx
            PRIVATE
                core
                recorder
                render
                appcore
                widgets
                ${SR_WX_LIBS}
                lunasvg::lunasvg
                Freetype::Freetype
                harfbuzz::harfbuzz
                Fontconfig::Fontconfig
                shell32
                dwmapi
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
        # 崩溃行号（SIMP-68 前置）：Release 也出 PDB 并用完整调试链接（FASTLINK 不给行号）。
        if(MSVC)
            target_compile_options(app_wx PRIVATE $<$<CONFIG:Release>:/Zi>)
            target_link_options(app_wx PRIVATE $<$<CONFIG:Release>:/DEBUG>)
        endif()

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
        # MSVC 运行库随包（便携包契约：不赌目标机装了 VC++ 运行库）。
        # 由编译器路径退到 <VS>/VC，再取 Redist/MSVC/<ver>/x64/Microsoft.VC142.CRT。
        string(REGEX REPLACE "/Tools/MSVC/.*$" "" SR_VS_VC_DIR "${CMAKE_CXX_COMPILER}")
        file(GLOB SR_MSVC_CRT_CANDIDATES "${SR_VS_VC_DIR}/Redist/MSVC/*/x64/Microsoft.VC142.CRT")
        list(SORT SR_MSVC_CRT_CANDIDATES)
        list(LENGTH SR_MSVC_CRT_CANDIDATES _sr_crt_n)
        if(_sr_crt_n GREATER 0)
            math(EXPR _sr_crt_last "${_sr_crt_n}-1")
            list(GET SR_MSVC_CRT_CANDIDATES ${_sr_crt_last} SR_MSVC_CRT_DIR)
            message(STATUS "SR_MSVC_CRT_DIR ${SR_MSVC_CRT_DIR}")
        else()
            set(SR_MSVC_CRT_DIR "")
            message(WARNING "未找到 MSVC 运行库目录（Redist/MSVC/*/x64/Microsoft.VC142.CRT）；"
                            "便携包将缺少 vcruntime140/msvcp140，打包脚本会因此失败")
        endif()
        set(SR_DEPLOY_LICENSES_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/deploy_licenses.cmake")
        # pdfium.dll 是运行期 LoadLibrary 依赖（不在 PE 导入表），必须显式拷；
        # 是否启用由 cmake/pdfium.cmake 在配置期决定，禁用时这段命令整体不拼进来。
        set(_sr_pdf_copy_cmd "")
        if(SR_PDF_ENABLED AND SR_PDFIUM_DLL)
            set(_sr_pdf_copy_cmd COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${SR_PDFIUM_DLL}" $<TARGET_FILE_DIR:app_wx>)
        endif()
        # 部署段改成「带 stamp 的输出规则」：资产/脚本/EXE 都不比 stamp 新时整段跳过。
        # 原因：原 POST_BUILD 无条件每次跑 copy_directory(4 个目录)+DLL 闭包(含全局锁)+许可拷贝，
        # 是本机每次编都要付的约 13 s 固定成本（详见 artifacts reports/SIMP-39.md）。
        # 触发面：assets/lang|res|ui、data/fonts、app.ico、pdfium.dll、两个部署脚本、app_wx.exe。
        file(GLOB_RECURSE SR_DEPLOY_ASSETS
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/lang/*"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/res/*"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/ui/*"
            "${CMAKE_CURRENT_SOURCE_DIR}/data/fonts/*")
        set(SR_DEPLOY_DEPS ${SR_DEPLOY_ASSETS}
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/res/app.ico"
            "${SR_DEPLOY_SCRIPT}" "${SR_DEPLOY_LICENSES_SCRIPT}"
            $<TARGET_FILE:app_wx>)
        if(SR_PDF_ENABLED AND SR_PDFIUM_DLL)
            list(APPEND SR_DEPLOY_DEPS "${SR_PDFIUM_DLL}")
        endif()
        set(SR_DEPLOY_STAMP "${CMAKE_CURRENT_BINARY_DIR}/deploy-$<CONFIG>.stamp")
        add_custom_command(
            OUTPUT "${SR_DEPLOY_STAMP}"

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
            ${_sr_pdf_copy_cmd}
            COMMAND ${CMAKE_COMMAND}
                    -DOUT_DIR=$<TARGET_FILE_DIR:app_wx>
                    -DVCPKG_INSTALLED_DIR=${VCPKG_INSTALLED_DIR}
                    -DVCPKG_TARGET_TRIPLET=${VCPKG_TARGET_TRIPLET}
                    -DPDFIUM_DLL=${SR_PDFIUM_DLL}
                    -DMSVC_CRT_DIR=${SR_MSVC_CRT_DIR}
                    -DDUMPBIN_DIR=${SR_VC_BIN_DIR}
                    -DCONFIG=$<CONFIG>
                    -P "${SR_DEPLOY_SCRIPT}"
            COMMAND ${CMAKE_COMMAND}
                    -DOUT_DIR=$<TARGET_FILE_DIR:app_wx>
                    -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                    -P "${SR_DEPLOY_LICENSES_SCRIPT}"
            
        
            COMMAND ${CMAKE_COMMAND} -E touch "${SR_DEPLOY_STAMP}"
            DEPENDS ${SR_DEPLOY_DEPS}
            COMMENT "Deploy lang/res/pdfium/app.ico + runtime DLL closure + MSVC CRT + licenses (app_wx)"
            VERBATIM)
        add_custom_target(app_wx_deploy ALL DEPENDS "${SR_DEPLOY_STAMP}")
        add_dependencies(app_wx_deploy app_wx)

    else()
        # Linux / macOS：与 Windows 同源中性宿主（wx_portable_host）+ 光栅后端，
        # 无 HWND / D2D / GDI+。B6 起双平台共用 APP_WX_PORTABLE_SOURCES 源集。
        # B2：commands.cpp 随 COMMON 源集双份共享（经 HostContract 中性契约）。
        # Skia 移除后 Linux 与 Windows 统一走 SDL/FreeType 软件光栅后端。
        set(APP_WX_SOURCES
            ${APP_WX_PORTABLE_SOURCES}
        )

        add_executable(app_wx ${APP_WX_SOURCES})

        # Linux：同 Windows，src/ 目录已通过传递依赖获得，仅保留第三方私有头。
        # gumbo/src 在 Linux 下需要（gumbo 头被部分 Book 源码直接引用）。
        target_include_directories(app_wx
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Widgets
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/src
                ${SR_TOMLPP_INCLUDE_DIR}
                ${STB_INCLUDE_DIR}
        )
        target_compile_features(app_wx PRIVATE cxx_std_17)

        # 预编译头 PCH：内容见 src/Pch/AppPch.h 的注释（wx 兼容层 + STL +
        # App 层高频第三方）。App 自有头不进 PCH（按天改，留在 TU 里让 PCH 更稳）。
        target_precompile_headers(app_wx PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src/Pch/AppPch.h"
        )

        target_compile_definitions(app_wx PRIVATE SR_RENDER_BACKEND_SDL=1)
        if(SIMPLEADER_ENABLE_TEST_HOOKS)
            target_compile_definitions(app_wx PRIVATE SR_ENABLE_TEST_HOOKS=1)
            # SIMP-31：诊断命令通道只在打开测试钩子的构建里编译。生产构建既不编译
            # 这两个 TU、也不链接它们的字符串——管道名与命令名在二进制里搜不到。
            target_sources(app_wx PRIVATE
                src/Platform/DiagChannel.cpp
                src/App/DiagCommands.cpp)
        endif()
        target_link_libraries(app_wx PRIVATE lunasvg::lunasvg widgets)

        target_link_libraries(app_wx
            PRIVATE
                core
                ${SR_RECORDER_TARGET}
                render
                appcore
                platform
                ${SR_WX_LIBS}
                ${CMAKE_DL_LIBS}
        )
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

endif()
