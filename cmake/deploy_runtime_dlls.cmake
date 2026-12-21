# deploy_runtime_dlls.cmake —— 构建期运行时 DLL 依赖闭包部署（cmake -P 脚本）
#
# 由 app_wx 的 POST_BUILD 与 sr_deploy_runtime(ALL) 目标调用。
# 用法（所有 -D 值均可带或不带引号；脚本会剥除 MSBuild 可能带入的字面引号）：
#   cmake -P deploy_runtime_dlls.cmake
#     -DOUT_DIR=<exe 输出目录>
#     -DVCPKG_INSTALLED_DIR=<vcpkg installed 目录>   # 与 VCPKG_TARGET_TRIPLET 一起推导 bin
#     [-DVCPKG_TARGET_TRIPLET=x64-windows]
#     [-DVCPKG_BIN_DIRS=<dir1,dir2,...>]             # 可选，显式搜索目录（逗号/分号分隔，优先）
#     -DPDFIUM_DLL=<pdfium.dll 绝对路径>              # 显式运行期 LoadLibrary 依赖（不在 PE 导入表）
#     [-DMSVC_CRT_DIR=<.../Microsoft.VC142.CRT>]     # MSVC 运行库目录（随包分发；见下方说明）
#     [-DMSVC_CRT_DLLS=vcruntime140.dll;vcruntime140_1.dll;msvcp140.dll]
#     [-DDUMPBIN_DIR=<dumpbin.exe 所在目录>]
#     [-DEXE_GLOB=*.exe]
#     [-DCONFIG=Release]
#
# 设计要点：
#  - file(GET_RUNTIME_DEPENDENCIES) 递归解析 OUT_DIR 下全部 EXE 及其传递 DLL 的导入表，
#    只拷贝真实依赖闭包，替代旧的 glob 整个 vcpkg bin/*.dll（约 114 个，含大量无关库）。
#  - 来源分类：解析路径位于 vcpkg bin 目录 -> 拷贝；位于 OUT_DIR -> 已就位；
#    其余（C:\Windows\System32 等系统 DLL，含 kernel32/user32/系统 icu）-> 目标机自带，跳过。
#  - pdfium.dll 由 src/Platform/DynamicLibWin32.cpp 的 LoadLibraryExW 运行期加载，
#    不在 PE 导入表，必须显式拷贝。
#  - MSVC 运行库（vcruntime140/vcruntime140_1/msvcp140）在 PE 导入表里，但解析结果落在
#    System32 或 VS 工具目录 → 被归类成「系统 DLL」跳过。便携包的契约是「不赌目标机装了
#    VC++ 运行库」（20261215 包自带这三个），所以从 -DMSVC_CRT_DIR 显式拷；目录缺失只报警
#    不失败（合规断链由 cmake/deploy_licenses.cmake 与打包脚本的断言兜底）。
#  - software 后端：app_wx.exe 不链接 skia，闭包自然不含 skia/icu；
#    skia 后端：app_wx.exe 链接 skia，闭包自动包含 skia/skparagraph/skshaper/skunicode_*
#    及其 icu 依赖。同一脚本对两种后端均正确，无需硬编码后端清单。

cmake_minimum_required(VERSION 3.20)

# 剥除 -D 值两端可能被 MSBuild/生成器带入的字面双引号（脚本模式下 -D 解析不总是去引号）。
macro(_sr_strip_quotes _var)
    if(DEFINED ${_var})
        string(REGEX REPLACE "^\"(.*)\"$" "\\1" ${_var} "${${_var}}")
    endif()
endmacro()
_sr_strip_quotes(OUT_DIR)
_sr_strip_quotes(PDFIUM_DLL)
_sr_strip_quotes(DUMPBIN_DIR)
_sr_strip_quotes(VCPKG_INSTALLED_DIR)
_sr_strip_quotes(VCPKG_TARGET_TRIPLET)
_sr_strip_quotes(VCPKG_BIN_DIRS)
_sr_strip_quotes(EXE_GLOB)
_sr_strip_quotes(MSVC_CRT_DIR)
_sr_strip_quotes(MSVC_CRT_DLLS)

if(NOT MSVC_CRT_DLLS)
    set(MSVC_CRT_DLLS "vcruntime140.dll;vcruntime140_1.dll;msvcp140.dll")
endif()
string(REPLACE "," ";" MSVC_CRT_DLLS "${MSVC_CRT_DLLS}")

if(NOT OUT_DIR)
    message(FATAL_ERROR "deploy_runtime_dlls: OUT_DIR is required")
endif()
file(TO_CMAKE_PATH "${OUT_DIR}" OUT_DIR)
string(REGEX REPLACE "/+$" "" OUT_DIR "${OUT_DIR}")
get_filename_component(OUT_DIR "${OUT_DIR}" ABSOLUTE)

# 同一构建里本脚本会被调用两次：app_wx 的 POST_BUILD 与 sr_deploy_runtime(ALL) 目标。
# /m:N 下两者可能并发——一个正用 file(GET_RUNTIME_DEPENDENCIES) 扫 92 个 exe，另一个
# 同时在往同一目录拷 DLL，实测会以 MSB3073 失败（本仓库复现两次，且两度被误判成磁盘/代码
# 问题）。这里用进程级文件锁把两次调用串行化：后到者等待，不跳过、不改语义。
file(LOCK "${OUT_DIR}/.sr_deploy.lock" GUARD PROCESS TIMEOUT 600 RESULT_VARIABLE _sr_lock_rc)
if(NOT _sr_lock_rc EQUAL 0)
    message(WARNING "sr_deploy: 等待部署锁超时（rc=${_sr_lock_rc}），继续执行")
endif()

# 脚本模式下 CMake 不自动加载 VS 编译器环境；把 dumpbin 目录加入 PATH 供依赖解析使用。
if(DUMPBIN_DIR AND EXISTS "${DUMPBIN_DIR}")
    file(TO_CMAKE_PATH "${DUMPBIN_DIR}" DUMPBIN_DIR)
    set(ENV{PATH} "${DUMPBIN_DIR};$ENV{PATH}")
endif()

# ---- MSVC 运行库：显式随包（不经 PE 闭包分类，见文件头说明）----
set(_sr_msvc_names "")
macro(_sr_deploy_msvc_crt)
    set(_sr_msvc_names "")
    if(NOT MSVC_CRT_DIR)
        message(STATUS "SR_DEPLOY_MSVC_SKIP 未提供 MSVC_CRT_DIR（运行库按目标机系统依赖处理）")
        return()
    endif()
    file(TO_CMAKE_PATH "${MSVC_CRT_DIR}" _sr_crt_dir)
    string(REGEX REPLACE "/+$" "" _sr_crt_dir "${_sr_crt_dir}")
    if(NOT IS_DIRECTORY "${_sr_crt_dir}")
        message(WARNING "SR_DEPLOY_MSVC_SKIP 目录不存在: ${_sr_crt_dir}")
        return()
    endif()
    foreach(_sr_crt IN LISTS MSVC_CRT_DLLS)
        if(NOT EXISTS "${_sr_crt_dir}/${_sr_crt}")
            message(WARNING "SR_DEPLOY_MSVC_MISSING ${_sr_crt} 不在 ${_sr_crt_dir}")
            continue()
        endif()
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_sr_crt_dir}/${_sr_crt}" "${OUT_DIR}/${_sr_crt}"
            RESULT_VARIABLE _sr_crt_rc)
        if(_sr_crt_rc EQUAL 0)
            list(APPEND _sr_msvc_names "${_sr_crt}")
        else()
            message(WARNING "SR_DEPLOY_MSVC_COPY_FAIL ${_sr_crt} rc=${_sr_crt_rc}")
        endif()
    endforeach()
    if(_sr_msvc_names)
        message(STATUS "SR_DEPLOY_MSVC ${_sr_msvc_names}")
    else()
        message(WARNING "SR_DEPLOY_MSVC_EMPTY 一个运行库都没拷到（${_sr_crt_dir}）")
    endif()
endmacro()

if(NOT EXE_GLOB)
    set(EXE_GLOB "*.exe")
endif()
file(GLOB _sr_exes LIST_DIRECTORIES false "${OUT_DIR}/${EXE_GLOB}")
if(NOT _sr_exes)
    message(WARNING "deploy_runtime_dlls: no ${EXE_GLOB} matched under ${OUT_DIR}")
    return()
endif()

# ---- 导入表指纹缓存 ----
# 每次构建都跑 file(GET_RUNTIME_DEPENDENCIES) 会为 200+ 个系统 DLL 反复起 dumpbin：本机
# 实测一次 140 s（构建日志 Exec 139 796 ms），而结果常常是 copied=0（一个文件都不拷）。
# 依赖闭包的真实输入是「每个 exe 的导入表」+ 本脚本自身，因此做两级缓存：
#   ① 每个 exe 记 (size, mtime, 导入表哈希)：size+mtime 没变就复用旧哈希，**不起 dumpbin**；
#   ② 合并键 = SHA256(脚本哈希 + 各 exe 的导入表哈希)：与缓存一致就只按清单补齐缺失 DLL。
# 不用 exe mtime 直接当判据：增量构建里 exe 会因重链接变 mtime，但导入表常常没变。
set(_sr_cache_file "${OUT_DIR}/.sr_deploy_cache.txt")
set(_sr_script_hash "")
file(SHA256 "${CMAKE_CURRENT_LIST_FILE}" _sr_script_hash)

set(_sr_can_key OFF)
if(DUMPBIN_DIR AND EXISTS "${DUMPBIN_DIR}/dumpbin.exe")
    set(_sr_can_key ON)
endif()

# 读缓存：_sr_cache_key / _sr_cache_exes(<name> <size> <mtime> <hash>) / _sr_cache_dlls(<name>|<src>)
set(_sr_cache_key "")
set(_sr_cache_exes "")
set(_sr_cache_dlls "")
if(EXISTS "${_sr_cache_file}")
    file(STRINGS "${_sr_cache_file}" _sr_cache_lines)
    foreach(_line IN LISTS _sr_cache_lines)
        if(_line MATCHES "^key=([0-9a-f]+)$")
            set(_sr_cache_key "${CMAKE_MATCH_1}")
        elseif(_line MATCHES "^exe=(.+)$")
            list(APPEND _sr_cache_exes "${CMAKE_MATCH_1}")
        elseif(_line MATCHES "^dll=(.+)$")
            list(APPEND _sr_cache_dlls "${CMAKE_MATCH_1}")
        endif()
    endforeach()
endif()

set(_sr_key_source "${_sr_script_hash}\n")
set(_sr_new_exes "")
if(_sr_can_key)
    foreach(_sr_exe IN LISTS _sr_exes)
        get_filename_component(_sr_exe_name "${_sr_exe}" NAME)
        file(SIZE "${_sr_exe}" _sr_exe_size)
        file(TIMESTAMP "${_sr_exe}" _sr_exe_time "%Y%m%d%H%M%S")
        set(_sr_exe_hash "")
        foreach(_entry IN LISTS _sr_cache_exes)
            if(_entry MATCHES "^${_sr_exe_name} ${_sr_exe_size} ${_sr_exe_time} ([0-9a-f]+)$")
                set(_sr_exe_hash "${CMAKE_MATCH_1}")
                break()
            endif()
        endforeach()
        if(_sr_exe_hash STREQUAL "")
            execute_process(
                COMMAND "${DUMPBIN_DIR}/dumpbin.exe" /nologo /dependents "${_sr_exe}"
                OUTPUT_VARIABLE _sr_dep_out ERROR_QUIET RESULT_VARIABLE _sr_dep_rc)
            if(NOT _sr_dep_rc EQUAL 0)
                set(_sr_can_key OFF)
                break()
            endif()
            string(SHA256 _sr_exe_hash "${_sr_dep_out}")
        endif()
        list(APPEND _sr_new_exes "${_sr_exe_name} ${_sr_exe_size} ${_sr_exe_time} ${_sr_exe_hash}")
        string(APPEND _sr_key_source "${_sr_exe_name}:${_sr_exe_hash}\n")
    endforeach()
endif()

set(_sr_key "")
set(_sr_cache_hit OFF)
if(_sr_can_key AND NOT _sr_can_key STREQUAL "OFF")
    string(SHA256 _sr_key "${_sr_key_source}")
    if(_sr_cache_key STREQUAL _sr_key AND _sr_cache_dlls)
        # 指纹一致：闭包必然与上次相同，只按清单补齐缺失/过期的 DLL（毫秒级）。
        set(_sr_need_full OFF)
        set(_sr_restored 0)
        set(_sr_checked 0)
        foreach(_line IN LISTS _sr_cache_dlls)
            string(FIND "${_line}" "|" _sr_sep)
            if(_sr_sep EQUAL -1)
                continue()
            endif()
            string(SUBSTRING "${_line}" 0 ${_sr_sep} _sr_name)
            math(EXPR _sr_src_off "${_sr_sep}+1")
            string(SUBSTRING "${_line}" ${_sr_src_off} -1 _sr_src)
            math(EXPR _sr_checked "${_sr_checked}+1")
            if(_sr_src STREQUAL "@present")
                if(NOT EXISTS "${OUT_DIR}/${_sr_name}")
                    # 曾在输出目录、现在被人删了：缓存不足以还原，退回完整解析。
                    set(_sr_need_full ON)
                endif()
            elseif(_sr_src STREQUAL "@pdfium")
                # 显式 LoadLibrary 依赖，下面统一处理。
            elseif(_sr_src STREQUAL "@msvc")
                # 显式随包的 MSVC 运行库，同在下面统一处理；只校验是否还在。
                if(NOT EXISTS "${OUT_DIR}/${_sr_name}")
                    set(_sr_need_full ON)
                endif()
            else()
                # 源与目标大小一致就跳过 copy_if_different：它要起一个子进程，
                # 19 个 DLL 各起一次在这台机上要好几秒（命中路径必须廉价）。
                set(_sr_same OFF)
                if(EXISTS "${OUT_DIR}/${_sr_name}")
                    file(SIZE "${_sr_src}" _sr_src_size)
                    file(SIZE "${OUT_DIR}/${_sr_name}" _sr_dst_size)
                    if(_sr_src_size EQUAL _sr_dst_size)
                        set(_sr_same ON)
                    endif()
                endif()
                if(_sr_same)
                    math(EXPR _sr_restored "${_sr_restored}+1")
                else()
                    execute_process(
                        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_sr_src}" "${OUT_DIR}/${_sr_name}"
                        RESULT_VARIABLE _sr_rc)
                    if(NOT _sr_rc EQUAL 0)
                        set(_sr_need_full ON)
                    else()
                        math(EXPR _sr_restored "${_sr_restored}+1")
                    endif()
                endif()
            endif()
        endforeach()
        if(NOT _sr_need_full)
            set(_sr_cache_hit ON)
        else()
            message(STATUS "deploy_runtime_dlls: 缓存不足以还原（输出目录有 DLL 缺失），重算依赖闭包")
        endif()
    endif()
endif()

if(_sr_cache_hit)
    if(PDFIUM_DLL AND EXISTS "${PDFIUM_DLL}")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PDFIUM_DLL}" "${OUT_DIR}/pdfium.dll"
            RESULT_VARIABLE _sr_pdf_rc)
    endif()
    _sr_deploy_msvc_crt()
    list(LENGTH _sr_exes _sr_exe_count)
    list(LENGTH _sr_cache_dlls _sr_dll_count)
    message(STATUS "SR_DEPLOY_CACHE_HIT exes=${_sr_exe_count} dlls_verified=${_sr_dll_count} key=${_sr_key}")
    return()
endif()

# ---- vcpkg 搜索根（可再分发第三方 DLL 来源）----
# 优先使用显式 VCPKG_BIN_DIRS（逗号或分号分隔）；否则由 INSTALLED_DIR + TRIPLET 推导，
# 主 triplet 优先、x64-windows 兜底（skia 树主 triplet=x64-windows-rel，会同时带上 x64-windows）。
# 去重并保持顺序：主 triplet 在前（Windows 解析器按 DIRECTORIES 顺序优先命中），兜底在后。
set(_sr_vcpkg_roots "")
if(VCPKG_BIN_DIRS)
    string(REPLACE "," ";" VCPKG_BIN_DIRS "${VCPKG_BIN_DIRS}")
    foreach(_d IN LISTS VCPKG_BIN_DIRS)
        string(STRIP "${_d}" _d)
        if(_d AND IS_DIRECTORY "${_d}")
            file(TO_CMAKE_PATH "${_d}" _d)
            string(REGEX REPLACE "/+$" "" _d "${_d}")
            list(APPEND _sr_vcpkg_roots "${_d}")
        endif()
    endforeach()
elseif(VCPKG_INSTALLED_DIR)
    file(TO_CMAKE_PATH "${VCPKG_INSTALLED_DIR}" VCPKG_INSTALLED_DIR)
    if(NOT VCPKG_TARGET_TRIPLET)
        set(VCPKG_TARGET_TRIPLET "x64-windows")
    endif()
    set(_sr_triplets "${VCPKG_TARGET_TRIPLET}" "x64-windows")
    list(REMOVE_DUPLICATES _sr_triplets)
    foreach(_t IN LISTS _sr_triplets)
        set(_bin "${VCPKG_INSTALLED_DIR}/${_t}/bin")
        if(IS_DIRECTORY "${_bin}")
            file(TO_CMAKE_PATH "${_bin}" _bin)
            list(APPEND _sr_vcpkg_roots "${_bin}")
        endif()
        # Debug build: also search debug/bin for debug-named DLLs (e.g., freetyped.dll)
        if(CONFIG STREQUAL "Debug")
            set(_debug_bin "${VCPKG_INSTALLED_DIR}/${_t}/debug/bin")
            if(IS_DIRECTORY "${_debug_bin}")
                file(TO_CMAKE_PATH "${_debug_bin}" _debug_bin)
                list(APPEND _sr_vcpkg_roots "${_debug_bin}")
            endif()
        endif()
    endforeach()
endif()
list(REMOVE_DUPLICATES _sr_vcpkg_roots)

# 依赖解析的额外搜索目录仅放 vcpkg bin 根。EXE 同目录（OUT_DIR）由 Windows 解析器按
# “依赖文件同目录优先”自动搜索（file(GET_RUNTIME_DEPENDENCIES) Windows 规则第 3 步），
# 无需显式加入；显式加入反而会在 vcpkg applocal.ps1 已把 DLL 拷入 OUT_DIR 时，与 vcpkg 根
# 形成“同名 DLL 位于多个目录”的冲突而致命（混合 triplet skia 树实测 jpeg62.dll 即如此）。
# OUT_DIR 仍作为拷贝目标与来源分类前缀（见下方分类循环）。
set(_sr_search_dirs "")
foreach(_root IN LISTS _sr_vcpkg_roots)
    list(APPEND _sr_search_dirs "${_root}")
endforeach()
list(REMOVE_DUPLICATES _sr_search_dirs)

# CONFLICTING_DEPENDENCIES_PREFIX：同名 DLL 出现在多个搜索目录时只记录到
# _sr_conflict_FILENAMES / _sr_conflict_<name>，不致命；RESOLVED 仍按 Windows 顺序给出选定路径。
file(GET_RUNTIME_DEPENDENCIES
    EXECUTABLES ${_sr_exes}
    RESOLVED_DEPENDENCIES_VAR _sr_resolved
    UNRESOLVED_DEPENDENCIES_VAR _sr_unresolved
    CONFLICTING_DEPENDENCIES_PREFIX _sr_conflict
    DIRECTORIES ${_sr_search_dirs}
)

if(DEFINED _sr_conflict_FILENAMES)
    list(LENGTH _sr_conflict_FILENAMES _sr_conflict_n)
    message(STATUS "SR_DEPLOY_CONFLICTS ${_sr_conflict_n} name(s) in multiple search dirs (non-fatal; Windows order wins): ${_sr_conflict_FILENAMES}")
    foreach(_cn IN LISTS _sr_conflict_FILENAMES)
        message(STATUS "  conflict[${_cn}]: ${_sr_conflict_${_cn}}")
    endforeach()
endif()

# ---- 来源分类与拷贝 ----
set(_sr_copied 0)
set(_sr_present 0)
set(_sr_skipped_system 0)
set(_sr_names "")
set(_sr_cache_entries "")
foreach(_dll IN LISTS _sr_resolved)
    file(TO_CMAKE_PATH "${_dll}" _dll)
    get_filename_component(_name "${_dll}" NAME)
    set(_sr_from_vcpkg OFF)
    foreach(_root IN LISTS _sr_vcpkg_roots)
        string(FIND "${_dll}" "${_root}/" _sr_idx)
        if(_sr_idx EQUAL 0)
            set(_sr_from_vcpkg ON)
        endif()
    endforeach()
    if(_sr_from_vcpkg)
        list(APPEND _sr_names "${_name}")
        list(APPEND _sr_cache_entries "${_name}|${_dll}")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_dll}" "${OUT_DIR}/${_name}"
            RESULT_VARIABLE _sr_rc)
        if(_sr_rc EQUAL 0)
            math(EXPR _sr_copied "${_sr_copied}+1")
        else()
            message(WARNING "deploy_runtime_dlls: copy failed: ${_dll}")
        endif()
    else()
        string(FIND "${_dll}" "${OUT_DIR}/" _sr_out_idx)
        if(_sr_out_idx EQUAL 0)
            # 已在输出目录（上一轮部署），无需重复拷贝。
            list(APPEND _sr_names "${_name}")
            list(APPEND _sr_cache_entries "${_name}|@present")
            math(EXPR _sr_present "${_sr_present}+1")
        else()
            # Windows 系统 DLL（System32 等），目标机自带，不拷贝。
            math(EXPR _sr_skipped_system "${_sr_skipped_system}+1")
        endif()
    endif()
endforeach()

# 显式运行期 LoadLibrary 依赖（不在 PE 导入表）：pdfium.dll。
if(PDFIUM_DLL)
    file(TO_CMAKE_PATH "${PDFIUM_DLL}" PDFIUM_DLL)
    if(EXISTS "${PDFIUM_DLL}")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PDFIUM_DLL}" "${OUT_DIR}/pdfium.dll"
            RESULT_VARIABLE _sr_pdf_rc)
        if(_sr_pdf_rc EQUAL 0)
            list(APPEND _sr_names "pdfium.dll")
        endif()
    else()
        message(WARNING "deploy_runtime_dlls: PDFIUM_DLL not found: ${PDFIUM_DLL}（PDF 不可用；"
                        "配置期应已 FATAL_ERROR，这里是二道防线）")
    endif()
else()
    message(STATUS "deploy_runtime_dlls: PDF 未启用（SR_SKIP_PDF），不部署 pdfium.dll")
endif()

# MSVC 运行库（显式随包）：拷完并入 _sr_names 与缓存清单。
_sr_deploy_msvc_crt()
foreach(_sr_crt IN LISTS _sr_msvc_names)
    list(APPEND _sr_names "${_sr_crt}")
    list(APPEND _sr_cache_entries "${_sr_crt}|@msvc")
endforeach()

list(SORT _sr_names)
list(REMOVE_DUPLICATES _sr_names)
if(_sr_can_key AND _sr_key STREQUAL "")
    # 上一段算键时中途退出（dumpbin 失败），不写缓存。
    message(STATUS "SR_DEPLOY_CACHE_SKIP 无导入表指纹")
elseif(_sr_can_key)
    set(_sr_cache_out "key=${_sr_key}\n")
    foreach(_entry IN LISTS _sr_new_exes)
        string(APPEND _sr_cache_out "exe=${_entry}\n")
    endforeach()
    foreach(_entry IN LISTS _sr_cache_entries)
        string(APPEND _sr_cache_out "dll=${_entry}\n")
    endforeach()
    string(APPEND _sr_cache_out "dll=pdfium.dll|@pdfium\n")
    file(WRITE "${_sr_cache_file}" "${_sr_cache_out}")
    message(STATUS "SR_DEPLOY_CACHE_WRITE key=${_sr_key}")
endif()
list(LENGTH _sr_exes _sr_exe_count)
list(LENGTH _sr_unresolved _sr_unresolved_count)
message(STATUS "SR_DEPLOY exes=${_sr_exe_count} copied=${_sr_copied} present=${_sr_present} skipped_system=${_sr_skipped_system} unique_dlls=${_sr_names}")
message(STATUS "SR_DEPLOY_DLLS ${_sr_names}")
message(STATUS "SR_DEPLOY_UNRESOLVED_COUNT ${_sr_unresolved_count} (api-ms/ext-ms are system API sets, expected)")
