# deploy_licenses.cmake —— 许可证与第三方声明随构建产物落盘（cmake -P 脚本）
#
# 用法：
#   cmake -P deploy_licenses.cmake -DOUT_DIR=<exe 输出目录> -DSRC_DIR=<仓库根>
#
# 产物布局（与 cmake/package_portable.ps1 的断言约定一致）：
#   <OUT_DIR>/LICENSE                             项目 MIT 全文
#   <OUT_DIR>/NOTICE                              第三方清单（含 FreeType 强制致谢串）
#   <OUT_DIR>/licenses/*.txt                      第三方许可证全文（22 份起）
#   <OUT_DIR>/licenses/LICENSE-STIX.txt           随字体分发的 STIX 许可
#   <OUT_DIR>/licenses/pdfium-third-party/*.txt   pdfium 捆绑件声明（18 份）
#
# 为什么放在构建期：便携包里长期没有 LICENSE/NOTICE（20261215 包 61 条目实测，
# 唯一带 LICENSE 字样的是 fonts/LICENSE-STIX.txt）。打包是手工步骤，靠人记得拷
# 等于没有机制；声明必须成为构建产物的固有部分，打包脚本才有东西可断言。
#
# 本脚本只做「拷 + 校验」，不改任何源文件；校验失败一律 FATAL_ERROR（宁可构建红，
# 也不要一个看起来合规、实际缺声明的包）。

cmake_minimum_required(VERSION 3.20)

macro(_sr_strip_quotes _var)
    if(DEFINED ${_var})
        string(REGEX REPLACE "^\"(.*)\"$" "\\1" ${_var} "${${_var}}")
    endif()
endmacro()
_sr_strip_quotes(OUT_DIR)
_sr_strip_quotes(SRC_DIR)

if(NOT OUT_DIR)
    message(FATAL_ERROR "deploy_licenses: OUT_DIR is required")
endif()
if(NOT SRC_DIR)
    message(FATAL_ERROR "deploy_licenses: SRC_DIR is required")
endif()
file(TO_CMAKE_PATH "${OUT_DIR}" OUT_DIR)
file(TO_CMAKE_PATH "${SRC_DIR}" SRC_DIR)
string(REGEX REPLACE "/+$" "" OUT_DIR "${OUT_DIR}")
string(REGEX REPLACE "/+$" "" SRC_DIR "${SRC_DIR}")

# ---- 输入校验（缺文件在构建期就红，不留到打包期）----
foreach(_req "LICENSE" "NOTICE" "third_party/licenses" "third_party/stix/LICENSE-STIX.txt" "third_party/pdfium/licenses")
    if(NOT EXISTS "${SRC_DIR}/${_req}")
        message(FATAL_ERROR "deploy_licenses: 缺少 ${_req}（仓库根=${SRC_DIR}）")
    endif()
endforeach()

# ---- 拷贝 ----
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${SRC_DIR}/LICENSE" "${OUT_DIR}/LICENSE"
    RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "deploy_licenses: 拷贝 LICENSE 失败（rc=${_rc}）")
endif()
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${SRC_DIR}/NOTICE" "${OUT_DIR}/NOTICE"
    RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "deploy_licenses: 拷贝 NOTICE 失败（rc=${_rc}）")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${SRC_DIR}/third_party/licenses" "${OUT_DIR}/licenses"
    RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "deploy_licenses: 拷贝 third_party/licenses 失败（rc=${_rc}）")
endif()
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${SRC_DIR}/third_party/stix/LICENSE-STIX.txt" "${OUT_DIR}/licenses/LICENSE-STIX.txt"
    RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "deploy_licenses: 拷贝 LICENSE-STIX.txt 失败（rc=${_rc}）")
endif()

# pdfium 捆绑件：成套复制，保持 pdfium 自己 licenses/ 的原始文件名。
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${SRC_DIR}/third_party/pdfium/licenses" "${OUT_DIR}/licenses/pdfium-third-party"
    RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "deploy_licenses: 拷贝 pdfium/licenses 失败（rc=${_rc}）")
endif()

# ---- 校验：拷完必须真的在，且数量不低于下限 ----
file(GLOB _sr_lic_files "${OUT_DIR}/licenses/*.txt")
list(LENGTH _sr_lic_files _sr_lic_count)
if(_sr_lic_count LESS 22)
    message(FATAL_ERROR "deploy_licenses: licenses/ 只有 ${_sr_lic_count} 份，少于 22 份下限")
endif()
# pdfium 的 licenses/ 里不全是 .txt（libjpeg_turbo.ijg、libjpeg_turbo.md），按「任意扩展名」计数。
file(GLOB _sr_pdf_files LIST_DIRECTORIES false "${OUT_DIR}/licenses/pdfium-third-party/*")
list(LENGTH _sr_pdf_files _sr_pdf_count)
if(_sr_pdf_count LESS 18)
    message(FATAL_ERROR "deploy_licenses: pdfium-third-party 只有 ${_sr_pdf_count} 份，少于 18 份下限")
endif()

file(SIZE "${OUT_DIR}/LICENSE" _sr_license_size)
file(SIZE "${OUT_DIR}/NOTICE" _sr_notice_size)
if(_sr_license_size LESS 1000 OR _sr_notice_size LESS 1000)
    message(FATAL_ERROR "deploy_licenses: LICENSE(${_sr_license_size} B) 或 NOTICE(${_sr_notice_size} B) 为空/被截断")
endif()

# NOTICE 里必须留着 FreeType 的强制致谢串（FTL 要求「文档中致谢」）。
# 这里用整串匹配而不是关键字匹配：改文案时要么保留这句，要么显式改本断言。
file(READ "${OUT_DIR}/NOTICE" _sr_notice_text)
string(FIND "${_sr_notice_text}" "Portions of this software are copyright (c) 1996-2024 The FreeType Project" _sr_ftl_pos)
if(_sr_ftl_pos EQUAL -1)
    message(FATAL_ERROR "deploy_licenses: NOTICE 缺少 FreeType 强制致谢串（FTL 要求随分发的文档致谢）")
endif()

list(LENGTH _sr_lic_files _sr_lic_count)
message(STATUS "SR_LICENSES ok=1 license_bytes=${_sr_license_size} notice_bytes=${_sr_notice_size} licenses=${_sr_lic_count} pdfium=${_sr_pdf_count} out=${OUT_DIR}/licenses")
