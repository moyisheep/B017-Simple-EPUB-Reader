// ============================================================
// RenderBackend.cpp —— 后端中性工厂 + 运行时选择
// 编译期默认 SR_RENDER_BACKEND_SKIA；运行时 env SR_BACKEND=sdl|skia 覆盖（验证/回退）。
// 宿主经 create_metrics()/create_target() 取抽象面，不再依赖具体后端类型。
// ============================================================
#include "RenderInterfaces.h"
#include "SkiaBackend.h"
#include "SdlBackend.h"

#include <cstdlib>
#include <cstring>

namespace render {

namespace {
bool sdl_selected()
{
    static const int mode = [] {
        const char* v = std::getenv("SR_BACKEND");
        if (v && *v) {
            if (std::strcmp(v, "sdl") == 0) return 1;
            if (std::strcmp(v, "skia") == 0) return 0;
        }
#if defined(SR_RENDER_BACKEND_SDL) && SR_RENDER_BACKEND_SDL
        return 1;
#else
        return 0;
#endif
    }();
    return mode == 1;
}
} // namespace

bool backend_is_sdl() { return sdl_selected(); }

std::unique_ptr<IMetrics> create_metrics()
{
    if (sdl_selected()) return create_sdl_metrics();
    return create_skia_metrics();
}

std::unique_ptr<IRenderTarget> create_target(int width_px, int height_px)
{
    if (sdl_selected()) return create_sdl_target(width_px, height_px);
    return create_skia_target(width_px, height_px);
}

} // namespace render
