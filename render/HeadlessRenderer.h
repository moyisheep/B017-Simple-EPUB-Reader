// ============================================================
// HeadlessRenderer.h —— 跨平台无头章节渲染通道（render-split-plan 步骤 4）
// 使用 render::IMetrics + render::IRenderTarget（SoftwareBackend）与 litehtml，
// 将 HTML 章节离线排版并渲染为 PPM / PNG 图像，不依赖 HWND / Direct2D / X11。
// ============================================================
#pragma once

#include <string>

namespace render {

bool render_html_to_ppm(const std::string& html,
                        const std::string& out_ppm,
                        int width_px = 800,
                        int max_height_px = 1200);

// PNG 导出（验收/黄金样本回归用，可用 Read 等工具直接查看）。
// 依赖 SoftwareRenderTarget::save_png（stb_image_write），不可用时返回 false。
bool render_html_to_png(const std::string& html,
                        const std::string& out_png,
                        int width_px = 800,
                        int max_height_px = 1200);

} // namespace render
