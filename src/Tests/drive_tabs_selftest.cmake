# A-1：标签编排事件注入自测驱动（真实 app_wx 进程 + 文件钩子，无输入注入）。
# 用法：
#   -DAPP=<app_wx 可执行文件> -DDIR=<隔离设置目录>
#   -DBOOK_A=<书 A 路径> -DBOOK_B=<书 B 路径> [-DBOOK_C=<带脚本书路径>]
# 行为：建隔离目录并写钩子文件（2~3 行书路径），以 SR_SETTINGS_DIR 隔离 +
#       SR_TRACE=open 启动 app；应用内自测跑完自行退出。随后断言：
#       1) 结果文件末行 PASS（逐项检查全通过）；
#       2) sr_open_trace.txt 中去重后的开书代际恰为 2（无 BOOK_C）/3（含 C），
#          切标签未触发重新开书。
# 失败时把结果文件/追踪尾部打到 stderr，便于定位。

if(NOT APP OR NOT DIR OR NOT BOOK_A OR NOT BOOK_B)
    message(FATAL_ERROR "drive_tabs_selftest: APP/DIR/BOOK_A/BOOK_B 必填")
endif()

file(REMOVE_RECURSE "${DIR}")
file(MAKE_DIRECTORY "${DIR}")
if(BOOK_C)
    file(WRITE "${DIR}/sr_test_tabs_selftest.txt" "${BOOK_A}\n${BOOK_B}\n${BOOK_C}\n")
else()
    file(WRITE "${DIR}/sr_test_tabs_selftest.txt" "${BOOK_A}\n${BOOK_B}\n")
endif()

set(ENV{SR_SETTINGS_DIR} "${DIR}/")
set(ENV{SR_ENABLE_TEST_HOOKS} "1")
set(ENV{SR_TRACE} "open")

execute_process(
    COMMAND "${APP}"
    WORKING_DIRECTORY "${DIR}"
    TIMEOUT 240
    RESULT_VARIABLE _run_result
    OUTPUT_VARIABLE _stdout
    ERROR_VARIABLE _stderr
)

set(_result_file "${DIR}/sr_tabs_selftest_result.txt")
if(NOT EXISTS "${_result_file}")
    message(FATAL_ERROR "缺少自测结果文件: ${_result_file}\n"
                        "app 退出码: ${_run_result}\nstderr:\n${_stderr}")
endif()

file(STRINGS "${_result_file}" _lines)
list(LENGTH _lines _n)
if(_n LESS 2)
    message(FATAL_ERROR "结果文件行数不足（${_n} 行）: ${_result_file}")
endif()
math(EXPR _last "${_n} - 1")
list(GET _lines ${_last} _verdict)
list(JOIN _lines "\n  " _dump)
message(STATUS "自测结果:\n  ${_dump}")

if(NOT _run_result EQUAL 0)
    message(FATAL_ERROR "app 退出码 ${_run_result}\nstderr 尾部:\n${_stderr}")
endif()
if(NOT _verdict STREQUAL "PASS")
    message(FATAL_ERROR "自测未全通过（末行: ${_verdict}）")
endif()

# 开书代际校验：open_book 每次递增 generation，A/B（及可选 C）各一次；
# 事件注入的切标签/关标签不得产生新代际（否则说明退化为全量重开）。
if(BOOK_C)
    set(_expect_opens 3)
else()
    set(_expect_opens 2)
endif()
set(_trace "${DIR}/sr_open_trace.txt")
if(NOT EXISTS "${_trace}")
    message(FATAL_ERROR "缺少开书追踪文件: ${_trace}")
endif()
file(STRINGS "${_trace}" _trace_lines REGEX "^\\[open#")
set(_gens "")
foreach(_l IN LISTS _trace_lines)
    string(REGEX MATCH "^\\[open#([0-9]+)\\]" _m "${_l}")
    set(_g "${CMAKE_MATCH_1}")
    list(FIND _gens "${_g}" _found)
    if(_found EQUAL -1)
        list(APPEND _gens "${_g}")
    endif()
endforeach()
list(LENGTH _gens _open_count)
message(STATUS "开书代际: ${_gens} (count=${_open_count})")
if(NOT _open_count EQUAL _expect_opens)
    file(STRINGS "${_trace}" _tail)
    list(LENGTH _tail _tn)
    message(FATAL_ERROR "期望恰 ${_expect_opens} 次开书，实际 ${_open_count} 次\n追踪行数=${_tn}")
endif()
