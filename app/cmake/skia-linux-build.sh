#!/usr/bin/env bash
# 2026-11-30 起为活动树副本（原 残留待删/build-cmake/skia-linux-build.sh）：
# SoftwareBackend 退役后 Skia 为唯一渲染后端，Linux 直编 skia 的可复现脚本。
# batch26：WSL 内直编 Skia 134（绕过 vcpkg x64-linux 依赖构建/磁盘压力）。
# 输入：~/skia-src（已解包 google-skia-aefbd940…tar.gz）、build-cmake/gn-src/gn.git/out/gn（Linux gn）
# 输出：~/skia-install（include/skia + lib/libskia.a + share/unofficial-skia/unofficial-skiaConfig.cmake）
# 依赖（apt）：libfreetype-dev libfontconfig1-dev zlib1g-dev libpng-dev（pkg-config/链接库）。
# 接入：cmake -S app -B build-linux -DCMAKE_PREFIX_PATH=$HOME/skia-install -DSIMPLEADER_BACKEND=skia
set -e
SRC=~/skia-src
GN=~/gn-src/out/gn
OUT=~/skia-src/out/Release
INSTALL=~/skia-install

cd "$SRC"
export PATH="$(dirname "$GN"):$PATH"

mkdir -p out
# gn gen 只读 out/Release/args.gn（不是 out/args.gn）
mkdir -p out/Release
cat > out/Release/args.gn <<'EOF'
is_official_build = true
skia_enable_tools = false
skia_enable_gpu = false
skia_use_gl = false
skia_use_dng_sdk = false
skia_use_expat = false
skia_use_fontconfig = true
skia_use_freetype = true
skia_use_harfbuzz = false
skia_use_icu = false
skia_use_libjpeg_turbo_decode = false
skia_use_libjpeg_turbo_encode = false
skia_use_libpng_decode = false
skia_use_libpng_encode = false
skia_use_libwebp_decode = false
skia_use_libwebp_encode = false
skia_use_wuffs = false
skia_use_dawn = false
skia_enable_spirv_validation = false
# SVG 设备引用 SkPngEncoder::Encode（本配置无 externals），关闭以免链接失败
skia_enable_svg = false
# SkWriteBuffer 的 legacy PNG 序列化引用 SkPngEncoder::Encode；
# official build 下 libpng 自动走 system libpng（pkg-config，libpng-dev）
skia_use_libpng_encode = true
skia_enable_pdf = false
EOF

gn gen out/Release
ninja -C out/Release skia -j6

# 安装：头文件（仓库布局：include/skia 根 + include/modules/src 子树）+ 静态库 + 手写 unofficial-skia config
rm -rf "$INSTALL"
mkdir -p "$INSTALL/lib" "$INSTALL/share/unofficial-skia"
mkdir -p "$INSTALL/include/skia"
cp -r "$SRC/include" "$INSTALL/include/skia/include"
cp -r "$SRC/modules" "$INSTALL/include/skia/modules"
cp -r "$SRC/src"     "$INSTALL/include/skia/src"
find "$INSTALL/include/skia" -type f ! -name '*.h' -delete
find "$INSTALL/include/skia" -type d -empty -delete
cp "$OUT/libskia.a" "$INSTALL/lib/libskia.a"

cat > "$INSTALL/share/unofficial-skia/unofficial-skiaConfig.cmake" <<'EOF'
# 手写 config（batch26）：与 vcpkg unofficial-skia 目标名对齐，Linux 直编产物。
if(NOT TARGET unofficial::skia::skia)
    add_library(unofficial::skia::skia UNKNOWN IMPORTED)
    get_filename_component(_sr_skia_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
    find_library(_sr_freetype_lib freetype)
    find_library(_sr_fontconfig_lib fontconfig)
    find_library(_sr_z_lib z)
    find_library(_sr_png_lib png16)
    set_target_properties(unofficial::skia::skia PROPERTIES
        IMPORTED_LOCATION "${_sr_skia_root}/lib/libskia.a"
        INTERFACE_INCLUDE_DIRECTORIES "${_sr_skia_root}/include/skia"
        INTERFACE_LINK_LIBRARIES "${_sr_freetype_lib};${_sr_fontconfig_lib};${_sr_z_lib};${_sr_png_lib};${CMAKE_DL_LIBS}")
endif()
EOF
echo INSTALL_OK
