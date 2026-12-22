# ============================================================
# cmake/pdfium.cmake —— pdfium.dll 的存在性保证（构建期取、本地缓存）
#
# pdfium 由运行期 LoadLibraryW("pdfium.dll") 动态加载，链接期零依赖；预编译 dll
# 有 7.8 MB，按用户要求不进 git 历史：仓库里只有 include/ + VERSION + LICENSE +
# PDFIUM.sha256（记录归档地址与哈希）。
#
# 本模块在配置期决定 PDF 支不支持，共三条路径：
#   ① pdfium.dll 已在 third_party/pdfium/ 且哈希与清单一致 → 直接用；
#   ② 本地缺 → 按清单下载归档（EXPECTED_HASH 校验）→ 解包 → 校验 dll 哈希 →
#      落到 third_party/pdfium/pdfium.dll；
#   ③ -DSR_SKIP_PDF=ON → 显式关闭 PDF，配置输出打 "PDF: disabled by SR_SKIP_PDF"，
#      编译期 SR_HAS_PDFIUM=0（关于页显示"PDF 支持未启用"）。
#
# 任何一步失败都 FATAL_ERROR 并把"该往哪放"写清楚 —— 历史上 asan.cmake 与部署脚本
# 用 if(EXISTS …) 静默跳过，等于 PDF 功能悄悄消失，这是队规禁止的。
#
# 产出变量（供 app_wx.cmake / deploy.cmake / asan.cmake 消费）：
#   SR_PDF_ENABLED  BOOL  是否启用 PDF
#   SR_PDFIUM_DLL   PATH  pdfium.dll 绝对路径（禁用时为空，调用方据此跳过部署）
# ============================================================

option(SR_SKIP_PDF "跳过 PDF 支持（不检查、不获取 pdfium.dll，应用内显示 PDF 未启用）" OFF)

set(SR_PDF_ENABLED OFF)
set(SR_PDFIUM_DLL "" CACHE INTERNAL "pdfium.dll 绝对路径（PDF 禁用时为空）")

if(NOT WIN32)
    # pdfium 只在 Windows 走运行期 LoadLibraryW；Linux 的 libpdfium.so 由打包脚本
    # 放到 exe 同目录（见 docs/reports/batch16-linux-l0-smoke.md），不在此校验。
    message(STATUS "PDF: 非 Windows 平台，跳过 pdfium.dll 校验")
    add_compile_definitions(SR_HAS_PDFIUM=1)
    return()
endif()

if(SR_SKIP_PDF)
    message(STATUS "PDF: disabled by SR_SKIP_PDF")
    add_compile_definitions(SR_HAS_PDFIUM=0)
    return()
endif()

set(_sr_pdf_dir "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium")
set(_sr_pdf_dll "${_sr_pdf_dir}/pdfium.dll")
set(_sr_pdf_manifest "${_sr_pdf_dir}/PDFIUM.sha256")

if(NOT EXISTS "${_sr_pdf_manifest}")
    message(FATAL_ERROR
        "缺少 ${_sr_pdf_manifest}（记录 pdfium 归档地址与哈希）。\n"
        "恢复该文件，或把 pdfium 的 dll 放到 ${_sr_pdf_dll}，"
        "或用 -DSR_SKIP_PDF=ON 显式关闭 PDF。")
endif()

file(STRINGS "${_sr_pdf_manifest}" _sr_pdf_lines REGEX "^[A-Z0-9_]+=")
foreach(_line IN LISTS _sr_pdf_lines)
    string(REGEX MATCH "^([A-Z0-9_]+)=(.*)$" _m "${_line}")
    if(CMAKE_MATCH_1 STREQUAL "VERSION")
        set(_sr_pdf_version "${CMAKE_MATCH_2}")
    elseif(CMAKE_MATCH_1 STREQUAL "ARCHIVE_URL")
        set(_sr_pdf_url "${CMAKE_MATCH_2}")
    elseif(CMAKE_MATCH_1 STREQUAL "ARCHIVE_SHA256")
        set(_sr_pdf_archive_sha "${CMAKE_MATCH_2}")
    elseif(CMAKE_MATCH_1 STREQUAL "DLL_PATH_IN_ARCHIVE")
        set(_sr_pdf_inner "${CMAKE_MATCH_2}")
    elseif(CMAKE_MATCH_1 STREQUAL "DLL_SHA256")
        set(_sr_pdf_dll_sha "${CMAKE_MATCH_2}")
    endif()
endforeach()

foreach(_need _sr_pdf_version _sr_pdf_url _sr_pdf_archive_sha _sr_pdf_inner _sr_pdf_dll_sha)
    if(NOT DEFINED ${_need} OR "${${_need}}" STREQUAL "")
        message(FATAL_ERROR "${_sr_pdf_manifest} 缺少字段 ${_need}（应为 KEY=VALUE 行）")
    endif()
endforeach()

string(TOUPPER "${_sr_pdf_dll_sha}" _sr_pdf_dll_sha)

# 失败一律先打一行机器可读的原因码（可 grep），再给可执行的修法。
# code 取 file(DOWNLOAD) 的 curl 返回码；本层判定用负数码区分（-1 本地哈希不符 / -2 归档缺件）。
# 失败一律先打一行机器可读的原因码（可 grep），再给可执行的修法。
# code 取 file(DOWNLOAD) 的 curl 返回码；本层判定用负数码区分（-1 本地哈希不符 / -2 归档缺件）。
macro(_sr_pdf_fail _why _code)
    set(_sr_pdf_offline "0")
    if(_sr_pdf_dl_msg MATCHES "resolve|Could not resolve|offline|Timeout|timed out")
        set(_sr_pdf_offline "1")
    endif()
    message(FATAL_ERROR
        "PDFIUM_FETCH_FAILED code=${_code} url=${_sr_pdf_url} cache=${_sr_pdf_cache} offline=${_sr_pdf_offline} dll_sha=want:${_sr_pdf_dll_sha}/have:${_sr_pdf_have_sha}\n"
        "PDF 支持所需的 pdfium ${_sr_pdf_version} 不可用：${_why}\n"
        "修复方式（任选其一）：\n"
        "  · 把 pdfium ${_sr_pdf_version} 的 dll 放到 ${_sr_pdf_dll}（sha256 须为 ${_sr_pdf_dll_sha}）；\n"
        "  · 或放一份归档到 ${_sr_pdf_cache}/pdfium-win-x64.tgz（sha256 ${_sr_pdf_archive_sha}），configure 会自愈；\n"
        "  · 或用 -DSR_SKIP_PDF=ON 显式关闭 PDF（应用内会显示 PDF 未启用）。")
endmacro()

if(EXISTS "${_sr_pdf_dll}")
    file(SHA256 "${_sr_pdf_dll}" _sr_pdf_have_sha)
    string(TOUPPER "${_sr_pdf_have_sha}" _sr_pdf_have_sha)
    if(NOT _sr_pdf_have_sha STREQUAL _sr_pdf_dll_sha)
        _sr_pdf_fail("本地 dll 哈希不符（现有 ${_sr_pdf_have_sha}，清单要求 ${_sr_pdf_dll_sha}）")
    endif()
    set(SR_PDF_ENABLED ON)
    message(STATUS "PDF: 使用本地 pdfium ${_sr_pdf_version}（${_sr_pdf_dll}，sha256 校验通过）")
else()
    # 本地缓存：归档只下一次，放在本构建树里（不进源码树、不进 git）。
    set(_sr_pdf_cache "${CMAKE_BINARY_DIR}/_pdfium_cache")
    set(_sr_pdf_archive "${_sr_pdf_cache}/pdfium-win-x64.tgz")
    set(_sr_pdf_extract "${_sr_pdf_cache}/x")
    file(MAKE_DIRECTORY "${_sr_pdf_cache}")

    set(_sr_pdf_need_download ON)
    if(EXISTS "${_sr_pdf_archive}")
        file(SHA256 "${_sr_pdf_archive}" _sr_archive_have)
        string(TOUPPER "${_sr_archive_have}" _sr_archive_have)
        if(_sr_archive_have STREQUAL _sr_pdf_archive_sha)
            set(_sr_pdf_need_download OFF)
            message(STATUS "PDF: 复用本地缓存归档 ${_sr_pdf_archive}")
        endif()
    endif()

    if(_sr_pdf_need_download)
        message(STATUS "PDF: 本地缺 pdfium.dll，按 ${_sr_pdf_manifest} 取回 ${_sr_pdf_url}")
        file(DOWNLOAD "${_sr_pdf_url}" "${_sr_pdf_archive}"
             EXPECTED_HASH SHA256=${_sr_pdf_archive_sha}
             SHOW_PROGRESS TIMEOUT 120
             STATUS _sr_pdf_dl_status)
        list(GET _sr_pdf_dl_status 0 _sr_pdf_dl_code)
        list(GET _sr_pdf_dl_status 1 _sr_pdf_dl_msg)
        if(NOT _sr_pdf_dl_code EQUAL 0)
            _sr_pdf_fail("下载失败（${_sr_pdf_dl_msg}）")
        endif()
    endif()

    file(ARCHIVE_EXTRACT INPUT "${_sr_pdf_archive}" DESTINATION "${_sr_pdf_extract}")
    if(NOT EXISTS "${_sr_pdf_extract}/${_sr_pdf_inner}")
        _sr_pdf_fail("归档内未找到 ${_sr_pdf_inner}")
    endif()
    file(SHA256 "${_sr_pdf_extract}/${_sr_pdf_inner}" _sr_pdf_got_sha)
    string(TOUPPER "${_sr_pdf_got_sha}" _sr_pdf_got_sha)
    if(NOT _sr_pdf_got_sha STREQUAL _sr_pdf_dll_sha)
        _sr_pdf_fail("解包出的 dll 哈希不符（得到 ${_sr_pdf_got_sha}）")
    endif()
    # 复制到源码树（3.20 没有 file(COPY_FILE)，用 configure_file COPYONLY）。
    configure_file("${_sr_pdf_extract}/${_sr_pdf_inner}" "${_sr_pdf_dll}" COPYONLY)
    set(SR_PDF_ENABLED ON)
    message(STATUS "PDF: 已取回 pdfium ${_sr_pdf_version} → ${_sr_pdf_dll}（归档与 dll 哈希均校验通过）")
endif()

if(SR_PDF_ENABLED)
    set(SR_PDFIUM_DLL "${_sr_pdf_dll}" CACHE INTERNAL "pdfium.dll 绝对路径（PDF 禁用时为空）")
    add_compile_definitions(SR_HAS_PDFIUM=1)
else()
    add_compile_definitions(SR_HAS_PDFIUM=0)
endif()
