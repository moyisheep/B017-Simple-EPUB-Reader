// stb_image 实现单元 —— 仅在此编译单元定义实现，供 core 与 app_win/app_wx 共用
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#include <stb_image.h>