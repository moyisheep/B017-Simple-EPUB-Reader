// ============================================================
// HeadlessRenderer.h —— 跨平台无头章节渲染通道（render-split-plan 步骤 4）
// 使用 render::IMetrics + render::IRenderTarget（SkiaBackend）与 litehtml，
// 将 HTML 章节离线排版并渲染为 PPM / PNG 图像，不依赖 HWND / Direct2D / X11。
// batch22：图片通道接线（batch7 缺口 #1）——load_image/get_image_size/draw_image
// 由 image_bytes_provider 注入字节（无 Book 容器缓存场景）。
// ============================================================
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace render {

// URL → 编码图片字节（PNG/JPEG/BMP/GIF/…，stb_image 内存解码）。
// HeadlessRenderer 场景无 Book——由调用方注入（文件读取、内存表、自定义解析均可）；
// 返回空 vector = 图片不可用（get_image_size 报 0×0，绘制跳过）。
using image_bytes_provider = std::function<std::vector<std::uint8_t>(const std::string& url)>;

// 离屏渲染后端枚举（2026-11-30 SoftwareBackend 退役后仅 Skia 实际可用）。
// 保留枚举与 render_html_* 的 backend 形参以兼容既有调用方；该形参当前被忽略，
// 所有离屏渲染固定走 SkiaBackend + SkiaMetrics。
enum class HeadlessBackend { Software, Skia };
inline constexpr HeadlessBackend kHeadlessDefaultBackend = HeadlessBackend::Skia;

// P2-14：解析无头渲染语言/地区。显式非空 language 原样采用（culture 为空时补默认
// 地区 CN）；language 为空表示“跟随系统 UI 语言”（plat::system_lang_is_zh：
// 中文→zh/CN，否则 en/US）。默认参数 "zh"/"CN" 保持历史硬编码行为完全兼容。
std::pair<std::string, std::string> resolve_headless_language(const std::string& language,
                                                               const std::string& culture);

bool render_html_to_ppm(const std::string& html,
                        const std::string& out_ppm,
                        int width_px = 800,
                        int max_height_px = 1200,
                        const image_bytes_provider& provider = nullptr,
                        HeadlessBackend backend = kHeadlessDefaultBackend,
                        const std::string& language = "zh",
                        const std::string& culture = "CN");

// 只排版、不出图：返回该 HTML 在宽度 width_px 下的文档高度（CSS px，含 16px 余量）。
// 用途：litehtml 升级的「章高快照」——分页漂移唯一可规模化看守的量。
// 与 render_html_to_* 共用同一容器/度量口径，避免两套测量来源。
double measure_html_height(const std::string& html,
                           int width_px = 800,
                           const image_bytes_provider& provider = nullptr,
                           const std::string& language = "zh",
                           const std::string& culture = "CN");

// PNG 导出（验收/黄金样本回归用，可用 Read 等工具直接查看）。
// 依赖 SkiaRenderTarget::save_png（stb_image_write），不可用时返回 false。
bool render_html_to_png(const std::string& html,
                        const std::string& out_png,
                        int width_px = 800,
                        int max_height_px = 1200,
                        const image_bytes_provider& provider = nullptr,
                        HeadlessBackend backend = kHeadlessDefaultBackend,
                        const std::string& language = "zh",
                        const std::string& culture = "CN");

} // namespace render
