# tests_features.cmake —— 外围功能域测试注册（主题/统计/目标/MRU/目录增强等）。
# 由 tests.cmake include；本文件由功能批 E2 独占，阅读体验批 E1 用 tests_host.cmake。
# 语言包完整性守护（两语键集对称 / 本批次新增 key 齐全 / 无重复 key）。
# python 缺失时跳过注册，不影响 C++ 测试目标。
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME lang_keys
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/src/Tests/check_lang_keys.py)
    # SIMP-31：分层依赖方向守护——下层不得包含上层头（platform -> core -> render ->
    # appcore -> app_wx）。既有违规钉在 src/Tests/layer_deps_allow.txt，只许减少：
    # 失效条目本身算失败，所以白名单条数不会自己长回来。
    add_test(NAME layer_deps
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/src/Tests/check_layer_deps.py
                     --root ${CMAKE_CURRENT_SOURCE_DIR})
    # 测试临时产物硬边界守护：tests/ 下禁止指向系统临时目录
    # （2026-12-21 审计：25 个文件在用，两条 parser 用例一轮 ctest 在 %TEMP% 顶层留下
    #  14 504 + 98 个条目）。测试产物一律落 <工作区>/.build/_testtmp/<用例>/。
    add_test(NAME test_tmp_bounds
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/src/Tests/check_test_tmp_bounds.py
                     --root ${CMAKE_CURRENT_SOURCE_DIR})
endif()

# 约定：每个新中性模块配一个独立 test_* 可执行目标，直接编译对应 .cpp，
# 不依赖 wx / 主壳；需要 sqlite 的模块链接 recorder + ${SR_SQLITE_TARGET}。

# HtmlPanel 无头核心 + 关于页回归（litehtml → Skia → RGBA/PNG，零 wx）。
# 仅编入无头核心（HtmlPanel.cpp），wxPanel 外壳 HtmlPanelWx.cpp 只在 app_wx 源集。
add_executable(test_html_panel
    tests/unit/test_html_panel.cpp
    src/App/HtmlPanel.cpp
    src/App/HtmlCss.cpp
    src/App/AboutPage.cpp
    src/App/PageTemplates.cpp
    src/Core/Lang.cpp
    src/Core/Theme.cpp          # HtmlCss 经 theme::mix_rgb 取派生色（同 test_html_css）
)
target_include_directories(test_html_panel PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_html_panel PRIVATE SR_RENDER_BACKEND_SDL=1)
# 关于页「组件清单单一数据源」用例要读仓库根的 NOTICE（页面运行时读的就是这份的部署副本），
# 用绝对路径注入，避免测试依赖 cwd 或部署状态。
target_compile_definitions(test_html_panel PRIVATE
    SR_SOURCE_NOTICE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/NOTICE")
target_link_libraries(test_html_panel PRIVATE core render platform)
# 关于页模板为运行时资源（<exe>/ui/pages/*.html），测试同样按部署形态放置。
add_custom_command(TARGET test_html_panel POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_CURRENT_SOURCE_DIR}/assets/ui $<TARGET_FILE_DIR:test_html_panel>/ui
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_CURRENT_SOURCE_DIR}/assets/lang $<TARGET_FILE_DIR:test_html_panel>/lang)
target_compile_features(test_html_panel PRIVATE cxx_std_17)
add_test(NAME html_panel COMMAND test_html_panel)

# 内滚动容器（overflow:auto + calc(100vh - px)）：探测/滚动/设位无头回归。
add_executable(test_inner_scroll
    tests/unit/test_inner_scroll.cpp
    src/App/HtmlPanel.cpp
    src/App/HtmlCss.cpp
)
target_include_directories(test_inner_scroll PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_inner_scroll PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_inner_scroll PRIVATE core render platform)
target_compile_features(test_inner_scroll PRIVATE cxx_std_17)
add_test(NAME inner_scroll COMMAND test_inner_scroll)

# §5.6：分页 pg_* 视口 zoom 感知数学面（纯内存，无 wx）。
add_executable(test_pg_math
    tests/unit/test_pg_math.cpp
)
target_include_directories(test_pg_math PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_pg_math PRIVATE cxx_std_17)
add_test(NAME pg_math COMMAND test_pg_math)

# F13：统计 Markdown 导出回归（与 CSV 共用 stats_csv::Report 数据面）。
add_executable(test_stats_markdown
    tests/unit/test_stats_markdown.cpp
    src/Book/StatsMarkdown.cpp
    src/Book/StatsCsv.cpp
)
target_include_directories(test_stats_markdown PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_compile_features(test_stats_markdown PRIVATE cxx_std_17)
add_test(NAME stats_markdown COMMAND test_stats_markdown)

# F15：统计窗口口径（近 7 天 / 近 30 天必须是滚动窗口，不是日历周/月）。
# 纯函数用例：不碰 sqlite、不依赖系统时间，口径钉在 stats_model::rolling_days_us 上。
add_executable(test_stats_windows
    tests/unit/test_stats_windows.cpp
)
target_include_directories(test_stats_windows PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_compile_features(test_stats_windows PRIVATE cxx_std_17)
add_test(NAME stats_windows COMMAND test_stats_windows)

# F14：章节时长聚合（纯聚合 + 只读 sqlite 容错；链接 recorder 取 sqlite 头/库）。
add_executable(test_chapter_stats
    tests/unit/test_chapter_stats.cpp
    src/Book/ChapterStats.cpp
)
target_include_directories(test_chapter_stats PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_link_libraries(test_chapter_stats PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_chapter_stats PRIVATE cxx_std_17)
add_test(NAME chapter_stats COMMAND test_chapter_stats)

# SIMP-14 Q3：图像页渲染计划（纯模型；桶位/去抖/预取/展示矩形，无 pdfium、无 UI 依赖）。
add_executable(test_page_render_plan
    tests/unit/test_page_render_plan.cpp
    src/Book/PageRenderPlan.cpp
)
target_include_directories(test_page_render_plan PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_compile_features(test_page_render_plan PRIVATE cxx_std_17)
add_test(NAME page_render_plan COMMAND test_page_render_plan)

# SIMP-14 T1：页文本 + 稀疏锚点映射（纯模型，零 pdfium 依赖）。
add_executable(test_page_text_map
    tests/unit/test_page_text_map.cpp
    src/Book/PageTextMap.cpp
)
target_include_directories(test_page_text_map PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_compile_features(test_page_text_map PRIVATE cxx_std_17)
add_test(NAME page_text_map COMMAND test_page_text_map)

# SIMP-14 S1：图像缩放漏斗（render 层唯一实现，纯像素运算）。
add_executable(test_image_scaler_pick
    tests/unit/test_image_scaler_pick.cpp
    src/Render/ImageScaler.cpp
)
target_include_directories(test_image_scaler_pick PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
)
target_compile_features(test_image_scaler_pick PRIVATE cxx_std_17)
add_test(NAME image_scaler_pick COMMAND test_image_scaler_pick)

add_executable(test_image_scaler
    tests/unit/test_image_scaler.cpp
    src/Render/ImageScaler.cpp
)
target_include_directories(test_image_scaler PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
)
target_compile_features(test_image_scaler PRIVATE cxx_std_17)
add_test(NAME image_scaler COMMAND test_image_scaler)

# UI 重设计批 1：共享 UI CSS 片段守护（纯标准库，零 wx）。
add_executable(test_html_css
    tests/unit/test_html_css.cpp
    src/App/HtmlCss.cpp
    src/Core/Theme.cpp          # HtmlCss 经 theme::mix_rgb 取派生色
)
target_include_directories(test_html_css PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_link_libraries(test_html_css PRIVATE platform)
target_compile_features(test_html_css PRIVATE cxx_std_17)
add_test(NAME html_css COMMAND test_html_css)

# SIMP-123：界面（UI）字体设置守护（平台默认 / 候选链 / 回退解析 / widget 默认字面）。
if(TARGET widgets)
    add_executable(test_ui_font
        tests/unit/test_ui_font.cpp)
    target_include_directories(test_ui_font PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Widgets
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
    )
    target_compile_definitions(test_ui_font PRIVATE SR_RENDER_BACKEND_SDL=1)
    target_link_libraries(test_ui_font PRIVATE widgets render platform)
    target_compile_features(test_ui_font PRIVATE cxx_std_17)
    add_test(NAME ui_font COMMAND test_ui_font)
endif()

# SIMP-18 S1：统计异步装载的代次作废（快速连开多本时只允许最后一次落地）。
add_executable(test_stats_load_gate
    tests/unit/test_stats_load_gate.cpp)
target_include_directories(test_stats_load_gate PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App)
target_compile_features(test_stats_load_gate PRIVATE cxx_std_17)
add_test(NAME stats_load_gate COMMAND test_stats_load_gate)

# SIMP-18 S3：阅读统计纯函数聚合（单会话/跨午夜/跨时区/零时长/进度回退/超长会话）。
add_executable(test_reading_stats
    tests/unit/test_reading_stats.cpp
    src/Book/ReadingStats.cpp)
target_include_directories(test_reading_stats PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_compile_features(test_reading_stats PRIVATE cxx_std_17)
add_test(NAME reading_stats COMMAND test_reading_stats)

# SIMP-18 S6：统计页数字排版（等宽/小数点对齐/单位弱化/缺失写「—」，含证伪对照）。
add_executable(test_stat_number_format
    tests/unit/test_stat_number_format.cpp
    src/App/StatNumberFormat.cpp
    src/Core/Lang.cpp)
target_include_directories(test_stat_number_format PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core)
target_link_libraries(test_stat_number_format PRIVATE platform)
target_compile_features(test_stat_number_format PRIVATE cxx_std_17)
add_test(NAME stat_number_format COMMAND test_stat_number_format)

# 方案 1b：页面模板渲染（{{var}} 单次替换、缺标记兜底、提示页）。
add_executable(test_page_templates
    tests/unit/test_page_templates.cpp
    src/App/PageTemplates.cpp
)
target_include_directories(test_page_templates PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_link_libraries(test_page_templates PRIVATE platform)
target_compile_features(test_page_templates PRIVATE cxx_std_17)
add_test(NAME page_templates COMMAND test_page_templates)

# E 轨道：错误报告格式化（错误码/阶段/文件/细节 → 文本与 HTML 片段，纯标准库）。
add_executable(test_error_report
    tests/unit/test_error_report.cpp
    src/App/ErrorReport.cpp
    src/Core/Lang.cpp
)
target_include_directories(test_error_report PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_link_libraries(test_error_report PRIVATE platform)
target_compile_features(test_error_report PRIVATE cxx_std_17)
add_test(NAME error_report COMMAND test_error_report)

# P1：SVG 内 <text> 的字体面注册回归（lunasvg 不自带系统字体，
# 未注册时文字静默渲染为空白；含并发首用用例）。
add_executable(test_svg_text
    tests/unit/test_svg_text.cpp
)
target_include_directories(test_svg_text PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
)
target_compile_definitions(test_svg_text PRIVATE SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
target_link_libraries(test_svg_text PRIVATE render lunasvg::lunasvg)
target_compile_features(test_svg_text PRIVATE cxx_std_17)
add_test(NAME svg_text COMMAND test_svg_text ${SR_TESTDATA_DIR}/fonts)
set_tests_properties(svg_text PROPERTIES SKIP_RETURN_CODE 77)

# UI 重设计批 5：状态栏字段自适应裁剪（纯标准库头文件，零 wx）。
add_executable(test_status_fields
    tests/unit/test_status_fields.cpp
)
target_include_directories(test_status_fields PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_status_fields PRIVATE cxx_std_17)
add_test(NAME status_fields COMMAND test_status_fields)

# UI 重设计批 6：目录栏扁平分级模型（纯标准库，零 wx）。
add_executable(test_toc_model
    tests/unit/test_toc_model.cpp
    src/App/TocModel.cpp
)
target_include_directories(test_toc_model PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_toc_model PRIVATE cxx_std_17)
add_test(NAME toc_model COMMAND test_toc_model)

# 快速跳转（Ctrl+G）输入解析：页码 / 百分比 / 章节号 + 纯数字的歧义口径（纯标准库）。
add_executable(test_goto_resolver
    tests/unit/test_goto_resolver.cpp
    src/App/GotoResolver.cpp
)
target_include_directories(test_goto_resolver PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_goto_resolver PRIVATE cxx_std_17)
add_test(NAME goto_resolver COMMAND test_goto_resolver)

# F7：自定义主题 hex 解析/token 派生（纯内存）。
add_executable(test_custom_theme
    tests/unit/test_custom_theme.cpp
    src/Core/CustomTheme.cpp
    src/Core/Theme.cpp          # custom_theme::build 经 theme::preset_tokens 取语义色基准
)
target_include_directories(test_custom_theme PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_features(test_custom_theme PRIVATE cxx_std_17)
add_test(NAME custom_theme COMMAND test_custom_theme)

# 主题跨线程快照：is_dark() 原子读 + snapshot() 一致视图（写者切主题时读者自洽）。
add_executable(test_theme_snapshot
    tests/unit/test_theme_snapshot.cpp
    src/Core/Theme.cpp
)
target_include_directories(test_theme_snapshot PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_features(test_theme_snapshot PRIVATE cxx_std_17)
add_test(NAME theme_snapshot COMMAND test_theme_snapshot)

# 主题 token 完整性：五套预设 + 自定义主题都不允许出现空 token（v3 错位事故守卫）。
add_executable(test_theme_tokens
    tests/unit/test_theme_tokens.cpp
    src/Core/Theme.cpp
    src/Core/CustomTheme.cpp
)
target_include_directories(test_theme_tokens PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_features(test_theme_tokens PRIVATE cxx_std_17)
add_test(NAME theme_tokens COMMAND test_theme_tokens)

# F7：系统深浅色只读探测冒烟（Windows 注册表只读；非 Windows Unknown）。
add_executable(test_system_appearance
    tests/unit/test_system_appearance.cpp
    src/Core/SystemAppearance.cpp
)
target_include_directories(test_system_appearance PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_features(test_system_appearance PRIVATE cxx_std_17)

# 方案 C 阶段 0：连续滚动高度索引（纯算法）
add_executable(test_scroll_metrics
    tests/unit/test_scroll_metrics.cpp
    src/App/ScrollMetrics.cpp
)
target_link_libraries(test_scroll_metrics PRIVATE platform)
target_compile_features(test_scroll_metrics PRIVATE cxx_std_17)
add_test(NAME scroll_metrics COMMAND test_scroll_metrics)

# 滚动条章节分隔刻度（纯几何）：位置精度 + 密度自适应
add_executable(test_scroll_marks
    tests/unit/test_scroll_marks.cpp
    src/App/ScrollMarks.cpp
)
target_include_directories(test_scroll_marks PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_scroll_marks PRIVATE cxx_std_17)
add_test(NAME scroll_marks COMMAND test_scroll_marks)

# 连续滚动单一坐标空间与视口绘制计划（纯算法，std-only）
add_executable(test_flow_plan
    tests/unit/test_flow_plan.cpp
    src/App/FlowPlan.cpp
    src/App/ScrollMetrics.cpp
)
target_include_directories(test_flow_plan PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_flow_plan PRIVATE cxx_std_17)
add_test(NAME flow_plan COMMAND test_flow_plan)

# 版式不变量属性测试（SIMP-22）：行末不越界 / 章高自洽 / 负缩进首字不被裁。
# 参数轴固定种子随机（字号 12-32、版心宽 400-1200、中西文间隙、标点簇）；
# 度量与绘制共用 render::draw_advance_sum 与真实离屏渲染，失败打印最小复现参数。
add_executable(test_layout_invariants
    tests/unit/test_layout_invariants.cpp
    src/App/FlowPlan.cpp
    src/App/ScrollMetrics.cpp
)
target_include_directories(test_layout_invariants PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_definitions(test_layout_invariants PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_layout_invariants PRIVATE core render platform)
target_compile_features(test_layout_invariants PRIVATE cxx_std_17)
add_test(NAME layout_invariants COMMAND test_layout_invariants)

# 单像素所有者守卫：连续滚动条带帧只允许基帧一个像素所有者（防叠影复发）。
# 诊断输出格式安全：格式串转换符个数 vs 实参个数（见 StatsFormat.h）。
add_executable(test_stats_format tests/unit/test_stats_format.cpp)
target_include_directories(test_stats_format PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
)
target_compile_features(test_stats_format PRIVATE cxx_std_17)
add_test(NAME stats_format COMMAND test_stats_format)

add_test(NAME single_pixel_owner
         COMMAND ${CMAKE_COMMAND}
                 -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_pixel_owner.cmake)

add_test(NAME system_appearance COMMAND test_system_appearance)

# F15：快捷键帮助汇总（默认/覆盖/禁用）。
add_executable(test_shortcut_help
    tests/unit/test_shortcut_help.cpp
    src/App/ShortcutHelp.cpp
)
target_include_directories(test_shortcut_help PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_shortcut_help PRIVATE cxx_std_17)
add_test(NAME shortcut_help COMMAND test_shortcut_help)

# F12：MRU 列表规则。
add_executable(test_mru_store
    tests/unit/test_mru_store.cpp
    src/App/MruStore.cpp
)
target_include_directories(test_mru_store PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
)
target_compile_features(test_mru_store PRIVATE cxx_std_17)
add_test(NAME mru_store COMMAND test_mru_store)

