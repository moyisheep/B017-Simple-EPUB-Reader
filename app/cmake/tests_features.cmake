# tests_features.cmake —— 外围功能域测试注册（主题/统计/目标/MRU/目录增强等）。
# 由 tests.cmake include；本文件由功能批 E2 独占，阅读体验批 E1 用 tests_host.cmake。
# 约定：每个新中性模块配一个独立 test_* 可执行目标，直接编译对应 .cpp，
# 不依赖 wx / 主壳；需要 sqlite 的模块链接 recorder + ${SR_SQLITE_TARGET}。

# F13：统计 Markdown 导出回归（与 CSV 共用 stats_csv::Report 数据面）。
add_executable(test_stats_markdown
    src/tests/test_stats_markdown.cpp
    src/stats/stats_markdown.cpp
    src/stats/stats_csv.cpp
)
target_include_directories(test_stats_markdown PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/stats
)
target_compile_features(test_stats_markdown PRIVATE cxx_std_20)
add_test(NAME stats_markdown COMMAND test_stats_markdown)

# F14：每日/每周阅读目标模型（纯内存，无 wx/sqlite）。
add_executable(test_reading_goals
    src/tests/test_reading_goals.cpp
    src/app/reading_goals.cpp
)
target_include_directories(test_reading_goals PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app
)
target_compile_features(test_reading_goals PRIVATE cxx_std_20)
add_test(NAME reading_goals COMMAND test_reading_goals)

# F14：章节时长聚合（纯聚合 + 只读 sqlite 容错；链接 recorder 取 sqlite 头/库）。
add_executable(test_chapter_stats
    src/tests/test_chapter_stats.cpp
    src/stats/chapter_stats.cpp
)
target_include_directories(test_chapter_stats PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/stats
)
target_link_libraries(test_chapter_stats PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_chapter_stats PRIVATE cxx_std_20)
add_test(NAME chapter_stats COMMAND test_chapter_stats)

# F7：自定义主题 hex 解析/token 派生（纯内存）。
add_executable(test_custom_theme
    src/tests/test_custom_theme.cpp
    src/theme/custom_theme.cpp
)
target_include_directories(test_custom_theme PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app
)
target_compile_features(test_custom_theme PRIVATE cxx_std_20)
add_test(NAME custom_theme COMMAND test_custom_theme)

# F7：系统深浅色只读探测冒烟（Windows 注册表只读；非 Windows Unknown）。
add_executable(test_system_appearance
    src/tests/test_system_appearance.cpp
    src/theme/system_appearance.cpp
)
target_include_directories(test_system_appearance PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme
)
target_compile_features(test_system_appearance PRIVATE cxx_std_20)
add_test(NAME system_appearance COMMAND test_system_appearance)

# F15：快捷键帮助汇总（默认/覆盖/禁用）。
add_executable(test_shortcut_help
    src/tests/test_shortcut_help.cpp
    src/app/shortcut_help.cpp
)
target_include_directories(test_shortcut_help PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app
)
target_compile_features(test_shortcut_help PRIVATE cxx_std_20)
add_test(NAME shortcut_help COMMAND test_shortcut_help)

# F15：目录缩略图有界 LRU 缓存。
add_executable(test_toc_thumb_cache
    src/tests/test_toc_thumb_cache.cpp
    src/home/toc_thumb_cache.cpp
)
target_include_directories(test_toc_thumb_cache PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/home
)
target_compile_features(test_toc_thumb_cache PRIVATE cxx_std_20)
add_test(NAME toc_thumb_cache COMMAND test_toc_thumb_cache)

# F12：MRU 列表规则。
add_executable(test_mru_store
    src/tests/test_mru_store.cpp
    src/app/mru_store.cpp
)
target_include_directories(test_mru_store PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app
)
target_compile_features(test_mru_store PRIVATE cxx_std_20)
add_test(NAME mru_store COMMAND test_mru_store)

# F12：文件夹递归扫描（std::filesystem 临时目录）。
add_executable(test_folder_scan
    src/tests/test_folder_scan.cpp
    src/app/folder_scan.cpp
)
target_include_directories(test_folder_scan PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app
)
target_compile_features(test_folder_scan PRIVATE cxx_std_20)
add_test(NAME folder_scan COMMAND test_folder_scan)

# G1：书架书目过滤（失效/空串/重复/目录剔除；与 MRU 去重）。
add_executable(test_shelf_list
    src/tests/test_shelf_list.cpp
    src/home/shelf_list.cpp
)
target_include_directories(test_shelf_list PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/home
)
target_compile_features(test_shelf_list PRIVATE cxx_std_20)
add_test(NAME shelf_list COMMAND test_shelf_list)

# F12：文件关联脚本生成（只读查询 + HKCU 脚本内容）。
add_executable(test_file_assoc
    src/tests/test_file_assoc.cpp
    src/app/file_assoc.cpp
)
target_include_directories(test_file_assoc PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app
)
target_compile_features(test_file_assoc PRIVATE cxx_std_20)
add_test(NAME file_assoc COMMAND test_file_assoc)