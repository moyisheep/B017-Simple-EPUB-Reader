# tests_parsers_core.cmake —— 纯解析域测试（只链接 core，不依赖 render/wx）
#
# 2026-12-19 从 tests_parsers.cmake 拆出：这批用例只依赖 core（book/ 全部解析器 +
# 平台/第三方），因此既能进常规树，也能进 ASan 独立树（SIMPLEADER_CORE_TESTS_ONLY）。
# 拆出来是为了让两条路径共用同一份清单——避免"加了用例但 ASan 树漏跑"。
#
# 样本目录经 argv[1] 传入（绝对路径）；生成畸形样本的产物目录经 argv[2] 传入
# （构建树内 testdata-gen，不入 git）。

set(SR_PARSER_TESTS
    test_parser_fuzz        # T1 畸形输入 fuzz harness（确定性样本 + 种子随机变异）
    test_rar_unpack         # T2 RarUnpack 独立单测（含 F4 距离回绕回归）
    test_parser_security    # F6 就地转义 / F8 URL 解码 / HtmlBook 互斥 / TXT 按需
    test_mobi               # T3 MOBI/AZW/AZW3 独立 CTest
    test_chm                # T4 CHM 链路
    test_epub_boundary      # T5 EPUB 边界 + F5 累计闸门/大文件口径
    test_pdf                # T7 PDF 链路（pdfium 动态加载，缺失则 SKIP）
    test_pdf_stream         # G2 PDF 句柄流式内存有界 + 畸形拒绝
    test_container_stream   # G3 MOBI/CHM/CBR/CBZ/EPUB 句柄流式内存有界 + 畸形拒绝
    test_mobi_css           # D4 MOBI 正文 CSS 残留 + flow(CSS/字体) 提取链路回归
    test_epub_toc           # D6 EPUB 目录/spine/正文/CSS 取证探针
    test_book_errors        # B6 加载错误分类（损坏/缺失/DRM → LoadErrorKind）
    test_css_compat         # 书源 CSS 归一化（前缀改名 / overflow-x|y 折叠）
    test_ruby_markup        # <ruby> 注音改写（注音不进正文 / rp 丢弃 / 失衡原样）
    # SIMP-12 C 线：容器语料回归（独立参照 / 记录型基线）
    test_rar_golden         # RAR4/RAR5/PPMd 解压 golden（7-Zip 独立解出后入库哈希）
    test_container_golden   # CHM 主题 + MOBI KF8 骨架 + 格式嗅探矩阵
    test_url_scheme         # 外部 scheme 判定（含包内引用反向用例）
    test_txt_book           # TXT 编码检测/段落切分/章节探测/分块不变量/坏输入
    test_markdown_book      # Markdown GFM 元素与未闭合标记
    test_book_position      # SIMP-30 位置模型：结构版本迁移 ≤1 段 / 失败落章首留痕
    test_book_plain_text    # SIMP-30 统一文本通道：逐章等价比对 + 命中数对照 + 差异清单
    test_plain_text         # booktext::from_html 单测：段落/注音剔除/引号内 '>'/实体/边界
)

foreach(_t IN LISTS SR_PARSER_TESTS)
    add_executable(${_t} tests/unit/${_t}.cpp)
    target_link_libraries(${_t} PRIVATE core)
    target_compile_features(${_t} PRIVATE cxx_std_17)
    target_include_directories(${_t} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
    add_test(NAME ${_t} COMMAND ${_t} ${SR_TESTDATA_DIR} ${CMAKE_BINARY_DIR}/testdata-gen)
    # ASan 独立树：补 debug 信息 + 部署运行期依赖（含 asan 动态运行时）
    if(SR_ENABLE_ASAN)
        # 告诉用例"你在 sanitizer 树里"：RSS 预算断言放宽（见 test_mobi.cpp），
        # 内存安全判定仍由 ASan 负责。
        target_compile_definitions(${_t} PRIVATE SR_ASAN_BUILD=1)
        if(MSVC)
            target_compile_options(${_t} PRIVATE /Zi)
            target_link_options(${_t} PRIVATE /DEBUG)
        endif()
        sr_test_deploy_runtime(${_t})
        sr_register_sanitizer_tests(${_t})
    endif()
endforeach()

# ---------------------------------------------------------------------------
# 夹具缺失 = **跳过**，不是通过（SIMP-73 F1）。
#   这六个用例缺夹具/pdfium 时以 77 退出；未登记的 `return 0` 曾在「只编不部署」
#   的树里让 test_pdf / test_pdf_stream 静默全绿。判据：没有 pdfium.dll 的树里
#   `ctest -R pdf` 必须报 2 skipped，而不是 2 passed。
# ---------------------------------------------------------------------------
set_tests_properties(
    test_chm test_mobi test_mobi_css test_pdf test_pdf_stream test_rar_golden
    PROPERTIES SKIP_RETURN_CODE 77)

# ---------------------------------------------------------------------------
# SIMP-26：统一内存预算 + 有界 LRU 语义（预算启用 / 关闭两种口径各一条用例）。
# 额度压到 1MB：断言的是记账与淘汰语义，真实分配只有几百 KB。
# ---------------------------------------------------------------------------
add_executable(test_memory_budget tests/unit/test_memory_budget.cpp)
target_link_libraries(test_memory_budget PRIVATE core)
target_compile_features(test_memory_budget PRIVATE cxx_std_17)
target_include_directories(test_memory_budget PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform)
add_test(NAME memory_budget COMMAND test_memory_budget --on)
set_tests_properties(memory_budget PROPERTIES ENVIRONMENT "SR_MEM_BUDGET_MB=1")
add_test(NAME memory_budget_off COMMAND test_memory_budget --disabled)
set_tests_properties(memory_budget_off PROPERTIES ENVIRONMENT "SR_MEM_BUDGET_MB=0")

# 超订安全性（SIMP-26）：图片类五个客户 + 其余九类同时活着，总量被推过额度。
add_executable(test_image_oversubscribe tests/unit/test_image_oversubscribe.cpp)
target_link_libraries(test_image_oversubscribe PRIVATE core)
target_compile_features(test_image_oversubscribe PRIVATE cxx_std_17)
target_include_directories(test_image_oversubscribe PRIVATE
    ${CMAKE_SOURCE_DIR}/src/Platform)
add_test(NAME memory_oversubscribe COMMAND test_image_oversubscribe --pages)
set_tests_properties(memory_oversubscribe PROPERTIES ENVIRONMENT "SR_MEM_BUDGET_MB=256")
add_test(NAME memory_oversubscribe_degraded COMMAND test_image_oversubscribe --degraded)
set_tests_properties(memory_oversubscribe_degraded PROPERTIES ENVIRONMENT "SR_MEM_BUDGET_MB=64")
add_test(NAME memory_oversubscribe_oversized COMMAND test_image_oversubscribe --oversized)
set_tests_properties(memory_oversubscribe_oversized PROPERTIES ENVIRONMENT "SR_MEM_BUDGET_MB=64")

# keep_last=false 的前提验证（图片类）：淘汰后重取必须重新解码出逐字节相同的位图。
add_executable(test_image_redecode tests/unit/test_image_redecode.cpp)
target_link_libraries(test_image_redecode PRIVATE core render)
target_compile_features(test_image_redecode PRIVATE cxx_std_17)
target_include_directories(test_image_redecode PRIVATE ${CMAKE_SOURCE_DIR}/src/Platform)
add_test(NAME memory_image_redecode COMMAND test_image_redecode)
set_tests_properties(memory_image_redecode PROPERTIES ENVIRONMENT "SR_MEM_BUDGET_MB=4")

# ---------------------------------------------------------------------------
# SIMP-14 Q1：1:1 矩阵渲染回归（Direct vs WithMatrix 逐像素比对 + 分带拼接）。
# pdfium 是运行期 LoadLibraryW 加载的，必须把 DLL 拷到测试 exe 同级目录。
# ---------------------------------------------------------------------------
add_executable(test_pdf_render_match
    tests/unit/test_pdf_render_match.cpp
)
target_link_libraries(test_pdf_render_match PRIVATE core)
target_include_directories(test_pdf_render_match PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_compile_features(test_pdf_render_match PRIVATE cxx_std_17)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll")
    add_custom_command(TARGET test_pdf_render_match POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll"
                "$<TARGET_FILE_DIR:test_pdf_render_match>/pdfium.dll"
        COMMENT "Deploy pdfium.dll beside test_pdf_render_match")
endif()
add_test(NAME pdf_render_match COMMAND test_pdf_render_match
         WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

# ---------------------------------------------------------------------------
# SIMP-14：PDF 像素面直出（page_rgba / image_size_hint）守卫 —— 墨迹区间 + 同口径尺寸。
# ---------------------------------------------------------------------------
add_executable(test_pdf_pixel_path
    tests/unit/test_pdf_pixel_path.cpp
)
target_link_libraries(test_pdf_pixel_path PRIVATE core)
target_include_directories(test_pdf_pixel_path PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${STB_INCLUDE_DIR}    # 导出 PNG 与像素面直出的逐通道对照要解 PNG
)
target_compile_features(test_pdf_pixel_path PRIVATE cxx_std_17)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll")
    add_custom_command(TARGET test_pdf_pixel_path POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll"
                "$<TARGET_FILE_DIR:test_pdf_pixel_path>/pdfium.dll"
        COMMENT "Deploy pdfium.dll beside test_pdf_pixel_path")
endif()
add_test(NAME pdf_pixel_path COMMAND test_pdf_pixel_path
         WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

# ---------------------------------------------------------------------------
# SIMP-122：自研 PDF 解析库（namespace pdfdoc，src/Book/PDF*.h/.cpp）
#   pdf_base        —— M0 基座：PDFCache 字节上限 LRU + 夹具生成器自检
#   pdf_standalone  —— 库可独立抽出：静态扫描不得依赖项目内模块/全局配置
# ---------------------------------------------------------------------------
add_executable(test_pdf_base tests/unit/test_pdf_base.cpp)
target_link_libraries(test_pdf_base PRIVATE core)
target_compile_features(test_pdf_base PRIVATE cxx_std_17)
target_include_directories(test_pdf_base PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_base COMMAND test_pdf_base ${SR_TESTDATA_DIR} ${CMAKE_BINARY_DIR}/testdata-gen)

add_executable(test_pdf_standalone tests/unit/test_pdf_standalone.cpp)
target_link_libraries(test_pdf_standalone PRIVATE core)
target_compile_features(test_pdf_standalone PRIVATE cxx_std_17)
add_test(NAME pdf_standalone COMMAND test_pdf_standalone
         ${CMAKE_CURRENT_SOURCE_DIR}/src/Book ${CMAKE_BINARY_DIR}/testdata-gen)

add_executable(test_pdf_objects tests/unit/test_pdf_objects.cpp)
target_link_libraries(test_pdf_objects PRIVATE core)
target_compile_features(test_pdf_objects PRIVATE cxx_std_17)
target_include_directories(test_pdf_objects PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_objects COMMAND test_pdf_objects)

add_executable(test_pdf_doc tests/unit/test_pdf_doc.cpp)
target_link_libraries(test_pdf_doc PRIVATE core)
target_compile_features(test_pdf_doc PRIVATE cxx_std_17)
target_include_directories(test_pdf_doc PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_doc COMMAND test_pdf_doc)

add_executable(test_pdf_text tests/unit/test_pdf_text.cpp)
target_link_libraries(test_pdf_text PRIVATE core)
target_compile_features(test_pdf_text PRIVATE cxx_std_17)
target_include_directories(test_pdf_text PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_text COMMAND test_pdf_text)

add_executable(test_pdf_raster tests/unit/test_pdf_raster.cpp)
target_link_libraries(test_pdf_raster PRIVATE core)
target_compile_features(test_pdf_raster PRIVATE cxx_std_17)
target_include_directories(test_pdf_raster PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_raster COMMAND test_pdf_raster)

add_executable(test_pdf_integration tests/unit/test_pdf_integration.cpp)
target_link_libraries(test_pdf_integration PRIVATE core)
target_compile_features(test_pdf_integration PRIVATE cxx_std_17)
target_include_directories(test_pdf_integration PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_integration COMMAND test_pdf_integration ${CMAKE_BINARY_DIR}/testdata-gen)

add_executable(test_pdf_crypt tests/unit/test_pdf_crypt.cpp)
target_link_libraries(test_pdf_crypt PRIVATE core)
target_compile_features(test_pdf_crypt PRIVATE cxx_std_17)
target_include_directories(test_pdf_crypt PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_crypt COMMAND test_pdf_crypt)

add_executable(test_pdf_repair tests/unit/test_pdf_repair.cpp)
target_link_libraries(test_pdf_repair PRIVATE core)
target_compile_features(test_pdf_repair PRIVATE cxx_std_17)
target_include_directories(test_pdf_repair PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_repair COMMAND test_pdf_repair)

add_executable(test_pdf_vertical tests/unit/test_pdf_vertical.cpp)
target_link_libraries(test_pdf_vertical PRIVATE core)
target_compile_features(test_pdf_vertical PRIVATE cxx_std_17)
target_include_directories(test_pdf_vertical PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
add_test(NAME pdf_vertical COMMAND test_pdf_vertical)
