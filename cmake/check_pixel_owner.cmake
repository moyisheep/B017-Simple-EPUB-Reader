# 单像素所有者守卫（CTest single_pixel_owner）。
#
# 连续滚动的条带复用帧曾经有两个像素所有者：基帧（memmove）与窗口表面
# （direct_present_strip_shift 里的表面内平移）。两者一旦不同步，旧行走文字
# 会留在表面上并被下一帧继续平移，表现为同一段文字叠好几层（鬼影）。
# 修复方式是把表面平移这条路径整段删掉，落屏只认基帧。
#
# 这个测试守住那个结构结论：源码里不允许再出现「表面像素平移」这一类符号。
# 它检查的是接口而不是行为——行为层面的证据见 sr_test_strip_gate 钩子。
#
# 用法：cmake -DSRC_DIR=<repo>/src -P check_pixel_owner.cmake

if(NOT DEFINED SRC_DIR)
    message(FATAL_ERROR "SRC_DIR not set")
endif()

file(GLOB_RECURSE sources
    "${SRC_DIR}/*.cpp" "${SRC_DIR}/*.h" "${SRC_DIR}/*.hpp" "${SRC_DIR}/*.c")

# 禁止出现的符号（表面像素平移原语）。
set(forbidden "direct_present_strip_shift")

set(violations "")
foreach(file IN LISTS sources)
    file(READ "${file}" content)
    string(FIND "${content}" "${forbidden}" pos)
    if(NOT pos EQUAL -1)
        list(APPEND violations "${file}")
    endif()
endforeach()

if(violations)
    message(FATAL_ERROR
        "窗口表面像素平移原语 ${forbidden} 又出现了：${violations}\n"
        "连续滚动的像素所有者必须只有基帧；表面不再单独平移，否则会重新引入叠影。")
endif()

message(STATUS "single_pixel_owner: OK（无表面平移原语，像素所有者只有基帧）")
