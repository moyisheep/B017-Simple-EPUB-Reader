// ColorTypes.h — 可移植颜色 POD（Core 与 App 共用，零平台依赖）。
//
// 从 AppSettings.h 抽出，使 Core/Theme.h 不再 include App 层头文件（分层解耦）；
// 仍需保证所有既有消费方（经 AppSettings.h 间接获得）零改动。
//   Color4F    —— 正文/背景等渲染色（r,g,b,a ∈ 0..1）；
//   ColorRGBA8 —— 8bit 色（A,R,G,B 序），消费方在使用处转换为中性 UI 类型（如 wxColor）。
#pragma once

#include <cstdint>

struct Color4F {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    Color4F() = default;
    Color4F(float R, float G, float B, float A = 1.0f) : r(R), g(G), b(B), a(A) {}
};
struct ColorRGBA8 {
    uint8_t a = 0, r = 0, g = 0, b = 0;
    ColorRGBA8() = default;
    ColorRGBA8(uint8_t A, uint8_t R, uint8_t G, uint8_t B) : a(A), r(R), g(G), b(B) {}
};
