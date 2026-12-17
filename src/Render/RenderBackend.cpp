// ============================================================
// RenderBackend.cpp —— 后端中性工厂（Skia 已移除，SDL/FreeType 为唯一渲染后端）
// 宿主经 create_metrics()/create_target() 取抽象面，不依赖具体后端类型。
// ============================================================
#include "RenderInterfaces.h"
#include "SdlBackend.h"

namespace render {

bool backend_is_sdl() { return true; }

std::unique_ptr<IMetrics> create_metrics()
{
    return create_sdl_metrics();
}

std::unique_ptr<IRenderTarget> create_target(int width_px, int height_px)
{
    return create_sdl_target(width_px, height_px);
}

} // namespace render
