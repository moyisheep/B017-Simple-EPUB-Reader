# 由 2026-11-30 结构重组从原单文件 CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：源集路径随职责分域更新（见 docs/src-layout-2026-11-30.md）。

# tests_host.cmake —— 宿主 / UI 模型 / 设置 / 记录 / 平台域测试（由 tests.cmake include）
# 后续并行任务只改本文件即可，避免与其他分域文件冲突。

add_executable(test_utf tests/unit/test_utf.cpp)
target_link_libraries(test_utf PRIVATE platform)
add_test(NAME utf COMMAND test_utf)

# batch23：设置持久化 TOML 引擎回归（全 section 写→读 roundtrip + INI→TOML 迁移）
# app_settings.cpp 直接编进测试目标；SR_SETTINGS_DIR 环境变量隔离测试配置目录。
# B7：plat 适配层（config_dir/fopen_utf8/read_legacy_ini 等）随 platform 链入。
add_executable(test_settings_toml
    tests/unit/test_settings_toml.cpp
    src/App/AppSettings.cpp
    src/App/UiStateStore.cpp
    src/Book/StatsCsv.cpp
    src/Render/ReadingState.cpp   # AppSettings::reading_values() 依赖（纯标准库）
)
target_include_directories(test_settings_toml PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
    ${SR_TOMLPP_INCLUDE_DIR}
)
target_link_libraries(test_settings_toml PRIVATE core platform ${SR_SQLITE_TARGET})
target_compile_features(test_settings_toml PRIVATE cxx_std_17)
add_test(NAME settings_toml COMMAND test_settings_toml)

# 阶段D：主题变更通知中心回归（订阅/退订/重入/重置语义，纯内存）。
add_executable(test_theme_manager
    tests/unit/test_theme_manager.cpp
    src/App/ThemeManager.cpp
)
target_include_directories(test_theme_manager PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_theme_manager PRIVATE cxx_std_17)
add_test(NAME theme_manager COMMAND test_theme_manager)

# UIUX2：首页模板渲染回归（占位符注入 + 缺失/损坏回退 + 人话时长格式化）。
add_executable(test_homepage_template
    tests/unit/test_homepage_template.cpp
    src/App/HomepageTemplate.cpp
)
target_include_directories(test_homepage_template PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_homepage_template PRIVATE cxx_std_17)
add_test(NAME homepage_template COMMAND test_homepage_template)

# A1-1：全书搜索中性引擎回归（多章/多书/空查询/无命中/超长章/取消/上限/大小写）。
add_executable(test_fullbook_search
    tests/unit/test_fullbook_search.cpp
    src/Core/FullBookSearch.cpp
)
target_include_directories(test_fullbook_search PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_features(test_fullbook_search PRIVATE cxx_std_17)
add_test(NAME fullbook_search COMMAND test_fullbook_search)

# L1-b：选区/链接导航中性模型回归（坐标换算/归一化/相交裁剪/链接分类/跨节点拼接）。
add_executable(test_selection_model
    tests/unit/test_selection_model.cpp
    src/Core/SelectionModel.cpp
)
target_include_directories(test_selection_model PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_features(test_selection_model PRIVATE cxx_std_17)
add_test(NAME selection_model COMMAND test_selection_model)

# 兼容层鼠标事件「按下状态」回归：set_flags → LeftIsDown/RightIsDown/MiddleIsDown 必须同步，
# 否则真实鼠标下所有拖动分支都被当成「已松开」（选区在第一个 MOTION 就被清掉）。
add_executable(test_mouse_event_state tests/unit/test_mouse_event_state.cpp)
target_include_directories(test_mouse_event_state PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/SdlCompat/wx
)
target_compile_features(test_mouse_event_state PRIVATE cxx_std_17)
add_test(NAME mouse_event_state COMMAND test_mouse_event_state)

# A1-2：命令面板中性目录回归（空查询全列 / 子串命中 / 无命中 / 目录完整性）。
add_executable(test_palette_catalog
    tests/unit/test_palette_catalog.cpp
    src/App/PaletteCatalog.cpp
)
target_include_directories(test_palette_catalog PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_palette_catalog PRIVATE cxx_std_17)
add_test(NAME palette_catalog COMMAND test_palette_catalog)

# 可观测性批：环形面包屑回归（容量 64 / 超量丢弃最旧 / 顺序 / 清空）。
add_executable(test_breadcrumbs
    tests/unit/test_breadcrumbs.cpp
    src/Core/Breadcrumbs.cpp
)
target_include_directories(test_breadcrumbs PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_features(test_breadcrumbs PRIVATE cxx_std_17)
add_test(NAME breadcrumbs COMMAND test_breadcrumbs)

# Locale 回退：启动期默认 locale 不可用时依次回退 C.UTF-8 / C.utf8 / C 的中性选择回归。
add_executable(test_locale_fallback
    tests/unit/test_locale_fallback.cpp
    src/Core/LocaleFallback.cpp
)
target_include_directories(test_locale_fallback PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_features(test_locale_fallback PRIVATE cxx_std_17)
add_test(NAME locale_fallback COMMAND test_locale_fallback)

# lang::current_code 并发契约：必须按值返回（预排版 worker 与 UI 线程并发调用，
# 旧实现返回进程级共享 static 缓冲的指针 → 悬垂/被改写）。
add_executable(test_lang_concurrency
    tests/unit/test_lang_concurrency.cpp
    src/Core/Lang.cpp
)
target_include_directories(test_lang_concurrency PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
)
target_link_libraries(test_lang_concurrency PRIVATE platform)
target_compile_features(test_lang_concurrency PRIVATE cxx_std_17)
add_test(NAME lang_concurrency COMMAND test_lang_concurrency)

# N4：ReadingRecorder 记录库迁移回归（Settings.db→TOML 九开关读出 / Time.db
# v1→v2 结构迁移 / 孤儿快照保护 / 索引补齐 / 新装初始化 / 记录往返）。
add_executable(test_recorder_migration
    tests/unit/test_recorder_migration.cpp)
target_include_directories(test_recorder_migration PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform)
target_link_libraries(test_recorder_migration PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_recorder_migration PRIVATE cxx_std_17)
add_test(NAME recorder_migration COMMAND test_recorder_migration)

# SIMP-18 S1：统计缓存失效判据必须 WAL 感知（只写 -wal 的提交也要让缓存失效），
# 并校验 reading_time 的合并探测走复合索引。
add_executable(test_stats_wal_freshness
    tests/unit/test_stats_wal_freshness.cpp)
target_include_directories(test_stats_wal_freshness PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_stats_wal_freshness PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_stats_wal_freshness PRIVATE cxx_std_17)
add_test(NAME stats_wal_freshness COMMAND test_stats_wal_freshness)

# SIMP-16：books 只追加列缺失时不得整条查询失败（缺列 = 未知，不是 0）。
add_executable(test_stats_optional_columns
    tests/unit/test_stats_optional_columns.cpp)
target_include_directories(test_stats_optional_columns PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_stats_optional_columns PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_stats_optional_columns PRIVATE cxx_std_17)
add_test(NAME stats_optional_columns COMMAND test_stats_optional_columns)

# SIMP-18 S2：schema 增量（progress 列只追加不回填 / open_event 落盘与 365 天保留 /
# first_open_us 由 StatsModel 读回）。
add_executable(test_stats_schema_additions
    tests/unit/test_stats_schema_additions.cpp)
target_include_directories(test_stats_schema_additions PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_stats_schema_additions PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_stats_schema_additions PRIVATE cxx_std_17)
add_test(NAME stats_schema_additions COMMAND test_stats_schema_additions)

# S5：图像解码预算（解码前尺寸闸门；48MP 放行 / 400MP 拒绝 + budget-off 反向自证）。
add_executable(test_image_budget
    tests/unit/test_image_budget.cpp)
target_include_directories(test_image_budget PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_image_budget PRIVATE core ${SR_SQLITE_TARGET})
target_compile_features(test_image_budget PRIVATE cxx_std_17)
add_test(NAME image_budget COMMAND test_image_budget)

# S3：容器安全（`../` 越界条目 / zip 炸弹 / 超大单条目；每条带 guard-off 反向自证）。
add_executable(test_archive_security
    tests/unit/test_archive_security.cpp)
target_include_directories(test_archive_security PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_archive_security PRIVATE core ${SR_SQLITE_TARGET})
target_compile_features(test_archive_security PRIVATE cxx_std_17)
add_test(NAME archive_security COMMAND test_archive_security)
# SIMP-18 S5：统计范围参数化（7/30/全部；缓存键含范围；外部提交后窗口同样刷新）。
add_executable(test_stats_range
    tests/unit/test_stats_range.cpp)
target_include_directories(test_stats_range PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_stats_range PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_stats_range PRIVATE cxx_std_17)
add_test(NAME stats_range COMMAND test_stats_range)

# SIMP-18 S6：会话行读取（范围裁剪 / progress NULL 视为未知 / 中途取消）。
add_executable(test_stats_rows
    tests/unit/test_stats_rows.cpp)
target_include_directories(test_stats_rows PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_stats_rows PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_stats_rows PRIVATE cxx_std_17)
add_test(NAME stats_rows COMMAND test_stats_rows)

# SIMP-18 S6：统计页整页装配（页族判定 / 趋势桶宽 / 端到端范围化 + 取消丢弃）。
add_executable(test_stats_page_data
    tests/unit/test_stats_page_data.cpp
    src/App/StatsPageData.cpp)
target_include_directories(test_stats_page_data PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_stats_page_data PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_stats_page_data PRIVATE cxx_std_17)
add_test(NAME stats_page_data COMMAND test_stats_page_data)

# SIMP-79：数据一致性（KPI 与柱图同尺 / 分桶按行偏移 / 会话折叠确定性）。
add_executable(test_stats_consistency
    tests/unit/test_stats_consistency.cpp
    src/App/StatsPageData.cpp)
target_include_directories(test_stats_consistency PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_stats_consistency PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_stats_consistency PRIVATE cxx_std_17)
add_test(NAME stats_consistency COMMAND test_stats_consistency)

# SIMP-79：页级缓存（A->B->A 热命中 0 条 SQL）+ 章节下钻缓存键（该书写入序）。
add_executable(test_stats_cache
    tests/unit/test_stats_cache.cpp
    src/App/StatsPageData.cpp
    src/Book/ChapterStats.cpp)
target_include_directories(test_stats_cache PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_stats_cache PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_stats_cache PRIVATE cxx_std_17)
add_test(NAME stats_cache COMMAND test_stats_cache)

# SIMP-79：悬停重绘合并（纯头逻辑；横扫 20 行重绘次数 <= ceil(t/16.7)+2）。
add_executable(test_repaint_throttle
    tests/unit/test_repaint_throttle.cpp)
target_include_directories(test_repaint_throttle PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App)
target_compile_features(test_repaint_throttle PRIVATE cxx_std_17)
add_test(NAME repaint_throttle COMMAND test_repaint_throttle)

# ---------------------------------------------------------------------------
# 孤儿测试注册：test_linux_book_smoke（batch16 Linux L0 带书冒烟驱动）
# 仅 Linux 门控构建并注册 CTest；WIN32 下不定义目标，不影响 Windows 套件。
# 样本目录走 SR_TESTDATA_DIR（仓库根 data/）；产物落到构建树，不写源码树。
# ---------------------------------------------------------------------------
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # 2026-11-30 SoftwareBackend 退役：本目标从无条件编译 software_backend.cpp 迁移到
    # Skia 原语（必须先于退役文件迁移，否则 Linux 构建断链；见
    # docs/backend-retirement-2026-11-30.md）。
    add_executable(test_linux_book_smoke
        tests/unit/test_linux_book_smoke.cpp
        src/App/AppSettings.cpp
        src/App/UiStateStore.cpp
        src/Book/StatsCsv.cpp
        src/Render/ReadingState.cpp
    )
    target_include_directories(test_linux_book_smoke PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/src/App
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
        ${STB_INCLUDE_DIR}
        ${SR_TOMLPP_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    )
    target_compile_definitions(test_linux_book_smoke PRIVATE SR_RENDER_BACKEND_SDL=1)
    target_link_libraries(test_linux_book_smoke PRIVATE core render lunasvg::lunasvg)
    target_compile_features(test_linux_book_smoke PRIVATE cxx_std_17)
    add_test(NAME linux_book_smoke
             COMMAND test_linux_book_smoke
                     ${SR_TESTDATA_DIR}
                     ${CMAKE_CURRENT_BINARY_DIR}/linux_smoke_out)
endif()

# P2-1/P2-5/L8：host 侧 RGBA→wxImage/RGB 共用助手回归（单遍像素转换 + 帧去重谓词）。
# 仅在构建 wx 主壳时注册；wxImage 原始像素访问无需 wxApp/GUI。
if(SIMPLEADER_BUILD_WX)
    add_executable(test_host_image_util
        tests/unit/test_host_image_util.cpp
        src/App/HostImageUtil.cpp
    )
    target_include_directories(test_host_image_util PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/App
        # HostImageUtil.h 经 <wx/image.h> 走 SDL 兼容层（与 appcore 同源）
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/SdlCompat
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
    )
    if(NOT WIN32)
        target_include_directories(test_host_image_util PRIVATE ${wxWidgets_INCLUDE_DIRS})
        target_compile_definitions(test_host_image_util PRIVATE ${wxWidgets_DEFINITIONS})
        target_compile_options(test_host_image_util PRIVATE ${wxWidgets_CXX_FLAGS})
    endif()
    # wxImage 的兼容实现在 sdl_compat（app_wx.cmake，与主程序同源）。
    target_link_libraries(test_host_image_util PRIVATE platform sdl_compat ${SR_WX_LIBS})
    if(WIN32)
        target_link_libraries(test_host_image_util PRIVATE dwmapi)
    endif()
    target_compile_features(test_host_image_util PRIVATE cxx_std_17)
    add_test(NAME host_image_util COMMAND test_host_image_util)
endif()

# E1 阅读体验功能批：F8 自动滚屏状态机 / F6 双页几何 / F18 竖排布局（含 Skia
# 离屏真实像素断言）/ F5 FXL 适配 / 视图偏好 ini 持久化。中性模块
# src/Render/ReadingLayout.cpp 零 wx 依赖，测试直接编入 Skia 后端做像素回归。
add_executable(test_reading_features
    tests/unit/test_reading_features.cpp
    src/Core/SelectionModel.cpp   # C 批：DjVu 划选 zone 提取纯函数直测
)
target_include_directories(test_reading_features PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${STB_INCLUDE_DIR}
    ${SR_TOMLPP_INCLUDE_DIR}   # ReadingViewPrefs 持久化走 settings.toml（toml++）
)
target_compile_definitions(test_reading_features PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_reading_features PRIVATE core render platform)
target_compile_features(test_reading_features PRIVATE cxx_std_17)
add_test(NAME reading_features COMMAND test_reading_features)
# 混合 triplet（x64-windows-rel 取 skia，CMAKE_PREFIX_PATH=x64-windows 取 miniz/tinyxml2）
# 下 vcpkg applocal 只复制 skia 树 DLL；miniz/tinyxml2 来自另一 prefix，需显式拷到 exe 目录，
# 否则裸 ctest 启动报 0xc0000135。CMake 3.20 无 TARGET_RUNTIME_DLLS，按导入目标精确拷贝。
if(WIN32)
    foreach(_sr_e1_dep miniz::miniz tinyxml2::tinyxml2)
        if(TARGET ${_sr_e1_dep})
            add_custom_command(TARGET test_reading_features POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:${_sr_e1_dep}>"
                        "$<TARGET_FILE_DIR:test_reading_features>")
        endif()
    endforeach()
endif()

# G12：开书代际 last-wins 中性门回归（uigate::GenerationGate，std-only 头直编，无链接 TU）。
add_executable(test_generation_gate
    tests/unit/test_generation_gate.cpp
)
target_compile_features(test_generation_gate PRIVATE cxx_std_17)
target_include_directories(test_generation_gate PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
add_test(NAME generation_gate COMMAND test_generation_gate)

# A-2：标签编排纯状态机回归（uitabs::plan_*，std-only 头直编，无链接 TU）。
add_executable(test_tab_orchestrator
    tests/unit/test_tab_orchestrator.cpp
)
target_compile_features(test_tab_orchestrator PRIVATE cxx_std_17)
target_include_directories(test_tab_orchestrator PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
add_test(NAME tab_orchestrator COMMAND test_tab_orchestrator)

# G12：计数一致性回归——P2-4 遍历计数中性 TU + 全书搜索中性引擎命中计数。
add_executable(test_count_consistency
    tests/unit/test_count_consistency.cpp
    src/Core/FullBookSearch.cpp
)
target_include_directories(test_count_consistency PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_count_consistency PRIVATE cxx_std_17)
add_test(NAME count_consistency COMMAND test_count_consistency)

# A-1：标签编排事件注入自测（真实 app_wx + 文件钩子驱动；Win 桌面会话可用）。
# 无头/无显示环境无法拉起 GUI 主壳，故仅 WIN32 注册；Linux 侧由 xvfb 用例另覆盖。
if(WIN32 AND TARGET app_wx AND SIMPLEADER_ENABLE_TEST_HOOKS)
    add_test(NAME tabs_orchestrator
             COMMAND ${CMAKE_COMMAND}
                     -DAPP=$<TARGET_FILE:app_wx>
                     -DDIR=${CMAKE_CURRENT_BINARY_DIR}/test-tabs-orchestrator
                     -DBOOK_A=${SR_TESTDATA_DIR}/srm/v0.2_sample_reading_media/test_book_epub.epub
                     -DBOOK_B=${SR_TESTDATA_DIR}/srm/v0.2_sample_reading_media/test_book_epub_more_detail.epub
                     -DBOOK_C=${SR_TESTDATA_DIR}/_js.epub
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/src/Tests/drive_tabs_selftest.cmake)
    set_tests_properties(tabs_orchestrator PROPERTIES TIMEOUT 240 LABELS "host;gui")
endif()

# S1：坏记录库必须整库改名留档 + 重建 + 可继续写（截断/清零页/坏魔数 + 两条阴性对照）。
add_executable(test_recorder_corrupt
    tests/unit/test_recorder_corrupt.cpp)
target_include_directories(test_recorder_corrupt PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(test_recorder_corrupt PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_recorder_corrupt PRIVATE cxx_std_17)
add_test(NAME recorder_corrupt COMMAND test_recorder_corrupt)

# S2：坏设置必须回默认值 + 原文件留档 .bad-<时间戳> + 留痕（含类型错单项回落）。
add_executable(test_settings_recovery
    tests/unit/test_settings_recovery.cpp
    src/App/AppSettings.cpp
    src/App/UiStateStore.cpp
    src/Book/StatsCsv.cpp
)
target_include_directories(test_settings_recovery PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
    ${SR_TOMLPP_INCLUDE_DIR})
target_link_libraries(test_settings_recovery PRIVATE core platform ${SR_SQLITE_TARGET})
target_compile_features(test_settings_recovery PRIVATE cxx_std_17)
add_test(NAME settings_recovery COMMAND test_settings_recovery)

# SIMP-34 F2 反向自证：定时器回调线程里 stop 自己必须立刻返回，且之后的定时器仍触发。
# 只链 platform（winmm 由 platform 的 PUBLIC 依赖带进来），不碰 wx/渲染栈。
# SIMP-34：键位表自检（纯数据，不需要开应用，也不链 app_wx）。
add_executable(test_keymap tests/unit/test_keymap.cpp src/App/KeyMap.cpp)
target_include_directories(test_keymap PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core)
target_compile_features(test_keymap PRIVATE cxx_std_17)
add_test(NAME keymap COMMAND test_keymap)
set_tests_properties(keymap PROPERTIES TIMEOUT 20)

add_executable(test_timer_selfstop tests/unit/test_timer_selfstop.cpp)
target_include_directories(test_timer_selfstop PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform)
target_link_libraries(test_timer_selfstop PRIVATE platform)
target_compile_features(test_timer_selfstop PRIVATE cxx_std_17)
add_test(NAME timer_selfstop COMMAND test_timer_selfstop)
set_tests_properties(timer_selfstop PROPERTIES TIMEOUT 20)
