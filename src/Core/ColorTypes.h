// ColorTypes.h — 可移植颜色 POD（Core 与 App 共用，零平台依赖）。
//
// 从 AppSettings.h 抽出，使 Core/Theme.h 不再 include App 层头文件（分层解耦）；
// 仍需保证所有既有消费方（经 AppSettings.h 间接获得）零改动。
//   Color4F    —— 正文/背景等渲染色（r,g,b,a ∈ 0..1）；
//   ColorRGBA8 —— 8bit 色（A,R,G,B 序），消费方在使用处转换为中性 UI 类型（如 wxColor）。
#pragma once

#include <cstddef>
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
    // 命名构造：调用点不再靠位置记顺序。`ColorRGBA8{r, g, b, 255}` **能编译**但语义反了
    // ——聚合初始化按声明序填、a 在第一位，alpha 落错位置不报错，只是颜色悄悄变。
    // 新代码写 rgb()/rgba()：参数名与语义绑死，读的人也不必回来看结构体。
    static ColorRGBA8 rgb(uint8_t R, uint8_t G, uint8_t B) { return ColorRGBA8(255, R, G, B); }
    static ColorRGBA8 rgba(uint8_t R, uint8_t G, uint8_t B, uint8_t A) {
        return ColorRGBA8(A, R, G, B);
    }
};

// 布局守卫：位置写反只在**取值**上错，静态类型检查抓不到；但「谁在第 0 字节」可以锁死。
// 任何字段重排/互换都让下面这条编不过（它是 (A,R,G,B) 这一语义的唯一机械保证）。
static_assert(offsetof(ColorRGBA8, a) == 0 && offsetof(ColorRGBA8, r) == 1 &&
                  offsetof(ColorRGBA8, g) == 2 && offsetof(ColorRGBA8, b) == 3,
              "ColorRGBA8 字段顺序变了：构造序是 (A,R,G,B)，重排会让聚合初始化整体反向");
