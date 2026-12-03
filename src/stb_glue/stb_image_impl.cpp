// stb_image 实现单元 —— 仅在此编译单元定义实现，供 core 与 app_win/app_wx 共用
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
// STBI_ONLY_JPEG 已移除（batch16）：原只编译 JPEG 导致 PNG 页位图全平台解码失败
//（PDF/CBZ 的 PNG 页上不了屏）；现在支持 stb 全部格式（JPEG/PNG/BMP/GIF/TGA/PSD）
#include <stb_image.h>