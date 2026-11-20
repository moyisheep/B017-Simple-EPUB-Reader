// ============================================================
// HeadlessRenderer.h —— 跨平台无头章节渲染通道（render-split-plan 步骤 4）
// 使用 render::IMetrics + render::IRenderTarget（SoftwareBackend）与 litehtml，
// 将 HTML 章节离线排版并渲染为 PPM 图像，不依赖 HWND / Direct2D / X11。
// ============================================================
#pragma once

#include <string>

namespace render {

bool render_html_to_ppm(const std::string& html,
                        const std::string& out_ppm,
                        int width_px = 800,
                        int max_height_px = 1200);

} // namespace render
