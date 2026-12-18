#pragma once

#include <litehtml.h>

namespace render {

struct RGBA { std::uint8_t r, g, b, a; };

inline RGBA to_rgba(const litehtml::web_color& c) {
    return RGBA{ static_cast<std::uint8_t>(c.red), static_cast<std::uint8_t>(c.green),
                 static_cast<std::uint8_t>(c.blue), static_cast<std::uint8_t>(c.alpha) };
}

inline int div255(int x) { return (x + 128 + ((x + 128) >> 8)) >> 8; }
inline std::uint8_t clamp8(int v) { return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

} // namespace render