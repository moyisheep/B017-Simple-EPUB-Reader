// stb_write_impl.cpp —— stb_image_write 实现宏的唯一归属 TU（独立数学光栅目标用）。
//
// 与 SkiaBackend.cpp / SoftwareBackend.cpp 同链的目标由后端 TU 提供实现，本文件不
// 重复编入；仅在没有后端 TU 的目标（test_math_raster）下加入源集，避免 LNK2005
// 多重定义，同时保证 stbi_write_png_to_mem 等符号有唯一定义。
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
