// ============================================================
// D2DBackend.cpp —— IRenderTarget 的 Direct2D 实现本体（M-2）
// 全部实现体自 SimpleContainer.cpp 原样搬移（"搬移不改语义"）：
//   构造 1)-7) 段 / present 帧生命周期 / draw_* 绘制主体 / brush 池 / clip 栈 /
//   位图缓存 / resize 设备链 / save_screenshot 设备读取（来源行号见各段注释）
// ============================================================
#define _USE_MATH_DEFINES
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include "D2DBackend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include <gdiplus.h>            // snapshot_png 的 GDI+ PNG 落盘（原容器同款）
#pragma comment(lib, "gdiplus.lib")

#include "Timer.h"              // SimpleReader/Timer.h（绘制计时埋点随迁）

using Microsoft::WRL::ComPtr;

namespace render {

namespace {

// ---------- P2-4：conic 渐变位图缓存（原 SimpleContainer.cpp:2145-2177）----------
// 512×512 逐像素 atan2 重建很贵；D2D 位图与创建它的设备上下文绑定，
// 因此按（设备上下文指针 + 角度 + 色标）作键缓存，命中直接复用。
struct ConicBmpKey
{
    ID2D1DeviceContext* rt = nullptr;
    float angle = 0.f;
    std::vector<litehtml::background_layer::color_point> stops;

    bool operator==(const ConicBmpKey& o) const
    {
        if (rt != o.rt || angle != o.angle || stops.size() != o.stops.size()) return false;
        for (size_t i = 0; i < stops.size(); ++i)
        {
            const auto& a = stops[i];
            const auto& b = o.stops[i];
            if (a.offset != b.offset ||
                a.color.red != b.color.red || a.color.green != b.color.green ||
                a.color.blue != b.color.blue || a.color.alpha != b.color.alpha)
                return false;
        }
        return true;
    }
};
static std::vector<std::pair<ConicBmpKey, Microsoft::WRL::ComPtr<ID2D1Bitmap>>> s_conicBmpCache;
static constexpr size_t CONIC_BMP_CACHE_MAX = 8;   // 每条约 1MB，设上限防内存上涨

static Microsoft::WRL::ComPtr<ID2D1Bitmap>* find_conic_bmp(const ConicBmpKey& key)
{
    for (auto& kv : s_conicBmpCache)
        if (kv.first == key) return &kv.second;
    return nullptr;
}

// 角度归一化到 [0,2π)（原 SimpleContainer.cpp:2099-2104）
static inline float normalize_angle(float a)
{
    a = fmodf(a, 2.0f * float(M_PI));
    return a < 0 ? a + 2.0f * float(M_PI) : a;
}

// 在色标数组中按角度(0..1) 线性插值颜色（原 SimpleContainer.cpp:2106-2143）
static litehtml::web_color sample_color(float t,
    const std::vector<litehtml::background_layer::color_point>& stops)
{
    if (stops.empty()) return {};
    if (stops.size() == 1) return stops.front().color;

    // 保证色标有序
    auto cmp = [](const litehtml::background_layer::color_point& a,
        const litehtml::background_layer::color_point& b)
    { return a.offset < b.offset; };
    if (!std::is_sorted(stops.begin(), stops.end(), cmp))
    {
        std::vector<litehtml::background_layer::color_point> tmp = stops;
        std::sort(tmp.begin(), tmp.end(), cmp);
        return sample_color(t, tmp);
    }

    // 找到区间
    auto it = std::lower_bound(stops.begin(), stops.end(), t,
        [](const litehtml::background_layer::color_point& s, float v)
        { return s.offset < v; });

    if (it == stops.end()) return stops.back().color;
    if (it == stops.begin()) return stops.front().color;

    const auto& prev = *(it - 1);
    const auto& next = *it;
    float factor = (t - prev.offset) / (next.offset - prev.offset);
    factor = std::clamp(factor, 0.0f, 1.0f);

    litehtml::web_color c;
    c.red = static_cast<BYTE>(prev.color.red + (next.color.red - prev.color.red) * factor);
    c.green = static_cast<BYTE>(prev.color.green + (next.color.green - prev.color.green) * factor);
    c.blue = static_cast<BYTE>(prev.color.blue + (next.color.blue - prev.color.blue) * factor);
    c.alpha = static_cast<BYTE>(prev.color.alpha + (next.color.alpha - prev.color.alpha) * factor);
    return c;
}

namespace {
    // 边框四边收集（原 SimpleContainer.cpp:2349-2367 匿名命名空间）
    struct SideInfo {
        float          width = 0;
        litehtml::web_color color{};
        litehtml::border_style style = litehtml::border_style_solid;
    };

    // 根据 style 计算明暗色
    D2D1_COLOR_F AdjustColor(const litehtml::web_color& c, float factor)
    {
        return D2D1::ColorF(
            std::clamp(c.red * factor / 255.0f, 0.0f, 1.0f),
            std::clamp(c.green * factor / 255.0f, 0.0f, 1.0f),
            std::clamp(c.blue * factor / 255.0f, 0.0f, 1.0f),
            c.alpha / 255.0f);
    }
} // namespace

} // namespace

// ------------------------------------------------------------
// 构造 / 析构（原 SimpleContainer 构造 1)-7) 段，SimpleContainer.cpp:2814-2901）
// ------------------------------------------------------------
D2DBackend::D2DBackend(HWND hwnd, IMetrics* metrics)
    : m_hwnd(hwnd)
{
    // draw_text 的 layout 缓存来自 DWriteMetrics（构造注入 IMetrics 的具体实现；
    // 非 DWrite 度量时 draw_text 无 layout 可用——与原 hdc 缺失同样不绘制）
    m_metricsDw = dynamic_cast<DWriteMetrics*>(metrics);

    /* 1) D2D 工厂（1.1） */
    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory1),
        nullptr,
        reinterpret_cast<void**>(m_d2dFactory.GetAddressOf()));
    if (FAILED(hr)) {
        OutputDebugStringA("D2D1CreateFactory failed\n");
        return;
    }

    // 2) 创建 D3D11 设备（flag 选 D3D11_CREATE_DEVICE_BGRA_SUPPORT）
    //（原构造在工厂创建后先 init_dpi，再建设备链——init_dpi 只读窗口/桌面 DPI，
    //  与设备链无依赖，M-2 起由容器在构造本后端后调用并经 set_dpi 同步）
    Microsoft::WRL::ComPtr<ID3D11Device>        d3dDevice;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dCtx;
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION,
        &d3dDevice, nullptr, &d3dCtx);
    if (DXGI_ERROR_UNSUPPORTED == hr)
    {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION,
            &d3dDevice, nullptr, &d3dCtx);
    }

    // 3) 拿到 DXGI 设备
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    d3dDevice.As(&dxgiDevice);

    // 4) 用 DXGI 设备创建 D2D 设备
    m_d2dFactory->CreateDevice(dxgiDevice.Get(), &m_d2dDevice);

    // 5) 创建 D2D 设备上下文
    m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_dc);

    // 6) 创建交换链
    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    // B7：flip 模型要求 ≥2 缓冲且需显式声明，否则驱动可能隐式退化（延迟/失效风险）
    scDesc.Scaling = DXGI_SCALING_NONE;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    Microsoft::WRL::ComPtr<IDXGIAdapter> dxgiAdapter;
    dxgiDevice->GetAdapter(&dxgiAdapter);
    Microsoft::WRL::ComPtr<IDXGIFactory2> dxgiFactory;
    dxgiAdapter->GetParent(IID_PPV_ARGS(&dxgiFactory));
    dxgiFactory->CreateSwapChainForHwnd(
        d3dDevice.Get(), m_hwnd, &scDesc, nullptr, nullptr, &m_swapChain);

    // 7) 把交换链的后台缓冲绑定到 D2D 目标位图
    Microsoft::WRL::ComPtr<IDXGISurface> backBuffer;
    m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));

    D2D1_BITMAP_PROPERTIES1 bmpProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

    m_dc->CreateBitmapFromDxgiSurface(backBuffer.Get(), bmpProps, &m_targetBmp);
    m_dc->SetTarget(m_targetBmp.Get());

    //（原步骤 7 末的 SetDpi 由容器 init_dpi + set_dpi 同步，见 set_dpi 注释）
}

D2DBackend::~D2DBackend() = default;

// ------------------------------------------------------------
// 帧生命周期（原 present() 的 BeginDraw/SetDpi/变换/EndDraw/Present 段）
// ------------------------------------------------------------
bool D2DBackend::begin(int width_px, int height_px)
{
    if (!m_dc) return false;
    m_w = width_px;
    m_h = height_px;

    m_dc->BeginDraw();

    // C-6：DPI 与缩放必须同帧生效。此前 SetDpi 只在构造/resize 设定，跨 DPI
    // 显示器拖动时 m_dpi_x 若已被 WM_DPICHANGED 更新而 DC 尚未同步，会出
    // 现"一帧错位"窗口期；每帧一起设定消除该窗口（属性设置，代价可忽略）。
    m_dc->SetDpi(m_dpi_x, m_dpi_y);

    // 保存原始矩阵（reset_transform 恢复；缩放经 set_transform_scale 由容器下发）
    m_dc->GetTransform(&m_oldMatrix);

    // 文本 AA（原 present 段的 SetTextAntialiasMode，与变换无关）
    m_dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    return true;
}

void D2DBackend::end()
{
    if (!m_dc) return;
    HRESULT hr = m_dc->EndDraw();
    // 设备丢失登记（原 present 的 hr == D2DERR_RECREATE_TARGET 早退判定）：
    // 丢失帧跳过 Present，其余帧尾逻辑由容器继续执行
    m_deviceLost = (hr == D2DERR_RECREATE_TARGET);
}

void D2DBackend::present()
{
    if (m_deviceLost) return;   // 设备丢失，重建（原 present 早退路径）
    if (!m_swapChain) return;
    // 呈现（原 present 末段）
    m_swapChain->Present(1, 0);
}

// ------------------------------------------------------------
// 变换（原 present 的 GetTransform 保存 / SetTransform(Scale) / 恢复矩阵）
// ------------------------------------------------------------
void D2DBackend::set_transform_scale(float sx, float sy, float origin_x, float origin_y)
{
    if (!m_dc) return;
    m_zoom_sx = sx;
    m_dc->SetTransform(
        D2D1::Matrix3x2F::Scale(sx, sy, D2D1::Point2F(origin_x, origin_y)));
}

void D2DBackend::reset_transform()
{
    if (!m_dc) return;
    m_dc->SetTransform(m_oldMatrix);
}

// ------------------------------------------------------------
// DPI / 尺寸（原 init_dpi 兜底 / 构造步骤 7 末与 resize 的 SetDpi）
// ------------------------------------------------------------
void D2DBackend::set_dpi(float dpi_x, float dpi_y)
{
    m_dpi_x = dpi_x;
    m_dpi_y = dpi_y;
    if (m_dc) m_dc->SetDpi(m_dpi_x, m_dpi_y);   // 原构造步骤 7 末时机（每帧 begin 再设，C-6）
}

void D2DBackend::get_desktop_dpi(float& dpi_x, float& dpi_y)
{
    // 兜底：D2D 的桌面 DPI（原 init_dpi 的 m_d2dFactory->GetDesktopDpi 分支）
    if (m_d2dFactory) { m_d2dFactory->GetDesktopDpi(&dpi_x, &dpi_y); return; }
    dpi_x = 96.0f; dpi_y = 96.0f;
}

void D2DBackend::resize(int width_px, int height_px)
{
    // 原 SimpleContainer::resize 的设备链部分（SimpleContainer.cpp:2748-2779；
    // m_w/m_h 更新、clear_selection、分页缩放计算留在容器）
    if (!m_dc || !m_swapChain) return;
    if (width_px <= 0 || height_px <= 0) return;

    // 1) 释放所有依赖后台缓冲的 D2D 资源
    m_dc->SetTarget(nullptr);          // 解绑
    m_targetBmp.Reset();               // 目标位图
    m_d2dBmpCache.clear();             // 图片位图缓存

    // 2) 调整交换链缓冲大小
    HRESULT hr = m_swapChain->ResizeBuffers(
        0,                             // 保持 BufferCount
        static_cast<UINT>(width_px),
        static_cast<UINT>(height_px),
        DXGI_FORMAT_B8G8R8A8_UNORM,
        0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
    {
        // 设备丢失，需要重新创建设备链（略）
        return;
    }

    // 3) 重新绑定新的后台缓冲
    Microsoft::WRL::ComPtr<IDXGISurface> backBuffer;
    m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));

    D2D1_BITMAP_PROPERTIES1 bmpProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

    m_dc->CreateBitmapFromDxgiSurface(backBuffer.Get(), bmpProps, &m_targetBmp);
    m_dc->SetTarget(m_targetBmp.Get());

    // 4) 更新 DPI
    m_dc->SetDpi(m_dpi_x, m_dpi_y);
}

// ------------------------------------------------------------
// 背景 / 矩形（原 present 的背景填充 + 分页纸面 / clear_background）
// ------------------------------------------------------------
void D2DBackend::clear_background(const litehtml::web_color& color)
{
    // 原 present()：FillRectangle(rc, m_backgroundBrush)——rc 为全视口 doc 矩形
    //（full_clip = (0,0,w/k,h/k)，k = zoom × dpi_s）。缩放映射后覆盖整屏，
    // 画刷经画刷池按色缓存（原 m_backgroundBrush 语义等价）。
    if (!m_dc) return;
    const float k = m_zoom_sx * (m_dpi_x / 96.0f);   // == 容器 doc_scale() 口径
    litehtml::position full_clip(
        litehtml::pixel_t(0.0f),
        litehtml::pixel_t(0.0f),
        litehtml::pixel_t((float)m_w / k),
        litehtml::pixel_t((float)m_h / k));
    D2D1_RECT_F rc{ full_clip.left(), full_clip.top(), full_clip.right(), full_clip.bottom() };
    m_dc->FillRectangle(rc, getBrush(color).Get());
}

void D2DBackend::clear_now(const litehtml::web_color& color)
{
    // 原 SimpleContainer::clear_background()（SimpleContainer.cpp:869-874）
    if (!m_dc) return;
    m_dc->BeginDraw();
    m_dc->Clear(D2D1::ColorF(color.red / 255.f, color.green / 255.f,
                             color.blue / 255.f, color.alpha / 255.f));
    m_dc->EndDraw();
}

void D2DBackend::fill_rect(float x, float y, float w, float h, const litehtml::web_color& color)
{
    // 基础矩形填充（原 present 的分页纸面 / 选区高亮 FillRectangle 走此原语）
    if (!m_dc) return;
    m_dc->FillRectangle(D2D1::RectF(x, y, x + w, y + h), getBrush(color).Get());
}

// ------------------------------------------------------------
// 画刷池（原 SimpleContainer::getBrush，SimpleContainer.cpp:1574-1587）
// ------------------------------------------------------------
Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> D2DBackend::getBrush(const litehtml::web_color& c)
{
    //Timer timer("    getBrush");
    if (!m_dc) return nullptr;
    uint32_t key = (c.alpha << 24) | (c.red << 16) | (c.green << 8) | c.blue;
    auto it = m_brushPool.find(key);
    if (it != m_brushPool.end()) return it->second;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    m_dc->CreateSolidColorBrush(
        D2D1::ColorF(c.red / 255.f, c.green / 255.f, c.blue / 255.f, c.alpha / 255.f),
        &brush);
    m_brushPool[key] = brush;
    return brush;
}

// ------------------------------------------------------------
// 文本（原 SimpleContainer::draw_text，SimpleContainer.cpp:1628-1682）
// ------------------------------------------------------------
void D2DBackend::draw_text(litehtml::uint_ptr hFont, const char* text,
                           const litehtml::web_color& color,
                           const litehtml::position& pos)
{
    Timer t("  draw_text");
    if (!text || !*text || !hFont) return;
    auto* textFormat = reinterpret_cast<IDWriteTextFormat*>(hFont);
    if (!textFormat) return;

    // 1. 画刷
    auto brush = getBrush(color);
    if (!brush) return;

    // 2. 文本（layout 缓存在度量实现——与 text_width 共享同一缓存；
    //    原 SimpleContainer::draw_text 的 m_metricsDw 过渡访问收口至此）
    const auto* entry = m_metricsDw ? m_metricsDw->get_layout(text, hFont) : nullptr;
    if (!entry || !entry->layout) { return; }
    auto* layout = entry->layout;
    const std::wstring& wtxt = entry->wtxt;   // B3：复用缓存内宽文本

    // 3. 绘制文本
    m_dc->DrawTextLayout(D2D1::Point2F(static_cast<float>(pos.x),
        static_cast<float>(pos.y)),
        layout, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);

    // 4. 选区字符盒收集（原 draw_text 尾部的门控记录逻辑随迁为观察者回调，
    //    容器构造时经 set_text_observer 注入）
    if (m_textObserver)
        m_textObserver(layout, wtxt, pos);
}

// ------------------------------------------------------------
// 图片（原 SimpleContainer::getBitmap 后半 + draw_image 主体，
// SimpleContainer.cpp:1763-1895；帧查找/懒解码/B5 记账留在容器）
// ------------------------------------------------------------
void D2DBackend::draw_image(const litehtml::background_layer& layer, const std::string& key,
                            const std::uint8_t* rgba, std::size_t stride,
                            int img_w_px, int img_h_px)
{
    if (!m_dc || !rgba || img_w_px <= 0 || img_h_px <= 0) return;

    /* ---------- 取/建 D2D 位图（修复缓存失效：用 find 先查，不存在再创建+emplace）---------- */
    ComPtr<ID2D1Bitmap> bmp;
    auto it = m_d2dBmpCache.find(key);
    if (it != m_d2dBmpCache.end()) {
        bmp = it->second;
    } else {
        D2D1_BITMAP_PROPERTIES bp =
            D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                    D2D1_ALPHA_MODE_PREMULTIPLIED));
        // batch31 修复：draw_image 接口契约 = RGBA straight（容器解码已改产真
        // RGBA——stbi 原生 RGBA、lunasvg convertToRGBA；Skia 按 RGBA 直接消费）。
        // D2D 位图格式 B8G8R8A8 需 BGRA：创建前 R/B 换序（缓存位图只换一次）。
        // 行宽 = img_w_px*4（源缓冲 stride 可能大于行宽，逐行拷贝）。
        const std::size_t row_w = static_cast<std::size_t>(img_w_px) * 4;
        std::vector<std::uint8_t> bgra(row_w * static_cast<std::size_t>(img_h_px));
        for (int r = 0; r < img_h_px; ++r) {
            const std::uint8_t* src = rgba + static_cast<std::size_t>(r) * stride;
            std::uint8_t* dst = bgra.data() + static_cast<std::size_t>(r) * row_w;
            std::memcpy(dst, src, row_w);
            for (std::size_t o = 0; o < row_w; o += 4)
                std::swap(dst[o], dst[o + 2]);
        }
        m_dc->CreateBitmap(
            D2D1::SizeU(static_cast<UINT>(img_w_px), static_cast<UINT>(img_h_px)),
            bgra.data(),
            static_cast<UINT>(row_w),
            bp,
            &bmp);
        if (!bmp) return;
        m_d2dBmpCache.emplace(key, bmp);
    }

    /* ---------- 计算目标矩形（原 draw_image 2 段）---------- */
    D2D1_RECT_F dst = D2D1::RectF(
        float(layer.border_box.left()),
        float(layer.border_box.top()),
        float(layer.border_box.right()),
        float(layer.border_box.bottom()));

    /* ---------- 计算绘制区域（cover / contain / stretch，原 3 段）---------- */
    float imgW = float(bmp->GetPixelSize().width);
    float imgH = float(bmp->GetPixelSize().height);
    if (imgW == 0 || imgH == 0) return;

    float dstW = dst.right - dst.left;
    float dstH = dst.bottom - dst.top;

    // 这里只演示 cover（填满 + 居中）
    float scale = std::max(dstW / imgW, dstH / imgH);
    float bgW = imgW * scale;
    float bgH = imgH * scale;
    float bgX = dst.left + (dstW - bgW) * 0.5f;
    float bgY = dst.top + (dstH - bgH) * 0.5f;

    D2D1_RECT_F drawRect = { bgX, bgY, bgX + bgW, bgY + bgH };

    /* ---------- 绘制（原 4 段）---------- */
    m_dc->DrawBitmap(bmp.Get(), drawRect, 1.0f,
        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,
        D2D1::RectF(0, 0, imgW, imgH));
}

void D2DBackend::draw_image_rgba(float x, float y, float w, float h,
                                 const std::uint8_t* rgba, std::size_t stride)
{
    // 基础原语（无 URL 键缓存、无 cover-fit）：每调建临时位图拉伸绘制。
    // 当前容器绘制路径走 draw_image（带键）；本原语供导出/验证通道。
    if (!m_dc || !rgba || w <= 0.0f || h <= 0.0f) return;
    // 像素尺寸未知（仅有 stride），按 w/h 假定方形采样网格——调用方保证
    // rgba 至少含 (int)h 行 stride 字节
    D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    // batch31 修复：接口契约 = RGBA straight，D2D 位图需 BGRA——R/B 换序后再建
    const UINT pw = static_cast<UINT>(std::max(1.0f, w));
    const UINT ph = static_cast<UINT>(std::max(1.0f, h));
    const std::size_t row_w = static_cast<std::size_t>(pw) * 4;
    std::vector<std::uint8_t> bgra(row_w * static_cast<std::size_t>(ph));
    for (UINT r = 0; r < ph; ++r) {
        const std::uint8_t* src = rgba + static_cast<std::size_t>(r) * stride;
        std::uint8_t* dst = bgra.data() + static_cast<std::size_t>(r) * row_w;
        std::memcpy(dst, src, row_w);
        for (std::size_t o = 0; o < row_w; o += 4)
            std::swap(dst[o], dst[o + 2]);
    }
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(m_dc->CreateBitmap(D2D1::SizeU(pw, ph),
                                  bgra.data(), static_cast<UINT>(row_w), bp, &bmp)))
        return;
    const float iw = float(bmp->GetPixelSize().width);
    const float ih = float(bmp->GetPixelSize().height);
    m_dc->DrawBitmap(bmp.Get(), D2D1::RectF(x, y, x + w, y + h), 1.0f,
        D2D1_INTERPOLATION_MODE_LINEAR, D2D1::RectF(0, 0, iw, ih));
}

// ------------------------------------------------------------
// 纯色填充（原 SimpleContainer::draw_solid_fill，SimpleContainer.cpp:1908-1943）
// ------------------------------------------------------------
void D2DBackend::draw_solid_fill(const litehtml::background_layer& layer,
                                 const litehtml::web_color& color)
{
    Timer t("  draw_solid_fill");
    if (!m_dc) return;

    // 1. 创建/复用纯色画刷
    auto brush = getBrush(color);
    if (!brush) return;

    // 2. 计算要填充的矩形（border_box）
    D2D1_RECT_F rc = D2D1::RectF(
        static_cast<float>(layer.border_box.left()),
        static_cast<float>(layer.border_box.top()),
        static_cast<float>(layer.border_box.right()),
        static_cast<float>(layer.border_box.bottom()));

    // 3. 若存在圆角，用圆角矩形；否则直接矩形
    if (is_all_zero(layer.border_radius))
    {
        m_dc->FillRectangle(rc, brush.Get());
    }
    else
    {
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            rc,
            static_cast<float>(layer.border_radius.top_left_x),
            static_cast<float>(layer.border_radius.top_left_y));
        m_dc->FillRoundedRectangle(rr, brush.Get());
    }
}

// ------------------------------------------------------------
// 线性渐变（原 SimpleContainer::draw_linear_gradient，SimpleContainer.cpp:1946-2019）
// ------------------------------------------------------------
void D2DBackend::draw_linear_gradient(
    const litehtml::background_layer::linear_gradient& g,
    const litehtml::background_layer& layer)
{
    Timer t("  draw_linear_gradient");
    if (!m_dc) return;

    // 1. 把 color_points 转成 D2D 色标
    std::vector<D2D1_GRADIENT_STOP> stops;
    stops.reserve(g.color_points.size());
    for (const auto& cp : g.color_points)
    {
        stops.push_back(D2D1::GradientStop(
            static_cast<float>(cp.offset),
            D2D1::ColorF(
                cp.color.red / 255.0f,
                cp.color.green / 255.0f,
                cp.color.blue / 255.0f,
                cp.color.alpha / 255.0f)));
    }

    // 2. 创建 stop collection
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> stopColl;
    if (FAILED(m_dc->CreateGradientStopCollection(
        stops.data(),
        static_cast<UINT>(stops.size()),
        D2D1_GAMMA_2_2,
        D2D1_EXTEND_MODE_CLAMP,
        &stopColl)))
        return;

    // 3. 创建线性渐变画刷
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> brush;
    if (FAILED(m_dc->CreateLinearGradientBrush(
        D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(static_cast<float>(g.start.x),
                static_cast<float>(g.start.y)),
            D2D1::Point2F(static_cast<float>(g.end.x),
                static_cast<float>(g.end.y))),
        stopColl.Get(),
        &brush)))
        return;

    // 4. 计算要填充的矩形
    const D2D1_RECT_F rc = D2D1::RectF(
        static_cast<float>(layer.border_box.left()),
        static_cast<float>(layer.border_box.top()),
        static_cast<float>(layer.border_box.right()),
        static_cast<float>(layer.border_box.bottom()));

    // 5. 圆角判断
    auto& r = layer.border_radius;
    bool no_radius = r.top_left_x == litehtml::pixel_t(0) &&
        r.top_left_y == litehtml::pixel_t(0) &&
        r.top_right_x == litehtml::pixel_t(0) &&
        r.top_right_y == litehtml::pixel_t(0) &&
        r.bottom_right_x == litehtml::pixel_t(0) &&
        r.bottom_right_y == litehtml::pixel_t(0) &&
        r.bottom_left_x == litehtml::pixel_t(0) &&
        r.bottom_left_y == litehtml::pixel_t(0);

    if (no_radius)
        m_dc->FillRectangle(rc, brush.Get());
    else
    {
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            rc,
            static_cast<float>(r.top_left_x),
            static_cast<float>(r.top_left_y));
        m_dc->FillRoundedRectangle(rr, brush.Get());
    }
}

// ------------------------------------------------------------
// 径向渐变（原 SimpleContainer::draw_radial_gradient，SimpleContainer.cpp:2022-2096）
// ------------------------------------------------------------
void D2DBackend::draw_radial_gradient(
    const litehtml::background_layer::radial_gradient& g,
    const litehtml::background_layer& layer)
{
    Timer t("  draw_radial_gradient");
    if (!m_dc) return;

    // 1. 构造 D2D 色标
    std::vector<D2D1_GRADIENT_STOP> stops;
    stops.reserve(g.color_points.size());
    for (const auto& cp : g.color_points)
    {
        stops.push_back(D2D1::GradientStop(
            static_cast<float>(cp.offset),
            D2D1::ColorF(
                cp.color.red / 255.0f,
                cp.color.green / 255.0f,
                cp.color.blue / 255.0f,
                cp.color.alpha / 255.0f)));
    }

    // 2. 创建 stop collection
    ComPtr<ID2D1GradientStopCollection> stopColl;
    if (FAILED(m_dc->CreateGradientStopCollection(
        stops.data(),
        static_cast<UINT>(stops.size()),
        D2D1_GAMMA_2_2,
        D2D1_EXTEND_MODE_CLAMP,
        &stopColl)))
        return;

    // 3. 创建径向渐变画刷
    ComPtr<ID2D1RadialGradientBrush> brush;
    if (FAILED(m_dc->CreateRadialGradientBrush(
        D2D1::RadialGradientBrushProperties(
            D2D1::Point2F(static_cast<float>(g.position.x),
                static_cast<float>(g.position.y)), // 圆心
            D2D1::Point2F(0.0f, 0.0f),                  // 偏移（0,0）即可
            static_cast<float>(g.radius.x),                 // rx
            static_cast<float>(g.radius.y)),                // ry（保持圆形）
        stopColl.Get(),
        &brush)))
        return;

    // 4. 计算填充区域
    const D2D1_RECT_F rc = D2D1::RectF(
        static_cast<float>(layer.border_box.left()),
        static_cast<float>(layer.border_box.top()),
        static_cast<float>(layer.border_box.right()),
        static_cast<float>(layer.border_box.bottom()));

    // 5. 圆角判断
    auto& r = layer.border_radius;
    bool no_radius = r.top_left_x == litehtml::pixel_t(0) &&
        r.top_left_y == litehtml::pixel_t(0) &&
        r.top_right_x == litehtml::pixel_t(0) &&
        r.top_right_y == litehtml::pixel_t(0) &&
        r.bottom_right_x == litehtml::pixel_t(0) &&
        r.bottom_right_y == litehtml::pixel_t(0) &&
        r.bottom_left_x == litehtml::pixel_t(0) &&
        r.bottom_left_y == litehtml::pixel_t(0);

    if (no_radius)
        m_dc->FillRectangle(rc, brush.Get());
    else
    {
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            rc,
            static_cast<float>(r.top_left_x),
            static_cast<float>(r.top_left_y));
        m_dc->FillRoundedRectangle(rr, brush.Get());
    }
}

// ------------------------------------------------------------
// 锥形渐变（原 SimpleContainer::draw_conic_gradient，SimpleContainer.cpp:2179-2291）
// ------------------------------------------------------------
void D2DBackend::draw_conic_gradient(
    const litehtml::background_layer::conic_gradient& g,
    const litehtml::background_layer& layer)
{
    Timer t("  draw_conic_gradient");
    if (!m_dc) return;

    // 1. 计算填充矩形
    const D2D1_RECT_F rc = D2D1::RectF(
        static_cast<float>(layer.border_box.left()),
        static_cast<float>(layer.border_box.top()),
        static_cast<float>(layer.border_box.right()),
        static_cast<float>(layer.border_box.bottom()));

    const float w = rc.right - rc.left;
    const float h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    // 2. 生成位图大小（固定 512×512，可改）
    const UINT bmpSize = 512;
    const UINT stride = bmpSize * 4;

    // P2-4：先查缓存（键 = 设备上下文 + 角度 + 色标），命中则跳过逐像素重建
    ConicBmpKey conicKey{ m_dc.Get(), g.angle, g.color_points };
    ComPtr<ID2D1Bitmap> bmp;
    if (ComPtr<ID2D1Bitmap>* cached = find_conic_bmp(conicKey))
    {
        bmp = *cached;
    }
    if (!bmp)
    {
        std::vector<BYTE> pixels(bmpSize * bmpSize * 4, 0); // BGRA

        // 3. 逐像素填色
        for (UINT y = 0; y < bmpSize; ++y)
        {
            for (UINT x = 0; x < bmpSize; ++x)
            {
                // 归一化到 [-1,1]
                float nx = (x / float(bmpSize - 1)) * 2.0f - 1.0f;
                float ny = (y / float(bmpSize - 1)) * 2.0f - 1.0f;

                float angle = atan2f(ny, nx);          // -π..π
                angle += float(M_PI);                  // 0..2π
                angle = normalize_angle(angle + g.angle); // 支持全局旋转
                float t = angle / (2.0f * float(M_PI));   // 0..1

                litehtml::web_color c = sample_color(t, g.color_points);

                UINT idx = (y * bmpSize + x) * 4;
                pixels[idx + 0] = c.blue;
                pixels[idx + 1] = c.green;
                pixels[idx + 2] = c.red;
                pixels[idx + 3] = c.alpha;
            }
        }

        // 4. 创建 D2D 位图
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(m_dc->CreateBitmap(
            D2D1::SizeU(bmpSize, bmpSize),
            pixels.data(),
            stride,
            props,
            &bmp)))
            return;

        // 写入缓存（超过上限先整体清空；换书时 clear_device_caches 也会清）
        if (s_conicBmpCache.size() >= CONIC_BMP_CACHE_MAX) s_conicBmpCache.clear();
        s_conicBmpCache.emplace_back(std::move(conicKey), bmp);
    }

    // 5. 圆角判断
    auto& r = layer.border_radius;
    bool no_radius = r.top_left_x == litehtml::pixel_t(0) &&
        r.top_left_y == litehtml::pixel_t(0) &&
        r.top_right_x == litehtml::pixel_t(0) &&
        r.top_right_y == litehtml::pixel_t(0) &&
        r.bottom_right_x == litehtml::pixel_t(0) &&
        r.bottom_right_y == litehtml::pixel_t(0) &&
        r.bottom_left_x == litehtml::pixel_t(0) &&
        r.bottom_left_y == litehtml::pixel_t(0);

    // 6. 绘制
    m_dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (no_radius)
    {
        m_dc->DrawBitmap(bmp.Get(), rc);
    }
    else
    {
        // 用圆角矩形裁剪
        ComPtr<ID2D1Layer> layerPtr;
        m_dc->CreateLayer(nullptr, &layerPtr);
        m_dc->PushLayer(
            D2D1::LayerParameters(
                rc,
                nullptr,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                D2D1::IdentityMatrix(),
                1.0f,
                nullptr,
                D2D1_LAYER_OPTIONS_NONE),
            layerPtr.Get());

        m_dc->DrawBitmap(bmp.Get(), rc);

        m_dc->PopLayer();
    }
}

// ------------------------------------------------------------
// 列表标记（原 SimpleContainer::draw_list_marker，SimpleContainer.cpp:2293-2346）
// ------------------------------------------------------------
void D2DBackend::draw_list_marker(const litehtml::list_marker& marker)
{
    Timer t("  draw_list_marker");
    if (!m_dc) return;

    // 1. 基础信息
    const float x = static_cast<float>(marker.pos.x);
    const float y = static_cast<float>(marker.pos.y);
    const float sz = static_cast<float>(marker.pos.width);

    ComPtr<ID2D1SolidColorBrush> brush = getBrush(marker.color);
    if (!brush) { return; }

    m_dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    switch (marker.marker_type)
    {
    case litehtml::list_style_type_disc:
    {
        m_dc->FillEllipse(
            D2D1::Ellipse(D2D1::Point2F(x + sz * 0.5f, y + sz * 0.5f), sz * 0.5f, sz * 0.5f),
            brush.Get());
    }
    break;

    case litehtml::list_style_type_circle:
    {
        m_dc->DrawEllipse(
            D2D1::Ellipse(D2D1::Point2F(x + sz * 0.5f, y + sz * 0.5f), sz * 0.5f, sz * 0.5f),
            brush.Get(),
            sz * 0.1f); // 线宽
    }
    break;

    case litehtml::list_style_type_square:
    {
        const D2D1_RECT_F rc = D2D1::RectF(x, y, x + sz, y + sz);
        m_dc->FillRectangle(rc, brush.Get());
    }
    break;

    default:
        // 其他类型（decimal、lower-alpha 等）由文本层绘制，这里忽略
        break;
    }
}

// ------------------------------------------------------------
// 边框（原 SimpleContainer::draw_borders，SimpleContainer.cpp:2369-2526）
// ------------------------------------------------------------
void D2DBackend::draw_borders(const litehtml::borders& borders,
    const litehtml::position& draw_pos,
    bool root)
{
    Timer ti("  draw_borders");
    if (!m_dc) return;
    (void)root;
    // 1. 收集四边
    std::array<SideInfo, 4> sides = {
        SideInfo{ (float)borders.top.width,    borders.top.color,    borders.top.style },
        SideInfo{ (float)borders.right.width,  borders.right.color,  borders.right.style },
        SideInfo{ (float)borders.bottom.width, borders.bottom.color, borders.bottom.style },
        SideInfo{ (float)borders.left.width,   borders.left.color,   borders.left.style }
    };

    if (std::all_of(sides.begin(), sides.end(),
        [](const SideInfo& s) { return s.width <= 0; }))
        return;

    // 2. 建立工厂
    ComPtr<ID2D1Factory> factory;
    m_dc->GetFactory(&factory);

    // 3. 构造外轮廓
    auto build_rounded_rect = [&](float l, float t, float r, float b,
        const litehtml::border_radiuses& rad,
        ComPtr<ID2D1PathGeometry>& out) -> bool
    {
        ComPtr<ID2D1PathGeometry> geo;
        if (FAILED(factory->CreatePathGeometry(&geo))) return false;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geo->Open(&sink))) return false;

        float rtl = (float)rad.top_left_x, rtr = (float)rad.top_right_x;
        float rbr = (float)rad.bottom_right_x, rbl = (float)rad.bottom_left_x;

        sink->BeginFigure(D2D1::Point2F(l + rtl, t), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(r - rtr, t));
        if (rbr > 0) sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(r - rbr, b),
            D2D1::SizeF(rbr, rbr),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));

        if (rbl > 0) sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(l, b - rbl),
            D2D1::SizeF(rbl, rbl),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));

        if (rtl > 0) sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(l + rtl, t),
            D2D1::SizeF(rtl, rtl),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        out = std::move(geo);
        return true;
    };

    float l = (float)draw_pos.left();
    float t = (float)draw_pos.top();
    float r = (float)draw_pos.right();
    float b = (float)draw_pos.bottom();

    ComPtr<ID2D1PathGeometry> outer, inner;
    if (!build_rounded_rect(l, t, r, b, borders.radius, outer)) return;

    // 4. 内轮廓（统一用最小边宽）
    float minW = std::min({ sides[0].width, sides[1].width, sides[2].width, sides[3].width });
    litehtml::border_radiuses innerRad = borders.radius;
    innerRad.top_left_x = std::max(innerRad.top_left_x - minW, litehtml::pixel_t(0));
    innerRad.top_right_x = std::max(innerRad.top_right_x - minW, litehtml::pixel_t(0));
    innerRad.bottom_right_x = std::max(innerRad.bottom_right_x - minW, litehtml::pixel_t(0));
    innerRad.bottom_left_x = std::max(innerRad.bottom_left_x - minW, litehtml::pixel_t(0));

    if (!build_rounded_rect(l + sides[3].width, t + sides[0].width,
        r - sides[1].width, b - sides[2].width,
        innerRad, inner)) return;

    // 5. 创建边框几何 = outer - inner
    ComPtr<ID2D1PathGeometry> borderGeo;
    factory->CreatePathGeometry(&borderGeo);
    ComPtr<ID2D1GeometrySink> sink;
    borderGeo->Open(&sink);
    outer->CombineWithGeometry(inner.Get(), D2D1_COMBINE_MODE_EXCLUDE,
        nullptr, sink.Get());
    sink->Close();

    // 6. 画四边（按顺序 top/right/bottom/left）
    const std::array<const char*, 4> sideNames = { "top","right","bottom","left" };
    (void)sideNames;
    const std::array<float, 4> offsets = { 0, 0, 0, 0 }; // 预留
    (void)offsets;

    // 6-a 纯色简单实现：先整体填充背景色，再描边
    // 这里为了演示，只画四条独立路径，实际可优化
    for (int idx = 0; idx < 4; ++idx)
    {
        const SideInfo& side = sides[idx];
        if (side.width <= 0) continue;

        ComPtr<ID2D1SolidColorBrush> brush;
        D2D1_COLOR_F clr;
        switch (side.style)
        {
        case litehtml::border_style_groove:
            clr = AdjustColor(side.color, 0.75f); break;
        case litehtml::border_style_ridge:
            clr = AdjustColor(side.color, 1.25f); break;
        case litehtml::border_style_inset:
            clr = AdjustColor(side.color, 0.60f); break;
        case litehtml::border_style_outset:
            clr = AdjustColor(side.color, 1.40f); break;
        default:
            clr = D2D1::ColorF(side.color.red / 255.0f,
                side.color.green / 255.0f,
                side.color.blue / 255.0f,
                side.color.alpha / 255.0f);
        }
        m_dc->CreateSolidColorBrush(clr, &brush);

        // 为每条边单独构造路径（略繁琐，但保证独立颜色）
        ComPtr<ID2D1PathGeometry> sidePath;
        factory->CreatePathGeometry(&sidePath);
        ComPtr<ID2D1GeometrySink> sideSink;
        sidePath->Open(&sideSink);

        switch (idx)
        {
        case 0: // top
            sideSink->BeginFigure(D2D1::Point2F(l + borders.radius.top_left_x, t), D2D1_FIGURE_BEGIN_HOLLOW);
            sideSink->AddLine(D2D1::Point2F(r - borders.radius.top_right_x, t));
            break;
        case 1: // right
            sideSink->BeginFigure(D2D1::Point2F(r, t + borders.radius.top_right_x), D2D1_FIGURE_BEGIN_HOLLOW);
            sideSink->AddLine(D2D1::Point2F(r, b - borders.radius.bottom_right_x));
            break;
        case 2: // bottom
            sideSink->BeginFigure(D2D1::Point2F(r - borders.radius.bottom_right_x, b), D2D1_FIGURE_BEGIN_HOLLOW);
            sideSink->AddLine(D2D1::Point2F(l + borders.radius.bottom_left_x, b));
            break;
        case 3: // left
            sideSink->BeginFigure(D2D1::Point2F(l, b - borders.radius.bottom_left_x), D2D1_FIGURE_BEGIN_HOLLOW);
            sideSink->AddLine(D2D1::Point2F(l, t + borders.radius.top_left_x));
            break;
        }
        sideSink->EndFigure(D2D1_FIGURE_END_OPEN);
        sideSink->Close();

        // 描边
        m_dc->DrawGeometry(sidePath.Get(), brush.Get(), side.width);
    }
}

// ------------------------------------------------------------
// 圆角路径 / 裁剪栈（原 SimpleContainer::build_rounded_rect_path /
// set_clip / del_clip，SimpleContainer.cpp:2641-2730）
// ------------------------------------------------------------
bool D2DBackend::is_all_zero(const litehtml::border_radiuses& r)
{
    return r.top_left_x == litehtml::pixel_t(0) &&
        r.top_left_y == litehtml::pixel_t(0) &&
        r.top_right_x == litehtml::pixel_t(0) &&
        r.top_right_y == litehtml::pixel_t(0) &&
        r.bottom_right_x == litehtml::pixel_t(0) &&
        r.bottom_right_y == litehtml::pixel_t(0) &&
        r.bottom_left_x == litehtml::pixel_t(0) &&
        r.bottom_left_y == litehtml::pixel_t(0);
}

void D2DBackend::build_rounded_rect_path(
    ComPtr<ID2D1GeometrySink>& sink,
    const litehtml::position& pos,
    const litehtml::border_radiuses& bdr)
{
    float l = float(pos.left()), t = float(pos.top());
    float r = float(pos.right()), b = float(pos.bottom());

    float rtl = float(bdr.top_left_x);
    float rtr = float(bdr.top_right_x);
    float rbr = float(bdr.bottom_right_x);
    float rbl = float(bdr.bottom_left_x);

    sink->BeginFigure(D2D1::Point2F(l + rtl, t), D2D1_FIGURE_BEGIN_FILLED);

    // top edge
    sink->AddLine(D2D1::Point2F(r - rtr, t));
    if (rtr > 0) sink->AddArc(D2D1::ArcSegment(
        D2D1::Point2F(r, t + rtr), D2D1::SizeF(rtr, rtr),
        0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));

    // right edge
    sink->AddLine(D2D1::Point2F(r, b - rbr));
    if (rbr > 0) sink->AddArc(D2D1::ArcSegment(
        D2D1::Point2F(r - rbr, b), D2D1::SizeF(rbr, rbr),
        0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));

    // bottom edge
    sink->AddLine(D2D1::Point2F(l + rbl, b));
    if (rbl > 0) sink->AddArc(D2D1::ArcSegment(
        D2D1::Point2F(l, b - rbl), D2D1::SizeF(rbl, rbl),
        0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));

    // left edge
    sink->AddLine(D2D1::Point2F(l, t + rtl));
    if (rtl > 0) sink->AddArc(D2D1::ArcSegment(
        D2D1::Point2F(l + rtl, t), D2D1::SizeF(rtl, rtl),
        0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));

    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

void D2DBackend::push_clip(const litehtml::position& pos,
                           const litehtml::border_radiuses& bdr)
{
    Timer t("  set_clip");
    if (!m_dc) return;

    // 无圆角 → 矩形裁剪
    if (is_all_zero(bdr))
    {
        m_dc->PushAxisAlignedClip(
            D2D1::RectF(float(pos.left()), float(pos.top()),
                float(pos.right()), float(pos.bottom())),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        m_clipStack.emplace_back(nullptr);          // 标记为矩形
        return;
    }

    // 有圆角 → 用 PathGeometry + Layer
    ComPtr<ID2D1Factory> factory;
    m_dc->GetFactory(&factory);

    ComPtr<ID2D1PathGeometry> path;
    factory->CreatePathGeometry(&path);
    ComPtr<ID2D1GeometrySink> sink;
    path->Open(&sink);
    build_rounded_rect_path(sink, pos, bdr);        // 见上
    sink->Close();

    ComPtr<ID2D1Layer> layer;
    if (SUCCEEDED(m_dc->CreateLayer(nullptr, &layer)))
    {
        m_dc->PushLayer(
            D2D1::LayerParameters(D2D1::InfiniteRect(), path.Get()),
            layer.Get());
        m_clipStack.emplace_back(std::move(layer));
    }
}

void D2DBackend::pop_clip()
{
    Timer t("  del_clip");
    if (m_clipStack.empty()) return;
    if (m_clipStack.back())
        m_dc->PopLayer();           // 圆角
    else
        m_dc->PopAxisAlignedClip(); // 矩形
    m_clipStack.pop_back();
}

// ------------------------------------------------------------
// 缓存清理（原 SimpleContainer::clear() 的 m_d2dBmpCache / s_conicBmpCache /
// m_clipStack / m_brushPool 清理行）
// ------------------------------------------------------------
void D2DBackend::clear_device_caches()
{
    s_conicBmpCache.clear();   // P2-4：换书清空 conic 渐变位图缓存
    m_d2dBmpCache.clear();
    m_clipStack.clear();
    m_brushPool.clear();
}

// ------------------------------------------------------------
// 截图（原 SimpleContainer::save_screenshot 的设备读取 + PNG 落盘段，
// SimpleContainer.cpp:2971-3035；文件命名与 shot_diag 留在容器）
// ------------------------------------------------------------
bool D2DBackend::snapshot_png(const std::wstring& path)
{
    if (!m_dc || !m_targetBmp || !m_swapChain || m_w <= 0 || m_h <= 0) return false;

    // 1) D3D11：后台缓冲 → CPU 可读暂存纹理（Present 前调用，内容为当前帧）
    Microsoft::WRL::ComPtr<IDXGISurface> back;
    HRESULT hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    if (FAILED(hr)) return false;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    hr = back.As(&tex);
    if (FAILED(hr)) return false;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    tex->GetDevice(&d3d);
    if (!d3d) return false;
    d3d->GetImmediateContext(&ctx);
    D3D11_TEXTURE2D_DESC desc;
    tex->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> stagingTex;
    hr = d3d->CreateTexture2D(&desc, nullptr, &stagingTex);
    if (FAILED(hr)) return false;
    ctx->CopyResource(stagingTex.Get(), tex.Get());
    D3D11_MAPPED_SUBRESOURCE mr{};
    hr = ctx->Map(stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mr);
    if (FAILED(hr)) return false;

    // 2) GDI+ PNG 落盘（WIC WritePixels 在部分环境返回 0x88982F8C，弃用）
    bool ok = false;
    {
        Gdiplus::GdiplusStartupInput gsi;
        ULONG_PTR tok = 0;
        const Gdiplus::Status st0 = GdiplusStartup(&tok, &gsi, nullptr);
        do {
            if (st0 != Gdiplus::Ok) break;
            Gdiplus::Bitmap bmp(m_w, m_h, mr.RowPitch, PixelFormat32bppARGB, reinterpret_cast<BYTE*>(mr.pData));
            CLSID pngCls;
            if (FAILED(IIDFromString(L"{557CF406-1A04-11D3-9A73-0000F81EF32E}", &pngCls))) break;
            const Gdiplus::Status st = bmp.Save(path.c_str(), &pngCls, nullptr);
            ok = (st == Gdiplus::Ok);
        } while (false);
        Gdiplus::GdiplusShutdown(tok);
    }
    ctx->Unmap(stagingTex.Get(), 0);
    return ok;
}

// ------------------------------------------------------------
// 工厂
// ------------------------------------------------------------
std::unique_ptr<IRenderTarget> create_window_target(void* hwnd, IMetrics* metrics)
{
    return std::make_unique<D2DBackend>(reinterpret_cast<HWND>(hwnd), metrics);
}

} // namespace render
