# deploy.cmake —— 构建末尾的运行时 DLL 闭包部署（ALL 目标，依赖全部 EXE）
#
# 由顶层 CMakeLists.txt 在 tests.cmake 之后 include。
# app_wx 的 POST_BUILD 已对 app_wx.exe 做一次闭包部署（保证单独构建 app_wx 也可运行）；
# 本 ALL 目标在 app_wx 与全部测试 EXE 链接完成后，对输出目录下所有 *.exe 求依赖并集，
# 确保 CTest 各测试 exe 所需 DLL（如 lunasvg 等）也都在同一输出目录。
if(WIN32 AND SIMPLEADER_BUILD_WX)
    get_property(_sr_all_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    set(_sr_exe_targets "")
    foreach(_t IN LISTS _sr_all_targets)
        get_target_property(_type "${_t}" TYPE)
        if(_type STREQUAL "EXECUTABLE")
            list(APPEND _sr_exe_targets "${_t}")
        endif()
    endforeach()

    if(_sr_exe_targets)
        if(NOT VCPKG_INSTALLED_DIR AND CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg.cmake")
            # 兜底：vcpkg.cmake = <vcpkg>/scripts/buildsystems/vcpkg.cmake
            get_filename_component(_sr_vcpkg_root "${CMAKE_TOOLCHAIN_FILE}" DIRECTORY)
            get_filename_component(_sr_vcpkg_root "${_sr_vcpkg_root}/../.." ABSOLUTE)
            set(VCPKG_INSTALLED_DIR "${_sr_vcpkg_root}/installed")
        endif()

        get_filename_component(_sr_vc_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)

        # 与 app_wx.cmake 同一套推导：<VS>/VC/Redist/MSVC/<ver>/x64/Microsoft.VC142.CRT
        string(REGEX REPLACE "/Tools/MSVC/.*$" "" _sr_vs_vc "${CMAKE_CXX_COMPILER}")
        file(GLOB _sr_crt_dirs "${_sr_vs_vc}/Redist/MSVC/*/x64/Microsoft.VC142.CRT")
        list(SORT _sr_crt_dirs)
        list(LENGTH _sr_crt_dirs _sr_crt_n)
        if(_sr_crt_n GREATER 0)
            math(EXPR _sr_crt_last "${_sr_crt_n}-1")
            list(GET _sr_crt_dirs ${_sr_crt_last} _sr_msvc_crt_dir)
        else()
            set(_sr_msvc_crt_dir "")
        endif()

        if(SR_DEPLOY_STAMP)
            # SIMP-39：与 app_wx 的部署段共用同一个 stamp 输出（见 app_wx.cmake），
            # 免掉「ALL 构建每次都重跑闭包+许可部署」。
            add_custom_target(sr_deploy_runtime ALL DEPENDS "${SR_DEPLOY_STAMP}")
            return()
        endif()
        add_custom_target(sr_deploy_runtime ALL
            COMMAND ${CMAKE_COMMAND}
                    -DOUT_DIR="$<TARGET_FILE_DIR:app_wx>"
                    -DVCPKG_INSTALLED_DIR="${VCPKG_INSTALLED_DIR}"
                    -DVCPKG_TARGET_TRIPLET="${VCPKG_TARGET_TRIPLET}"
                    -DPDFIUM_DLL="${SR_PDFIUM_DLL}"
                    -DMSVC_CRT_DIR="${_sr_msvc_crt_dir}"
                    -DDUMPBIN_DIR="${_sr_vc_bin}"
                    -DCONFIG="$<CONFIG>"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/deploy_runtime_dlls.cmake"
            COMMAND ${CMAKE_COMMAND}
                    -DOUT_DIR="$<TARGET_FILE_DIR:app_wx>"
                    -DSRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/deploy_licenses.cmake"
            COMMENT "Deploy runtime DLL closure + MSVC CRT + licenses for all executables (sr_deploy_runtime)"
            VERBATIM)
        add_dependencies(sr_deploy_runtime ${_sr_exe_targets})
    endif()
endif()
