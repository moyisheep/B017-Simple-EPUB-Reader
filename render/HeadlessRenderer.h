// ============================================================
// HeadlessRenderer.h —— 跨平台无头章节渲染通道（render-split-plan 步骤 4）
// 使用 render::IMetrics + render::IRenderTarget（SoftwareBackend）与 litehtml，
// 将 HTML 章节离线排版并渲染为 PPM / PNG 图像，不依赖 HWND / Direct2D / X11。
// batch22：图片通道接线（batch7 缺口 #1）——load_image/get_image_size/draw_image
// 由 image_bytes_provider 注入字节（无 Book 容器缓存场景）。
// ============================================================
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace render {

// URL → 编码图片字节（PNG/JPEG/BMP/GIF/…，stb_image 内存解码）。
// HeadlessRenderer 场景无 Book——由调用方注入（文件读取、内存表、自定义解析均可）；
// 返回空 vector = 图片不可用（get_image_size 报 0×0，绘制跳过）。
using image_bytes_provider = std::function<std::vector<std::uint8_t>(const std::string& url)>;

bool render_html_to_ppm(const std::string& html,
                        const std::string& out_ppm,
                        int width_px = 800,
                        int max_height_px = 1200,
                        const image_bytes_provider& provider = nullptr);

// PNG 导出（验收/黄金样本回归用，可用 Read 等工具直接查看）。
// 依赖 SoftwareRenderTarget::save_png（stb_image_write），不可用时返回 false。
bool render_html_to_png(const std::string& html,
                        const std::string& out_png,
                        int width_px = 800,
                        int max_height_px = 1200,
                        const image_bytes_provider& provider = nullptr);

} // namespace render
