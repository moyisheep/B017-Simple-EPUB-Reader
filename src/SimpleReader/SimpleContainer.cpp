#include "SimpleContainer.h"
#include "VirtualDoc.h"    // batch10 飞行记录仪：读 g_vd 的 m_height/m_workerBusy
#include "ToolsWin.h"      // E2：SetStatus/UpdateCache/w2a/a2w/GetMainFontName 平台件
#include <wincodec.h>
#include <d2d1_3.h>
#include <d3d11.h>
#include <gdiplus.h>
#include <fstream>
#include <cstdio>
#include <share.h>
#include <utf8_strings.h>   // D4：litehtml utf8<->utf32 转换（split_text 用）
#pragma comment(lib, "gdiplus.lib")
#include <algorithm>

// ---------- batch10 容器侧诊断通道（SCLOG） ----------
// 与 VirtualDoc 的 VDLOG（vd_bat10.log）独立：GUI 子进程 CWD 可能为空，
// 统一落 exe 目录，VD_DEBUG=1 时生效。用于字体句柄复用史（create/delete_font）
// 与 hit_test miss 归因（任务 1 / 任务 4 插桩）。
static FILE* sc_dbg_file()
{
    static FILE* f = nullptr;
    static bool init = false;
    if (!init) {
        init = true;
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe);
        const size_t slash = dir.find_last_of(L"/\\");
        if (slash != std::wstring::npos) dir = dir.substr(0, slash + 1);
        _wfopen_s(&f, (dir + L"vd_sc.log").c_str(), L"a");
    }
    return f;
}
static bool sc_dbg_on()
{
    static const bool on = [] {
        char b[8] = {};
        return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
    }();
    return on;
}
#define SCLOG(...) do { if (sc_dbg_on()) { FILE* f_ = sc_dbg_file(); if (f_) { \
    fprintf(f_, __VA_ARGS__); fflush(f_); } } } while (0)

// M-1（IMetrics 抽取）：trim_any / normalize_quotes / split_font_list /
// get_font_alias / InitDefaultFont / AddPrivateFont / BuildFontCollection /
// create_font / delete_font / text_width / getLayout / pt_to_px /
// get_default_font_* / PrintFontCollectionFontNames 已整体迁入
// render/DWriteMetrics.cpp；本文件 litehtml 度量回调全部为纯转发。

// M-2（IRenderTarget 抽取）：draw_text/draw_image/draw_solid_fill/三种渐变/
// draw_borders/draw_list_marker/set_clip/del_clip/brush 池/clip 栈/位图缓存/
// 交换链设备链/screenshot 设备读取已整体迁入 render/D2DBackend.cpp；
// 本文件绘制回调全部为纯转发，present 经 IRenderTarget 编排。

// D2D1::ColorF → web_color（8bit）：颜色通道统一为接口的 web_color；
// g_cfg 颜色多为 n/255 字面量（byte 精确），主题色经四舍五入（≤1/510 色差，
// 像素级不可见）
static litehtml::web_color web_color_of(const D2D1::ColorF& c)
{
    auto to_byte = [](float f) {
        const int v = std::lround(f * 255.0f);
        return static_cast<BYTE>(std::clamp(v, 0, 255));
    };
    return litehtml::web_color(to_byte(c.r), to_byte(c.g), to_byte(c.b), to_byte(c.a));
}

static ImgFmt detect_fmt(const uint8_t* d, size_t n, const char* ext)
{

    if (n >= 4 && memcmp(d, "\x89PNG", 4) == 0) return ImgFmt::PNG;
    if (n >= 2 && d[0] == 0xFF && d[1] == 0xD8)   return ImgFmt::JPEG;
    if (n >= 2 && d[0] == 'B' && d[1] == 'M')      return ImgFmt::BMP;
    if (n >= 6 && memcmp(d, "GIF87a", 6) == 0)    return ImgFmt::GIF;
    if (n >= 6 && memcmp(d, "GIF89a", 6) == 0)    return ImgFmt::GIF;
    if (n >= 4 && memcmp(d, "MM\x00*", 4) == 0)   return ImgFmt::TIFF;
    if (n >= 4 && memcmp(d, "II*\x00", 4) == 0)   return ImgFmt::TIFF;
    if (ext && strcmp(ext, "svg") == 0)       return ImgFmt::SVG;

    return ImgFmt::UNKNOWN;
}



static ImageFrame decode_img(const std::vector<uint8_t>& mf, const char* ext)
{
    ImageFrame frame;
    auto fmt = detect_fmt(mf.data(), mf.size(), ext);

    switch (fmt)
    {
    case ImgFmt::SVG:
    {
        auto doc = lunasvg::Document::loadFromData(
            reinterpret_cast<const char*>(mf.data()), mf.size());
        if (!doc) return {};

        lunasvg::Bitmap svgBmp = doc->renderToBitmap(g_cfg.document_width * 2);
        if (svgBmp.isNull()) return {};

        frame.width = svgBmp.width();
        frame.height = svgBmp.height();
        frame.stride = frame.width * 4;
        // batch31 修复：lunasvg Bitmap 原生 ARGB（字节序 BGRA），先转真 RGBA——
        // draw_image 接口契约 = RGBA straight（Skia/Software 按RGBA 消费；
        // D2D 回滚分支在后端内部自行转 BGRA）
        svgBmp.convertToRGBA();
        frame.rgba.assign(
            reinterpret_cast<const uint8_t*>(svgBmp.data()),
            reinterpret_cast<const uint8_t*>(svgBmp.data()) + frame.stride * frame.height);
        break;
    }

    default:
    {
        /* ---------- PNG/JPEG/BMP/... ---------- */
        int w, h, comp;
        stbi_uc* pixels = stbi_load_from_memory(
            mf.data(), static_cast<int>(mf.size()),
            &w, &h, &comp, 4);                 // 强制 4 通道 RGBA
        if (!pixels) return {};

        frame.width = w;
        frame.height = h;
        frame.stride = w * 4;
        // batch31 修复：stbi 原生输出即 RGBA，此前的 R/B 交换是误操作
        //（注释写"BGRA→RGBA"但实际把缓冲变成了 BGRA——恰与 D2D 的 B8G8R8A8
        // 位图格式互补才一直显示正常；Skia 按 RGBA 消费后红蓝互换）。
        // 缓冲语义以 draw_image 接口契约为准 = RGBA straight。
        frame.rgba.assign(pixels, pixels + frame.stride * h);
        stbi_image_free(pixels);
    }
    }
    return frame;
}




int64_t SimpleContainer::hit_test(float x, float y)
{

    for (const auto& line : m_lines)
        for (const auto& cb : line)
            if (x >= cb.rect.left && x <= cb.rect.right &&
                y >= cb.rect.top && y <= cb.rect.bottom)
                return cb.offset;

    // batch10 任务 4 插桩：miss 归因——m_lines 空（门控时序/未重绘）还是有盒
    // 但 y 错位（滚动后陈旧盒）。仅拖选/双击路径调用本函数，量可控
    size_t total = 0;
    for (const auto& line : m_lines) total += line.size();
    SCLOG("[SEL] miss x=%.1f y=%.1f lines=%zu boxes=%zu tick=%u\n",
        (double)x, (double)y, m_lines.size(), total, (unsigned)GetTickCount());
    return -1;
}

// ---------- P2-2 字符盒记录门控（文件级开关与时间戳：不能改头文件加成员，故放本 TU） ----------
// 逐字符 HitTestTextPosition 开销大，仅当“可能用到字符盒”的帧才记录：
//   拖选中 / 已有选区或查找命中 / 有待处理查找高亮 / 刚按下左键（双击取词依赖按下后那几帧的字符盒）。
// 纯文本 m_plainText 供 Ctrl+F 查找，不受门控影响、始终累积。
static bool  s_charBoxGateOn     = true;   // true=启用门控；false=恢复旧的“每帧记录”行为
static DWORD s_lastLButtonDownMs = 0;      // 最近一次左键按下时刻（双击间隔内保证字符盒可用）

void SimpleContainer::on_lbutton_down(int x, int y)
{

    s_lastLButtonDownMs = GetTickCount();
    m_selecting = true;
    m_sel_rects = {};
    m_selStart = m_selEnd = -1;
    UpdateCache();
    // batch10（E4）：字符盒门控时序修复。P2-2 门控下平时帧不收集字符盒
    // （m_lines 是旧帧甚至空），且滚动后旧盒 y 已错位——按下后第一次
    // mousemove 的 hit_test 全 miss 或命中错位 → 拖选不可用。此处强制一帧
    // 带盒重绘：m_selecting=true 使下一帧 needBoxes 成立，mousemove 前
    // 刷新字符盒（配合 on_mouse_move 的 m_lines 空守卫）。
    InvalidateRect(m_hwnd, nullptr, FALSE);
}


void SimpleContainer::on_mouse_move(int x, int y)
{


    if (m_selecting)
    {
        m_currentCursor = IDC_IBEAM;
        SetCursor(LoadCursor(nullptr, m_currentCursor));

        // batch10（E4）：字符盒未就绪（E4 的强制重绘帧尚未跑完）时跳过本次
        // 命中，等下一帧 m_lines 刷新后再继续——避免用空/旧盒产生错位选区。
        if (m_lines.empty())
        {
            SCLOG("[SEL] skip-empty-guard x=%d y=%d tick=%u\n", x, y, (unsigned)GetTickCount());
            return;
        }
        auto result = hit_test((float)x, (float)y);
        if (result >= 0)
        {
            if (m_selStart < 0) { m_selStart = result; }
            m_selEnd = result;
            m_sel_rects = {};
            for (const auto& row : get_selection_rows())
            {

                D2D1_RECT_F r = D2D1::RectF(
                    row.left, row.top, row.right, row.bottom);
                m_sel_rects.push_back(r);
            }
            for (auto& r : m_sel_rects)
            {
                // C-5 同类：m_sel_rects 是视图坐标（绘制期），失效区必须 ×(zoom*dpi_s)
                const litehtml::position vp(r.left, r.top, r.right - r.left, r.bottom - r.top);
                RECT rect = view_rect_to_screen(vp);
                InvalidateRect(m_hwnd, &rect, FALSE);
            }

        }

    }
    for (const auto& line : m_lines)
        for (const auto& cb : line)
            if (x >= cb.rect.left && x <= cb.rect.right &&
                y >= cb.rect.top && y <= cb.rect.bottom)
            {

                std::wstring txt = L"当前指向的文字：" + std::wstring(1, cb.ch) +
                    L", 对应字体：" + cb.familyName;
                SetStatus(STATUSBAR_HOVER_TEXT, txt.c_str());
                return;
            }
}

void SimpleContainer::on_mouse_wheel(float delta)
{

    if (m_selStart != m_selEnd && m_selStart >= 0 && m_selEnd >= 0)
    {

        for (auto& r : m_sel_rects)
        {
            r.bottom += delta;
            r.top += delta;
        }
    }

}

void SimpleContainer::on_lbutton_up()
{

    m_sel_text = get_selection_text();
    // batch10 任务 4 插桩：拖选结果直接落盘（start/end/文本长度），
    // 与 [SEL] miss/skip 行共同构成拖选链路的可重复判定证据
    SCLOG("[SEL] up start=%lld end=%lld text_len=%zu tick=%u\n",
        (long long)m_selStart, (long long)m_selEnd, m_sel_text.size(),
        (unsigned)GetTickCount());
    m_selecting = false;

    m_currentCursor = IDC_ARROW;
    SetCursor(LoadCursor(nullptr, m_currentCursor));
    for (auto& r : m_sel_rects)
    {
        // C-5 同类：同上，视图坐标 -> 物理失效区
        const litehtml::position vp(r.left, r.top, r.right - r.left, r.bottom - r.top);
        RECT rect = view_rect_to_screen(vp);
        InvalidateRect(m_hwnd, &rect, FALSE);
    }
}
void SimpleContainer::copy_to_clipboard()
{
    if (m_sel_text.empty()) return;

    const size_t bufSize = (m_sel_text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bufSize)) {
        if (wchar_t* dst = static_cast<wchar_t*>(GlobalLock(hMem))) {
            wcscpy_s(dst, m_sel_text.size() + 1, m_sel_text.c_str());
            GlobalUnlock(hMem);

            if (OpenClipboard(g_hWnd)) {
                EmptyClipboard();
                SetClipboardData(CF_UNICODETEXT, hMem);
                CloseClipboard();
            }
            else {
                GlobalFree(hMem);
            }
        }
        else {
            GlobalFree(hMem);
        }
    }
}

std::vector<RECT> SimpleContainer::get_selection_rows() const
{
    std::vector<RECT> rows;
    if (m_selStart == m_selEnd) return rows;

    const size_t start = std::min(m_selStart, m_selEnd);
    const size_t end = std::max(m_selStart, m_selEnd) + 1;

    /* 1. 先按原逻辑收集每一“词”的矩形 */
    for (const auto& line : m_lines)
    {
        if (line.empty()) continue;

        const size_t lineFirst = line.front().offset;
        const size_t lineLast = line.back().offset;
        if (lineLast < start || lineFirst >= end) continue;

        size_t idx0 = 0;
        while (idx0 < line.size() && line[idx0].offset < start) ++idx0;

        size_t idx1 = line.size() - 1;
        while (idx1 != static_cast<size_t>(-1) && line[idx1].offset >= end) --idx1;

        if (idx0 > idx1) continue;

        const D2D1_RECT_F& r0 = line[idx0].rect;
        const D2D1_RECT_F& r1 = line[idx1].rect;

        RECT row;
        row.left = static_cast<LONG>(r0.left);
        row.top = static_cast<LONG>(r0.top);
        row.right = static_cast<LONG>(r1.right);
        row.bottom = static_cast<LONG>(std::max(r0.bottom, r1.bottom));
        rows.push_back(row);
    }

    /* 2. 把同一水平行的矩形横向合并（最小改动） */
    if (rows.empty()) return rows;

    std::vector<RECT> merged;
    RECT cur = rows.front();

    for (size_t i = 1; i < rows.size(); ++i)
    {
        const RECT& r = rows[i];
        // 同一行：top 差值 ≤ 1 像素
        if (std::abs(r.top - cur.top) <= 1)
        {
            cur.left = std::min(cur.left, r.left);
            cur.right = std::max(cur.right, r.right);
            cur.bottom = std::max(cur.bottom, r.bottom);
        }
        else
        {
            merged.push_back(cur);
            cur = r;
        }
    }
    merged.push_back(cur);
    return merged;
}

std::wstring SimpleContainer::get_selection_text() const
{
    if (m_selStart == m_selEnd)
        return L"";

    // 确保选区不越界
    const size_t start = std::min(m_selStart, m_selEnd);
    const size_t end = std::min(std::max(m_selStart, m_selEnd) + 1, static_cast<int64_t>(m_plainText.size()));

    if (start >= end)
        return L"";

    //OutputDebugStringW(m_plainText.c_str());

    // 直接使用substr安全地获取子字符串
    return m_plainText.substr(start, end - start);
}

// 截图诊断（实现见 save_screenshot 附近）
static void shot_diag(const char* step, HRESULT hr);

void SimpleContainer::present(float x, float y, litehtml::position* clip)
{
    // B1 性能：每帧 _fsopen 文件日志已删除（空文件名本就恒失败，却每帧 2-3 次
    // 系统调用）；计时埋点见 Timer.h（无开销空实现）
    std::unique_ptr<Timer> timer = std::make_unique<Timer>("【绘制耗时】");


    m_lines.clear();
    m_plainText.clear();

    // BATCH9：交换链为 FLIP_DISCARD——Present 后后台缓冲内容不保证保留。
    // 若按失效区做部分重绘，未重绘区域会被翻成未定义内容（实测：hover 局部
    // 失效后整页被擦成空白）。因此本函数恒整帧重绘；clip 参数仅保留接口
    // 兼容，实际统一扩展为全视口（口径仍由 doc_scale 变换保证）。
    const float k_fix = doc_scale();
    litehtml::position full_clip(
        static_cast<litehtml::pixel_t>(0.0f),
        static_cast<litehtml::pixel_t>(0.0f),
        static_cast<litehtml::pixel_t>((float)m_w / k_fix),
        static_cast<litehtml::pixel_t>((float)m_h / k_fix));
    litehtml::position* eff = &full_clip;
    (void)clip;

    // ---------------- M-2：帧生命周期与绘制主体经 IRenderTarget ----------------
    // begin = BeginDraw + SetDpi（C-6 每帧）+ 变换保存 + 文本 AA；
    // set_transform_scale = 原 Scale(m_zoom_factor)；
    // clear_background = 原背景画刷填充；present = 原 swapChain->Present(1,0)。
    if (!m_rt) return;
    m_rt->begin(m_w, m_h);
    m_rt->set_transform_scale(m_zoom_factor, m_zoom_factor, 0.0f, 0.0f);

    // 背景（原 FillRectangle(rc, m_backgroundBrush)；画刷经后端画刷池按色缓存）
    m_rt->clear_background(web_color_of(g_cfg.background_color));

    // P1 分页：灰底 + 白色内容列（文档坐标系绘制，随缩放/居中自然对齐）
    if (g_cfg.page_mode)
    {
        // 原画刷色 D2D1::ColorF(0.86f,0.86f,0.88f,1.0f) / (1,1,1,1) 的 8bit 等价值
        static const litehtml::web_color kPageBack(219, 219, 224, 255);
        static const litehtml::web_color kPageWhite(255, 255, 255, 255);
        m_rt->fill_rect(-50000.0f, -50000.0f, 100000.0f, 100000.0f, kPageBack);
        const float cw = (float)g_cfg.page_content_w();
        // 白纸列必须与正文一起按 g_center_offset 平移，否则正文居中而纸面留在原点
        // （纸面看似贴左、正文跑到灰底上）。x 为文档坐标，随 Scale(zoom) 生效。
        m_rt->fill_rect(x - 60.0f, -50000.0f, cw + 120.0f, 100000.0f, kPageWhite);
    }

    // ---------------- batch10 飞行记录仪（帧级自检，覆盖 m_docs 空与非空两态） ----------------
    static FILE* s_flight = nullptr;
    static unsigned s_frame = 0;
    ++s_frame;
    const float ctopF = static_cast<float>(eff->top());
    const float cbottomF = static_cast<float>(eff->bottom());
    size_t cacheCnt = 0;
    float heightVirt = -1.0f;
    int workerBusy = -1;
    if (g_vd) {
        cacheCnt = g_vd->m_doc_cache.size();
        heightVirt = g_vd->m_height;
        workerBusy = (int)g_vd->m_workerBusy.load(std::memory_order_acquire);
    }
    auto flight_open = [&]() {
        if (!s_flight) {
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            std::wstring dir(exe);
            const size_t slash = dir.find_last_of(L"/\\");
            if (slash != std::wstring::npos) dir = dir.substr(0, slash + 1);
            _wfopen_s(&s_flight, (dir + L"vd_flight.log").c_str(), L"a");
        }
        return s_flight;
    };
    // BLANK 判定：
    //  A) m_docs 空、但 worker 的 m_doc_cache 非空 → adopt 断链（快照未送达）
    //  B) m_docs 非空、视口（doc 坐标）与所有章覆盖区间无交集 → 滚出覆盖范围
    const bool blankA = m_docs.empty() && cacheCnt > 0 && this == g_cMain.get();
    bool anyDrawn = false;
    if (!m_docs.empty())
    {
        for (size_t i = 0; i < m_docs.size(); ++i)
        {
            if (!m_docs[i]) continue;
            const float tp = m_doc_prefix[i];
            if (tp + m_doc_heights[i] + y < ctopF || tp + y > cbottomF) continue;
            // batch10（D-off）：章绘制偏移修复。外层裁剪用 [tp+y, tp+h+y]（章 i 的
            // 全局 doc span = prefix[i] + local，与 doc_at_y/hit_test 坐标约定一致），
            // 绘制偏移却传 y - tp：章 i 文本实际画在 local - offsetY - prefix[i]，
            // 比正确位置（local + prefix[i] - offsetY）高 2×prefix[i]。第 0 章前缀为 0
            // 不受影响，滚入第 1 章后文本逐章上移、全部落到视口外 → 滚轮滚动空白
            //（BLANK 启发式探测不到：外层裁剪恒通过 → anyDrawn=true 假阴性）；
            // 同根因使滚轮后拖选无字符盒（帧尾插桩 lines=0 boxes=0 实证）。
            // 改为 y + tp 后绘制/裁剪/命中三处口径一致。
            // M-2：回调 hdc 契约丢弃（绘制实现自持渲染目标），传 0。
            m_docs[i]->draw(0, x, y + tp, eff);
            anyDrawn = true;
        }
    }
    else if (m_doc)
    {
        m_doc->draw(0, x, y, eff);
    }
    const bool blankB = !m_docs.empty() && !anyDrawn && cbottomF > ctopF && this == g_cMain.get();
    // GAP：相邻 adopt 章覆盖区间空洞（prefix 与 height 由 adopt_docs 重建，
    // 数学上 prefix[i+1]==prefix[i]+height[i]，防御性实测 adopt 数据源一致性）
    float gap = 0.0f;
    for (size_t i = 0; i + 1 < m_doc_heights.size(); ++i) {
        const float hole = m_doc_prefix[i + 1] - (m_doc_prefix[i] + m_doc_heights[i]);
        if (hole > gap) gap = hole;
    }
    const bool gapEvt = gap > 2.0f && this == g_cMain.get();
    // GAP-2（batch10 接续）：prefix 表与章实际高度漂移/重叠检测。adopt_docs 用
    // worker 上报的 m_doc_heights 重建 prefix，若章在 adopt 后因异步图片/重排
    // 变高（doc->height() 不再等于登记高度），prefix 表整体错位 → 后续章重叠
    // （负 hole）或章间接缝（正 hole）。存表高度与实际高度差 >2px 即记 [GAP2]。
    float gap2 = 0.0f;
    for (size_t i = 0; i < m_docs.size() && i < m_doc_heights.size(); ++i) {
        if (!m_docs[i]) continue;
        const float actual = static_cast<float>(m_docs[i]->height());
        const float d = actual - m_doc_heights[i];
        if (d > gap2) gap2 = d;
        if (d < -gap2) gap2 = -d;   // 取绝对值最大者
    }
    const bool gap2Evt = gap2 > 2.0f && this == g_cMain.get();
    // 心跳：每 120 帧一条完整状态。原 600 帧间隔 >520 格压测总帧数（约 570 帧），
    // 心跳全程不触发 → 飞行日志无法证明插桩存活（batch10 复测结论）
    const bool heartbeat = (s_frame % 120) == 0 && this == g_cMain.get();
    if ((blankA || blankB || gapEvt || gap2Evt || heartbeat) && cbottomF > ctopF) {
        if (FILE* f = flight_open()) {
            if (blankA)
                fprintf(f, "[BLANK-A] frame=%u tick=%u offsetY=%.1f clipDoc=[%.1f..%.1f] "
                    "adopted=0 cache=%zu heightVirt=%.1f busy=%d\n",
                    s_frame, (unsigned)GetTickCount(), (double)(-y), (double)ctopF, (double)cbottomF,
                    cacheCnt, (double)heightVirt, workerBusy);
            if (blankB) {
                fprintf(f, "[BLANK-B] frame=%u tick=%u offsetY=%.1f clipDoc=[%.1f..%.1f] "
                    "docs=%zu sumH=%.1f heightVirt=%.1f busy=%d prefixes=",
                    s_frame, (unsigned)GetTickCount(), (double)(-y), (double)ctopF, (double)cbottomF,
                    m_docs.size(),
                    (double)(m_doc_prefix.empty() ? 0.0 : m_doc_prefix.back()),
                    (double)heightVirt, workerBusy);
                for (size_t i = 0; i < m_doc_heights.size() && i < 16; ++i)
                    fprintf(f, "%.0f+%.0f ", (double)m_doc_prefix[i], (double)m_doc_heights[i]);
                fprintf(f, "\n");
            }
            if (gapEvt)
                fprintf(f, "[GAP] frame=%u maxHole=%.1f docs=%zu\n", s_frame, (double)gap, m_docs.size());
            if (gap2Evt)
                fprintf(f, "[GAP2] frame=%u tick=%u maxDrift=%.1f docs=%zu heights=",
                    s_frame, (unsigned)GetTickCount(), (double)gap2, m_docs.size());
            if (gap2Evt) {
                for (size_t i = 0; i < m_docs.size() && i < m_doc_heights.size() && i < 16; ++i)
                    fprintf(f, "%.0f/%.0f ", (double)m_doc_heights[i],
                        m_docs[i] ? (double)m_docs[i]->height() : -1.0);
                fprintf(f, "\n");
            }
            if (heartbeat)
                fprintf(f, "[HB] frame=%u tick=%u offsetY=%.1f adopted=%zu cache=%zu sumH=%.1f "
                    "heightVirt=%.1f busy=%d\n",
                    s_frame, (unsigned)GetTickCount(), (double)(-y), m_docs.size(), cacheCnt,
                    (double)(m_doc_prefix.empty() ? 0.0 : m_doc_prefix.back()),
                    (double)heightVirt, workerBusy);
            fflush(f);
        }
    }
    // batch10 接续：删除飞行记录仪引入的重复绘制分支——单文档模式的 draw 已在
    // 上方 `else if (m_doc)` 执行过，此处原 else-if 使其每帧画两遍（性能减半、
    // 且心跳帧/普通帧绘制次数不一致），并使心跳帧落空时绘制路径分叉

    // 高亮选中行（原 FillRectangle(r, m_selBrush)；色 = g_cfg.highlight_color_d2d
    // = (238,165,102, 0.4) 的 8bit 等价 (238,165,102,102)）
    if (m_selStart != m_selEnd && m_selStart >= 0 && m_selEnd >= 0)
    {
        static const litehtml::web_color kHighlight(238, 165, 102, 102);
        for (const auto& r : m_sel_rects)
        {
            m_rt->fill_rect(r.left, r.top, r.right - r.left, r.bottom - r.top, kHighlight);
        }
    }

    // 恢复矩阵 + EndDraw（设备丢失登记于后端，present 时跳过交换链呈现）
    m_rt->reset_transform();
    m_rt->end();

    // batch10 任务 4 插桩：拖选期间每帧帧尾快照——证明 paint 是否发生、
    // 字符盒是否收集（m_lines 行数）、选区端点推进情况
    if (m_selecting) {
        size_t totBoxes = 0;
        for (const auto& line : m_lines) totBoxes += line.size();
        SCLOG("[SEL] frame-end lines=%zu boxes=%zu sel=%lld..%lld clipDoc=[%.0f..%.0f] tick=%u\n",
            m_lines.size(), totBoxes, (long long)m_selStart, (long long)m_selEnd,
            (double)ctopF, (double)cbottomF, (unsigned)GetTickCount());
    }

    // 截图：在 Present 之前捕获（flip 交换链 Present 后后台缓冲内容不可靠）
    if (m_shotPending) {
        m_shotPending = false;
        const bool okshot = save_screenshot(m_shotFile.c_str());
        shot_diag(okshot ? "manual_shot" : "manual_fail", 0);
        m_shotFile.clear();
    }
    {
        static bool s_shotInit = false;
        static std::wstring s_shotPath;
        static ULONGLONG s_startTick = 0;
        if (!s_shotInit) {
            s_shotInit = true;
            shot_diag("hook_init", 0);
            char buf[MAX_PATH] = {};
            if (GetEnvironmentVariableA("SIMPLEADER_SHOT_PATH", buf, MAX_PATH) > 0) {
                const int wlen = MultiByteToWideChar(CP_UTF8, 0, buf, -1, nullptr, 0);
                s_shotPath.resize(static_cast<size_t>(wlen));
                MultiByteToWideChar(CP_UTF8, 0, buf, -1, s_shotPath.data(), wlen);
                while (!s_shotPath.empty() && s_shotPath.back() == L'\0') s_shotPath.pop_back();
            }
            s_startTick = GetTickCount64();
        }
        // 时间触发：首次 present 2.5 秒后截一张（此时章节已渲染完成）
        if (!s_shotPath.empty() && this == g_cMain.get() && has_doc() && GetTickCount64() - s_startTick > 2500) {
            char gbuf[160];
            sprintf_s(gbuf, "geo w=%d h=%d zoom=%.3f cx=%.1f pw=%.1f", m_w, m_h, (double)m_zoom_factor, (double)g_center_offset, (double)g_cfg.page_phys_w() * m_zoom_factor);
            shot_diag(gbuf, 0);
            shot_diag("fire", 0);
            const bool okshot = save_screenshot(s_shotPath.c_str());
            shot_diag(okshot ? "save_true" : "save_false", 0);
            s_shotPath.clear();   // 每次运行仅自动截一张
        }
    }

    // 呈现（后端内部按 end() 的设备丢失登记决定是否跳过——原 hr 早退路径）
    m_rt->present();

    // 待处理高亮（搜索跳转后，在当前视口坐标下选中匹配文本）
    if (!m_pending_highlight.empty()) {
        std::wstring q = std::move(m_pending_highlight);
        m_pending_highlight.clear();
        find_and_select(q, 0);
    }

    // P2-2 门控补算：find_next 直接命中时字符盒尚缺、m_sel_rects 为空，
    // 等本帧字符盒记录完成后再按选区偏移补算高亮矩形。
    if (m_selStart >= 0 && m_selEnd >= 0 && m_selStart != m_selEnd &&
        m_sel_rects.empty() && !m_lines.empty())
    {
        for (const auto& row : get_selection_rows())
            m_sel_rects.push_back(D2D1::RectF(row.left, row.top, row.right, row.bottom));
    }

    timer.reset();
    TimerOutput::Instance().print();

}


void SimpleContainer::clear_selection()
{
    m_selStart = m_selEnd = -1;
    m_selecting = false;
    m_sel_delta = 0;
    m_sel_rects = {};
    // P2-2 门控：选区释放后清空字符盒/纯文本缓存，避免过期数据被命中测试/复制误用
    m_lines.clear();
    m_plainText.clear();
}

// 主题切换：按 g_cfg.background_color 重建背景画刷并重绘
void SimpleContainer::apply_theme()
{
    // M-2：背景画刷迁 D2DBackend 画刷池（按颜色键缓存，主题色变化后下一帧
    // clear_background 自动取新色），此处仅触发重绘
    InvalidateRect(m_hwnd, nullptr, TRUE);
}

// 从当前选区末尾继续查找下一个（无选区则从头）
bool SimpleContainer::find_next(const std::wstring& query)
{
    size_t from = (m_selEnd >= 0) ? (size_t)m_selEnd + 1 : 0;
    return find_and_select(query, from);
}

// 在纯文本中查找并选中（大小写不敏感，from 为起始字符偏移）。命中返回 true。
bool SimpleContainer::find_and_select(const std::wstring& query, size_t from)
{
    if (query.empty() || m_plainText.empty()) return false;
    std::wstring hay = m_plainText;
    std::wstring needle = query;
    for (auto& c : hay) c = towlower(c);
    for (auto& c : needle) c = towlower(c);
    size_t pos = hay.find(needle, std::min(from, hay.size()));
    if (pos == std::wstring::npos) return false;

    m_selStart = (int64_t)pos;
    m_selEnd = (int64_t)(pos + needle.size()) - 1;
    m_sel_rects.clear();
    for (const auto& row : get_selection_rows())
        m_sel_rects.push_back(D2D1::RectF(row.left, row.top, row.right, row.bottom));
    m_sel_text = get_selection_text();
    UpdateCache();
    return true;
}


void SimpleContainer::on_lbutton_dblclk(int x, int y)
{
    if (m_plainText.empty() || m_lines.empty()) return;

    /* 1. 字符偏移 */
    size_t clickPos = hit_test(x, y);
    if (clickPos == size_t(-1) || clickPos >= m_plainText.size())
        return;

    /* 2. 在 m_lines 里找到当前行 */
    size_t lineStart = 0, lineEnd = 0;
    for (const auto& line : m_lines)
    {
        if (line.empty()) continue;
        lineStart = line.front().offset;
        lineEnd = line.back().offset + 1;   // [start , end)
        if (clickPos >= lineStart && clickPos < lineEnd)
            break;
    }
    if (lineEnd <= lineStart) return;   // 没找到行

    /* 3. 自定义“选词”：空格/制表/换行 + ASCII 标点视为分隔符 */
    auto isDelimiter = [](unsigned char c) -> bool
    {
        return std::isspace(c) || std::ispunct(c);
    };

    /* 3.1 找词起始 */
    size_t wordStart = clickPos;
    while (wordStart > lineStart && !isDelimiter(m_plainText[wordStart - 1]))
        --wordStart;

    /* 3.2 找词结束 */
    size_t wordEnd = clickPos;
    while (wordEnd < lineEnd && !isDelimiter(m_plainText[wordEnd]))
        ++wordEnd;

    if (wordStart >= wordEnd) return;

    /* 4. 裁剪首尾空格/标点（可选，与 ICU 版本保持一致） */
    while (wordStart < wordEnd && isDelimiter(m_plainText[wordStart]))
        ++wordStart;
    while (wordEnd > wordStart && isDelimiter(m_plainText[wordEnd - 1]))
        --wordEnd;

    if (wordStart >= wordEnd) return;

    /* 5. 更新选区 */
    m_selStart = wordStart;
    m_selEnd = wordEnd - 1;
    if (m_selStart != m_selEnd && m_selStart >= 0 && m_selEnd >= 0)
    {

        for (const auto& row : get_selection_rows())
        {

            D2D1_RECT_F r = D2D1::RectF(
                row.left, row.top, row.right, row.bottom);
            m_sel_rects.push_back(r);
        }
    }
    m_sel_text = get_selection_text();
    UpdateCache();
}
//void SimpleContainer::on_lbutton_dblclk(int x, int y)
//{
//    if (m_plainText.empty() || m_lines.empty()) return;
//    /* 1. 字符偏移 */
//    size_t clickPos = hit_test(x, y);
//    if (clickPos == size_t(-1) || clickPos >= m_plainText.size())
//        return;
//
//    /* 2. 在 m_lines 里找到当前行 */
//    size_t lineStart = 0, lineEnd = 0;
//    for (const auto& line : m_lines)
//    {
//        if (line.empty()) continue;
//        lineStart = line.front().offset;
//        lineEnd = line.back().offset + 1;   // [start , end)
//        if (clickPos >= lineStart && clickPos < lineEnd)
//            break;
//    }
//    if (lineEnd <= lineStart) return;   // 没找到行
//
//    /* 3. 在这一行里用 ICU 选词 */
//    icu::UnicodeString us(m_plainText.data(), m_plainText.size());
//    const UChar* buf = us.getBuffer();
//
//    UErrorCode err = U_ZERO_ERROR;
//    UBreakIterator* wordBI = ubrk_open(
//        UBRK_LINE, nullptr,
//        buf + lineStart,
//        static_cast<int32_t>(lineEnd - lineStart),
//        &err);
//    if (U_FAILURE(err)) return;
//
//    int32_t relPos = static_cast<int32_t>(clickPos - lineStart);
//
//    int32_t wordStartRel = ubrk_preceding(wordBI, relPos);
//    if (wordStartRel == UBRK_DONE) wordStartRel = 0;
//
//    int32_t wordEndRel = ubrk_following(wordBI, relPos);
//    if (wordEndRel == UBRK_DONE) wordEndRel = lineEnd - lineStart;
//
//    ubrk_close(wordBI);
//
//    int32_t wordStart = lineStart + wordStartRel;
//    int32_t wordEnd = lineStart + wordEndRel;
//
//    /* 4. 裁剪首尾空格/标点 */
//    auto isVisible = [](UChar32 c) {
//        return !u_isspace(c) && (u_isalnum(c) || c == 0x2019);
//        };
//
//    while (wordStart < wordEnd) {
//        UChar32 c; int32_t idx = wordStart;
//        U16_NEXT(buf, idx, wordEnd, c);
//        if (isVisible(c)) break;
//        wordStart = idx;
//    }
//    while (wordEnd > wordStart) {
//        UChar32 c; int32_t idx = wordEnd;
//        U16_PREV(buf, wordStart, idx, c);
//        if (isVisible(c)) { wordEnd = idx + U16_LENGTH(c); break; }
//        wordEnd = idx;
//    }
//
//    if (wordStart >= wordEnd) return;
//
//    /* 5. 更新选区 */
//    m_selStart = static_cast<size_t>(wordStart);
//    m_selEnd = static_cast<size_t>(wordEnd);
//    if (m_selStart != m_selEnd && m_selStart >= 0 && m_selEnd >= 0)
//    {
//
//        for (const auto& row : get_selection_rows())
//        {
//
//            D2D1_RECT_F r = D2D1::RectF(
//                row.left, row.top, row.right, row.bottom);
//            m_sel_rects.push_back(r);
//        }
//    }
//    m_sel_text = get_selection_text();
//    //UpdateCache();
//}





bool SimpleContainer::isImageCached(std::string src)
{
    std::lock_guard<std::mutex> lock(m_imgCacheMutex);
    if (m_img_cache.contains(src)) return true;
    return false;
}

void SimpleContainer::addImageCache(std::string hash, std::string svg)
{
    std::lock_guard<std::mutex> lock(m_imgCacheMutex);
    auto doc = lunasvg::Document::loadFromData(svg);
    if (!doc) return;

    lunasvg::Bitmap svgBmp = doc->renderToBitmap();
    if (svgBmp.isNull()) return;

    svgBmp.convertToRGBA();   // batch31 修复：lunasvg 原生 BGRA → 真 RGBA（接口契约）
    ImageFrame frame;
    frame.width = svgBmp.width();
    frame.height = svgBmp.height();
    frame.stride = frame.width * 4;
    frame.rgba.assign(
        reinterpret_cast<const uint8_t*>(svgBmp.data()),
        reinterpret_cast<const uint8_t*>(svgBmp.data()) + frame.stride * frame.height);

    img_cache_store(hash, std::move(frame));   // B5：统一记账入口
}







void SimpleContainer::clear_background()
{
    // M-2：BeginDraw/Clear/EndDraw 本体迁 render::D2DBackend::clear_now
    if (m_rt) m_rt->clear_now(web_color_of(g_cfg.background_color));
}

void SimpleContainer::build_font_index(const std::string& tempDir)
{
    if (!m_book) { return; }

    // 2. 正则（静态：只编译一次）
    static const std::regex rx_face(R"(@font-face\s*\{([^}]*)\})", std::regex::icase | std::regex::optimize);
    static const std::regex rx_fam(R"(font-family\s*:\s*['"]?([^;'"}]+)['"]?)", std::regex::icase | std::regex::optimize);
    static const std::regex rx_url(R"(url\s*\(\s*['"]?([^)'"]+)['"]?\s*\))", std::regex::icase | std::regex::optimize);
    static const std::regex rx_loc(R"(local\s*\(\s*['"]?([^)'"]+)['"]?\s*\))", std::regex::icase | std::regex::optimize);
    static const std::regex rx_w(R"(font-weight\s*:\s*(\d+|bold))", std::regex::icase | std::regex::optimize);
    static const std::regex rx_i(R"(font-style\s*:\s*(italic|oblique))", std::regex::icase | std::regex::optimize);

    // 3. 遍历所有 CSS

    for (const auto& item : m_book->get_ocf_package().manifest)
    {
        if (item.media_type != "text/css") continue;

        auto cssFile = m_book->get_binary("", item.href);
        std::string css_dir = fs::path(item.href).parent_path().generic_string();
        if (cssFile.empty()) continue;

        std::string css{ (char*)cssFile.data(), cssFile.size() };

        for (std::sregex_iterator it(css.begin(), css.end(), rx_face), end; it != end; ++it)
        {
            std::string block = it->str();
            std::smatch m;

            std::string family;
            std::vector<std::string> paths;   // 可能多个 src
            int weight = 400;
            bool italic = false;

            // family
            if (std::regex_search(block, m, rx_fam)) family = m[1];

            // weight / style
            if (std::regex_search(block, m, rx_w))
            {
                if (m[1] == "bold" || m[1] == "700") weight = 700;
                else
                {
                    // 防御异常数值（std::stoi 可能抛 out_of_range）
                    try { weight = std::stoi(m[1]); }
                    catch (...) { weight = 400; }
                    if (weight < 1 || weight > 1000) weight = 400;
                }
            }
            if (std::regex_search(block, m, rx_i)) italic = true;

            // 解析 src 中所有 url(...) 
            for (std::sregex_iterator srcIt(block.begin(), block.end(), rx_url), srcEnd; srcIt != srcEnd; ++srcIt)
            {
                std::string url = (*srcIt)[1];

                // 跳过网络字体
                if (url.starts_with("http://") || url.starts_with("https://"))
                    continue;

                // 去掉 query/fragment
                if (auto pos = url.find('?'); pos != std::string::npos) url.erase(pos);
                if (auto pos = url.find('#'); pos != std::string::npos) url.erase(pos);

                // 保留扩展名
                std::string ext = ".ttf";
                if (auto dot = url.rfind('.'); dot != std::string::npos)
                {
                    ext = url.substr(dot);
                    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
                    static const std::unordered_set<std::string> ok{ ".ttf", ".otf", ".woff", ".woff2", ".ttc" };
                    if (!ok.contains(ext)) ext = ".ttf";
                }

                // 解压
                auto fontFile = m_book->get_binary(css_dir, url);
                if (fontFile.empty()) continue;

                std::string hashHex = blake3_hex(fontFile);   // 32 字节 → 64 字符
                std::string tempFont = tempDir + hashHex + ext;    // 例如：a1b2c3...ff.woff2
                // 2. 如果文件已存在，直接记录路径，不再写盘
                if (fs::exists(tempFont.c_str()))
                {
                    paths.push_back(tempFont);   // 已缓存
                    m_font_path.push_back(tempFont);
                    continue;
                }
                std::ofstream outFile(tempFont, std::ios::binary);
                if (!outFile) {
                    //std::cerr << "无法打开二进制文件" << std::endl;
                    continue;
                }
                outFile.write(reinterpret_cast<const char*>(fontFile.data()), fontFile.size());
                outFile.close();
                m_font_path.push_back(tempFont);
                paths.push_back(tempFont);
            }

            // local(...)
            for (std::sregex_iterator locIt(block.begin(), block.end(), rx_loc), locEnd; locEnd != locIt; ++locIt)
            {
                paths.push_back((*locIt)[1]);
            }

            if (family.empty() || paths.empty()) continue;

            FontKey key{ family, weight, italic, 0 };
            m_fontBin[key] = std::move(paths);
        }
    }

#ifdef SR_RENDER_BACKEND_SKIA
    // batch31 别名缺口修复：m_fontBin 按 family 折叠注入 SkiaMetrics（CSS 族名
    // ≠ 字体内部族名时经别名表加载字体文件）。D2D 分支走 DWriteMetrics 的
    // set_font_alias_index 指针注入，语义一致。
    if (m_metrics) {
        render::SkiaMetrics::SkiaAliasMap am;
        for (const auto& kv : m_fontBin) am[kv.first.family] = kv.second;
        auto* skm = dynamic_cast<render::SkiaMetrics*>(m_metrics.get());
        if (skm) skm->set_font_alias_map(&am);
    }
#endif
}

std::string SimpleContainer::blake3_hex(const std::vector<uint8_t>& data)
{
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);
    blake3_hasher_update(&hasher, data.data(), data.size());

    std::array<uint8_t, BLAKE3_OUT_LEN> hash;          // 32 字节
    blake3_hasher_finalize(&hasher, hash.data(), hash.size());

    std::ostringstream oss;
    for (uint8_t b : hash)
        oss << std::hex << std::setw(2) << std::setfill('0') << (b & 0xFF);
    return oss.str();                                  // 64 个十六进制字符
}

std::vector<std::string> SimpleContainer::get_font_path()
{
    return m_font_path;
}



// SimpleContainer.cpp

// B5：图片缓存统一入口——字节记账 + 超限按插入序淘汰（raw + rgba 都计费）
void SimpleContainer::img_cache_store(const std::string& key, ImageFrame&& f)
{
    const size_t bytes = f.rgba.size() + f.raw_data.size();
    if (bytes > IMG_CACHE_MAX_BYTES) return;   // 单图超上限：不入缓存（现取现用方不依赖缓存）

    // 同 key 重复插入：先扣旧值
    auto old = m_img_cache.find(key);
    if (old != m_img_cache.end()) {
        m_imgCacheBytes -= old->second.rgba.size() + old->second.raw_data.size();
        m_img_cache.erase(old);
    }
    m_img_cache.emplace(key, std::move(f));
    m_imgOrder.push_back(key);
    m_imgCacheBytes += bytes;

    while (m_imgCacheBytes > IMG_CACHE_MAX_BYTES && !m_imgOrder.empty()) {
        const std::string victim = m_imgOrder.front();
        m_imgOrder.pop_front();
        auto it = m_img_cache.find(victim);
        if (it != m_img_cache.end()) {
            m_imgCacheBytes -= it->second.rgba.size() + it->second.raw_data.size();
            m_img_cache.erase(it);
        }
    }
}

void SimpleContainer::load_image(const char* src, const char* baseurl, bool redraw_on_ready)
{
    if (!src) { return; }
    {
        std::lock_guard<std::mutex> lock(m_imgCacheMutex);
        if (m_img_cache.contains(src)) return;
    }

    if (g_book)
    {
        std::string path{ src };
        // B5：zip 解压与图片解码移出 m_imgCacheMutex——该锁同时被 UI 线程
        // getBitmap 竞争，锁内做 IO/解码会阻塞绘制
        auto mf = g_book->get_binary(g_book->get_current_dir(), path);
        if (mf.empty())
        {
            OutputDebugStringA(("EPUB not found: " + path + "\n").c_str());
            return;
        }


        if (fs::path(path).extension().generic_string() == ".svg")
        {
            auto frame = decode_img(mf, "svg");
            if (!frame.rgba.empty())
            {
                frame.raw_data = std::move(mf);
                std::lock_guard<std::mutex> lock(m_imgCacheMutex);
                img_cache_store(src, std::move(frame));
            }
            return;
        }
        ImageFrame frame{};

        int w, h, comp;
        if (stbi_info_from_memory(mf.data(), static_cast<int>(mf.size()),
            &w, &h, &comp)) {
            frame.width = w;
            frame.height = h;
            frame.raw_data = std::move(mf);
        }
        if (!frame.raw_data.empty())
        {
            std::lock_guard<std::mutex> lock(m_imgCacheMutex);
            img_cache_store(src, std::move(frame));
        }
        else
        {
            OutputDebugStringA(("EPUB decode failed: " + path + "\n").c_str());
        }
        return;
    }

}





void SimpleContainer::get_image_size(const char* src, const char* baseurl, litehtml::size& sz)
{
    Timer t("  get_image_size");
    std::lock_guard<std::mutex> lock(m_imgCacheMutex);
    if (!m_img_cache.contains(src)) { sz.width = sz.height = 0; return; }
    const auto& img = m_img_cache[src];   // P2-1：引用代替按值拷贝，避免每元素复制整张图
    sz.width = litehtml::pixel_t(static_cast<float>(img.width));
    sz.height = litehtml::pixel_t(static_cast<float>(img.height));

}

// get_client_rect -> get_viewport
void SimpleContainer::get_viewport(litehtml::position& client) const
{
    Timer t("  get_viewport");
    // batch10（E1）：零缩放/退化窗口防御。worker 首渲染可能先于首次有效 resize：
    // resize() 曾在窗口尺寸退化（w/h=0）时算出 m_zoom_factor=0，本函数除零得到
    // 垃圾视口高度（实测 1.2e9），body{height:100%}（kobo-android.css）解析成
    // 1329351px——章节高度"首渲染爆炸"的根因。zoom 非法时回退 1.0，矩形退化时钳 1。
    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    const float zoom = (m_zoom_factor > 0.01f) ? m_zoom_factor : 1.0f;

    int width = static_cast<int>(g_cfg.document_width * zoom);
    int height = static_cast<int>((rc.bottom - rc.top) / zoom);
    if (width < 1) width = 1;
    if (height < 1) height = 1;

    client = litehtml::position(0, 0, width, height);
}



litehtml::element::ptr
SimpleContainer::create_element(const char* tag,
    const litehtml::string_map& attrs,
    const std::shared_ptr<litehtml::document>& doc)
{
    Timer t("  create_element");
    return nullptr;   // 让 litehtml 自己建别的节点

}



void SimpleContainer::import_css(std::string& text,
    const std::string& url,
    std::string& baseurl)
{
    Timer t("  import_css");

    if (!g_cfg.enableCSS) {
        text.clear();           // D6：恢复契约——禁用 CSS 时清空 text，litehtml 不再拿到残留样式
        return;
    }
    // Adobe .xpgt 页面模板是 XSL-FO XML，不是 CSS；当 CSS 解析会产生垃圾规则
    // （曾致正文章 body 高度被污染为 56 万 px），跳过之
    {
        std::string low = url;
        std::transform(low.begin(), low.end(), low.begin(),
            [](unsigned char c) { return (char)std::tolower(c); });
        if (low.size() >= 5 && low.compare(low.size() - 5, 5, ".xpgt") == 0)
        {
            return;
        }
    }
    // D6：缓存键含 baseurl——不同书的同名相对路径（如 "css/main.css"）不再互串样式。
    // baseurl 为空时先解析为书内当前目录，保证查询键与写入键一致。
    if (baseurl.empty())
    {
        std::string wdir = g_book->get_current_dir();
        baseurl = wdir.empty() ? "" : wdir;
    }
    const std::string css_key = baseurl + "|" + url;
    if (auto it = m_css_cache.find(css_key); it != m_css_cache.end())
    {
        text = it->second;
        return;
    }
    if (g_book)
    {
        auto mf = g_book->get_binary(baseurl, url);
        if (!mf.empty())
        {
            // 直接填到 text（litehtml 期望 UTF-8）
            auto css = std::string(mf.begin(), mf.end());
            m_css_cache.emplace(css_key, css);
            text = css;
        }
        else
        {
            OutputDebugStringW((L"CSS not found: " + a2w(url) + L"\n").c_str());
        }
    }


    std::string wdir = g_book->get_current_dir();
    std::string wpath = wdir.empty() ? "" : g_book->resolve_path(wdir, url);

    baseurl = fs::path(wpath).parent_path().generic_string();

    // baseurl 保持原样即可
}





// ---------- 2. 标题 ----------------------------------------------------
void SimpleContainer::set_caption(const char* cap)
{
    Timer t("  set_caption");
    if (cap && g_hWnd) {
        std::string title;
        auto t = g_book->get_title();
        if (!t.empty()) { title += t + " - "; }
        auto a = g_book->get_author();
        if (!a.empty()) { title += a + " - "; }
        title += g_cfg.appName;
        SetWindowTextW(g_hWnd, a2w(title).c_str());
        //OutputDebugStringW((a2w(cap)+L"\n").c_str());
    }
}

// ---------- 3. base url -------------------------------------------------
void SimpleContainer::set_base_url(const char* base)
{
    Timer t("  set_base_url");
    return;
}

// ---------- 4. 链接注册 --------------------------------------------------
void SimpleContainer::link(const std::shared_ptr<litehtml::document>& doc,
    const litehtml::element::ptr& el)
{
    Timer t("  link");
    OutputDebugStringA(el->get_tagName());
    OutputDebugStringA("\n");
    // 简单做法：把锚点 id -> 元素 存起来，点击时滚动
    const char* id = el->get_attr("id");
    if (id && *id)
        m_anchor_map[id] = el;
}

// ---------- 5. 点击锚点 -------------------------------------------------
void SimpleContainer::on_anchor_click(const char* url,
    const litehtml::element::ptr& el)
{
    if (!url || !*url) return;

    std::string_view sv{ url };
    if (sv.starts_with('#'))
    {
        /* 锚点 */
        std::wstring cssSel = a2w(url + 1);   // 去掉开头的 '#'  

        PostMessageW(g_hView, WM_EPUB_ANCHOR,
            reinterpret_cast<WPARAM>(_wcsdup(cssSel.c_str())), 0);
    }
    else if (sv.starts_with("http") || sv.starts_with("mailto:")) { /* 外部 */ }
    else
    {
        /* 章节跳转 */
        std::string href = g_book->resolve_path(g_book->get_current_dir(), url);
        wchar_t* url_copy = _wcsdup(a2w(href).c_str());
        PostMessageW(g_hView, WM_EPUB_NAVIGATE,
            reinterpret_cast<WPARAM>(url_copy), 0);
    }

}

bool SimpleContainer::on_element_click(const litehtml::element::ptr& el)
{
    // D1（容器审计）：契约 = 未处理返回 false 让 litehtml 向父级冒泡
    //（html_tag.cpp:994-1008），恒 true 会切断 <a> 盒式子元素的导航链，
    // 且点击时设置 _hover_ 会污染悬停态（hover 由 mouse_event 链管理）。
    if (std::strcmp(el->get_tagName(), "img") == 0 && g_cfg.enableClickPreview && !g_bootstrap->find_link_in_chain(el))
    {
        g_bootstrap->show_imageview(el);
        return true;   // 图片预览真正消费了点击
    }
    return false;
}
void SimpleContainer::on_mouse_event(const litehtml::element::ptr& el,
    litehtml::mouse_event event)
{
    if (!g_cfg.enableHoverPreview) return;

    if (event == litehtml::mouse_event::mouse_event_enter)
    {

        if (!el) return;
        auto link = g_bootstrap->find_link_in_chain(el);

        std::string html;
        if (!link) { return; }

        const char* href_raw = link->get_attr("href");
        if (!href_raw) { return; }
        m_sel_text = a2w(href_raw);
        std::string id = g_bootstrap->extract_anchor(href_raw);
        if (id.empty()) { return; }
        if (auto doc = g_cMain->doc_of_id(id.c_str()))
            html = g_bootstrap->html_of_anchor_paragraph(doc.get(), id);

        if (g_bootstrap) { g_bootstrap->delayed_show_tooltip(std::move(html), g_cfg.tooltip_width, g_cfg.tooltip_delay_ms); }
    }
    else
    {
        if (g_bootstrap) { g_bootstrap->cancel_delayed_tooltip(); }   // 先杀旧计时器
    }
}



//// 内部工具：UTF-8 → UTF-16
//static std::vector<UChar> utf8_to_utf16(const char* src)
//{
//    std::vector<UChar> buf;
//    if (!src || !*src) return buf;
//    int32_t len8 = static_cast<int32_t>(std::strlen(src));
//    UErrorCode status = U_ZERO_ERROR;
//    int32_t len16 = 0;
//    u_strFromUTF8(nullptr, 0, &len16, src, len8, &status);
//    buf.resize(len16 + 1);
//    status = U_ZERO_ERROR;
//    u_strFromUTF8(buf.data(), len16 + 1, nullptr, src, len8, &status);
//    if (U_FAILURE(status)) buf.clear();
//    else buf.resize(len16);
//    return buf;
//}
//
//// 内部工具：UTF-16 → 堆上 UTF-8（以 '\0' 结尾，可直接传给 on_word/on_space）
//static char* utf16_to_heap_utf8(const UChar* src, int32_t len)
//{
//    if (!src || len <= 0) return nullptr;
//    UErrorCode status = U_ZERO_ERROR;
//    int32_t len8 = 0;
//    u_strToUTF8(nullptr, 0, &len8, src, len, &status);
//    char* out = new char[len8 + 1];
//    status = U_ZERO_ERROR;
//    u_strToUTF8(out, len8 + 1, nullptr, src, len, &status);
//    if (U_FAILURE(status)) { delete[] out; return nullptr; }
//    return out;
//}


//void SimpleContainer::split_text(
//    const char* text,
//    const std::function<void(const char*)>& on_word,
//    const std::function<void(const char*)>& on_space)
//{
//    if (!text || !*text) return;
//
//    /* 1. UTF-8 → UTF-16 */
//    auto u16 = utf8_to_utf16(text);
//    if (u16.empty()) return;
//
//    /* 2. 创建 ICU 单词边界迭代器（系统默认 locale，支持多语言） */
//    UErrorCode status = U_ZERO_ERROR;
//    UBreakIterator* brk = ubrk_open(
//        UBRK_LINE, nullptr,
//        u16.data(), static_cast<int32_t>(u16.size()),
//        &status);
//    if (U_FAILURE(status)) return;
//
//    /* 3. 遍历所有边界区间 */
//    std::vector<std::u16string> tokens;
//    int32_t prev = ubrk_first(brk);
//    for (int32_t curr = ubrk_next(brk);
//        curr != UBRK_DONE;
//        prev = curr, curr = ubrk_next(brk))
//    {
//        /* 3.1 判断区间是否全为空格 */
//        bool all_space = true;
//        UChar32 cp;
//        int32_t idx = prev;
//        while (idx < curr) {
//            U16_NEXT(u16.data(), idx, curr, cp);
//            if (!u_isspace(cp)) { all_space = false; break; }
//        }
//
//        /* 3.2 转回 UTF-8 并回调 */
//        char* out = utf16_to_heap_utf8(u16.data() + prev, curr - prev);
//        if (!out) continue;
//
//        if (all_space && on_space)      on_space(out);
//        else if (!all_space && on_word) on_word(out);
//
//        delete[] out;   // 回调后立即释放
//    }
//
//    ubrk_close(brk);
//}

//void SimpleContainer::split_text(const char* text,
//    const std::function<void(const char*)>& on_word,
//    const std::function<void(const char*)>& on_space)
//{
//    if (!text || !*text) return;
//
//    // UTF-8 → ICU UnicodeString
//    icu::UnicodeString ustr = icu::UnicodeString::fromUTF8(text);
//
//    // 创建行断行迭代器（UAX #14）
//    UErrorCode status = U_ZERO_ERROR;
//    std::unique_ptr<icu::BreakIterator> brk(
//        icu::BreakIterator::createLineInstance(icu::Locale::getDefault(), status));
//    if (U_FAILURE(status)) return;
//
//    brk->setText(ustr);
//
//    int32_t prev = brk->first();
//    for (int32_t curr = brk->next(); curr != icu::BreakIterator::DONE;
//        prev = curr, curr = brk->next())
//    {
//        icu::UnicodeString seg(ustr, prev, curr - prev);
//
//        // 判断这一段是不是纯空格
//        bool all_space = true;
//        for (int32_t i = 0; i < seg.length(); ++i) {
//            if (!u_isspace(seg.char32At(i))) { all_space = false; break; }
//        }
//
//        std::string out;
//        seg.toUTF8String(out);
//
//        if (all_space) {
//            if (on_space) on_space(out.c_str());
//        }
//        else {
//            if (on_word) on_word(out.c_str());
//        }
//    }
//}
//✅ 使用
// ---------- 6. 鼠标形状 -------------------------------------------------
// 预置常用系统光标
static const std::unordered_map<std::string, LPCWSTR> kSysCursors = {
    {"default",  IDC_ARROW},
    {"pointer",  IDC_HAND},
    {"text",     IDC_IBEAM},
    {"wait",     IDC_WAIT},
    {"crosshair",IDC_CROSS},
    {"move",     IDC_SIZEALL},
    {"e-resize", IDC_SIZEWE},
    {"n-resize", IDC_SIZENS},
    {"w-resize", IDC_SIZEWE},
    {"s-resize", IDC_SIZENS},
    {"ne-resize",IDC_SIZENESW},
    {"nw-resize",IDC_SIZENWSE},
    {"se-resize",IDC_SIZENWSE},
    {"sw-resize",IDC_SIZENESW},
};
void SimpleContainer::set_cursor(const char* cursor)
{
    Timer t("  set_cursor");
    //m_currentCursor = IDC_ARROW;           // 默认箭头

    if (!cursor) return;

    // 1. 系统内置光标
    auto it = kSysCursors.find(cursor);
    if (it != kSysCursors.end())
    {
        m_currentCursor = it->second;
        return;
    }



    // 3. 兜底：I 型光标（D12：正文/未知值保持文本编辑语义，勿覆盖为箭头；
    // cursor 为空串 = 元素无 cursor CSS，阅读语境默认 IBEAM）
    m_currentCursor = (cursor && *cursor) ? IDC_ARROW : IDC_IBEAM;
}

// ---------- 7. 文本转换 ----------------------------------------------
void SimpleContainer::transform_text(std::string& text,
    litehtml::text_transform tt)
{
    Timer t("  transform_text");
    if (text.empty()) return;
    std::wstring w = a2w(text.c_str());
    switch (tt)
    {
    case litehtml::text_transform_capitalize:
        if (!w.empty()) w[0] = towupper(w[0]);
        for (size_t i = 1; i < w.size(); ++i)
            if (iswspace(w[i - 1])) w[i] = towupper(w[i]);
        break;
    case litehtml::text_transform_uppercase:
        CharUpperBuffW(w.data(), (DWORD)w.size());
        break;
    case litehtml::text_transform_lowercase:
        CharLowerBuffW(w.data(), (DWORD)w.size());
        break;
    default: break;
    }
    text = w2a(w);
}

// ---------- 8. 裁剪 ----------------------------------------------------



// ---------- 9. 媒体查询 -----------------------------------------------
void SimpleContainer::get_media_features(litehtml::media_features& mf) const
{
    Timer t("  get_media_features");
    // 1. 窗口客户区（物理像素）
    RECT rc;
    GetClientRect(m_hwnd, &rc);


    // 4. 逻辑像素（batch10 E1：与 get_viewport 同防御——zoom 非法回退 1.0，退化钳 1）
    const float zoomE1 = (m_zoom_factor > 0.01f) ? m_zoom_factor : 1.0f;
    int width = static_cast<int>(g_cfg.document_width * zoomE1);
    int height = static_cast<int>((rc.bottom - rc.top) / zoomE1);
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    mf.width = MulDiv(width, GetDpiForWindow(m_hwnd), 96);
    mf.height = MulDiv(height, GetDpiForWindow(m_hwnd), 96);

    // 2. 屏幕物理分辨率
    const UINT dpiX = GetDpiForWindow(m_hwnd);   // 也可用 GetDpiForSystem
    mf.resolution = static_cast<float>(dpiX);
    mf.device_width = MulDiv(GetSystemMetricsForDpi(SM_CXSCREEN, dpiX), dpiX, 96);
    mf.device_height = MulDiv(GetSystemMetricsForDpi(SM_CYSCREEN, dpiX), dpiX, 96);

    // 3. 颜色深度（24 位）
    HDC hdc = GetDC(nullptr);
    mf.color = GetDeviceCaps(hdc, BITSPIXEL);   // 通常 24 或 32
    mf.monochrome = 0;

    ReleaseDC(nullptr, hdc);
    mf.type = litehtml::media_type_screen;
}

// ---------- 10. 语言 ---------------------------------------------------
void SimpleContainer::get_language(std::string& language,
    std::string& culture) const
{
    Timer t("  get_language");
    language = "en";
    culture = "US";
    // 真正 EPUB 可从 OPF <dc:language> 读
}


void SimpleContainer::init_dpi() {
    // C-6：PMv2 下优先取窗口所在显示器的 per-monitor DPI（原 GetDesktopDpi 返回
    // 系统/主屏 DPI，跨 DPI 显示器拖动时 m_dpi_x 不随窗口更新，坐标服务口径漂移）
    const UINT wdpi = GetDpiForWindow(m_hwnd);
    if (wdpi)
    {
        m_dpi_x = static_cast<float>(wdpi);
        m_dpi_y = static_cast<float>(wdpi);
    }
    else if (m_rt)
    {
        m_rt->get_desktop_dpi(m_dpi_x, m_dpi_y);  // 兜底：D2D 的桌面 DPI（M-2：工厂迁后端）
    }
    // M-2：DPI 同步至绘制实现（原构造步骤 7 末 / resize 的 SetDpi 时机）
    if (m_rt) m_rt->set_dpi(m_dpi_x, m_dpi_y);
}

// M4：pt 按 96 DPI 折算为 CSS px（排版单位），不随屏幕 DPI 放大正文；
// 视觉大小统一由窗口 zoom 决定（原 pt*dpi/72 在 125% 缩放下把 14pt 放大到 23px，
// 覆盖了用户的字号设置）
// M-1：实现迁入 DWriteMetrics::pt_to_px，此处纯转发
litehtml::pixel_t SimpleContainer::pt_to_px(float pt) const {
    return m_metrics->pt_to_px(pt);
}




// ---------- 实现 ----------
// M-2：getBrush（画刷池）迁 render::D2DBackend::getBrush




#ifndef SR_RENDER_BACKEND_SKIA
void SimpleContainer::record_char_boxes(
    ComPtr<IDWriteTextLayout> layout,
    const std::wstring& wtxt,
    const std::wstring& familyName,
    const litehtml::position& pos)
{
    Timer timer("    record_char_boxes");


    LineBoxes line;
    float originX = static_cast<float>(pos.x);
    float originY = static_cast<float>(pos.y);

    for (size_t i = 0; i < wtxt.size(); ++i)
    {
        DWRITE_HIT_TEST_METRICS htm;
        float left, top;
        //std::unique_ptr<Timer> timer = std::make_unique<Timer>("  [HitTestTextPosition]");
        layout->HitTestTextPosition(i, FALSE, &left, &top, &htm);
        //timer.reset();
        CharBox cb;
        cb.ch = wtxt[i];
        cb.rect = D2D1::RectF(
            originX + left,
            originY + top,
            originX + left + htm.width,
            originY + top + htm.height);
        cb.offset = m_plainText.size() + i;
        cb.familyName = familyName;
        line.push_back(cb);
    }
    m_lines.emplace_back(std::move(line));

    // 同时累积纯文本
    m_plainText += wtxt;
}
#else
// batch31 替换 R1：skia 观察者侧字符盒收集。
// 输入 = SkiaWindowBackend 观察者回传（UTF-8 文本 + 每 code point 累计前进量 +
// ascent + 字面族名）；UTF-8 → UTF-16 单元映射后逐单元产出 CharBox：
//   left  = pos.x + advance_cum[cp_index]（单元为代理对低位时宽 0、与高位同盒）
//   top   = pos.y（skia 观察者契约：字形盒顶 = 绘制位顶，对齐 D2D HitTest 语义）
//   height= pos.height（litehtml 行盒高，与 D2D layout 行高一致）
// P2-2 门控判定随迁本函数（D2D 路径在构造函数 observer lambda 内）。
void SimpleContainer::record_char_boxes_skia(const char* utf8_text,
                                             const litehtml::position& pos,
                                             const std::vector<float>& advance_cum,
                                             float ascent_px,
                                             const std::string& family_name)
{
    (void)ascent_px;   // 盒顶/盒高取 pos 口径（与 D2D HitTestTextPosition 一致）
    if (!utf8_text) return;

    // UTF-8 → UTF-16（平台转换边界：MultiByteToWideChar）
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_text, -1, nullptr, 0);
    if (wlen <= 1) return;              // 空串（仅 NUL）
    std::wstring wtxt(static_cast<size_t>(wlen) - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8_text, -1, wtxt.data(), wlen);

    // P2-2 门控：逐字符盒很贵，仅在可能用到字符盒的帧记录；
    // 纯文本始终累积，保证无选区时 Ctrl+F 仍可查找。
    static const UINT dblclkMs = GetDoubleClickTime();
    const bool needBoxes = !s_charBoxGateOn || m_selecting ||
        (m_selStart >= 0 && m_selEnd >= 0) || !m_pending_highlight.empty() ||
        (GetTickCount() - s_lastLButtonDownMs) <= dblclkMs + 100;
    if (!needBoxes) {
        m_plainText += wtxt;
        return;
    }

    std::wstring familyW;
    if (!family_name.empty()) {
        int flen = MultiByteToWideChar(CP_UTF8, 0, family_name.c_str(), -1, nullptr, 0);
        if (flen > 1) {
            familyW.resize(static_cast<size_t>(flen) - 1);
            MultiByteToWideChar(CP_UTF8, 0, family_name.c_str(), -1, familyW.data(), flen);
        }
    }

    // UTF-16 单元 → code point 序号（代理对 2 单元 = 1 cp：低位代理不消费新 cp）
    std::vector<size_t> cp_index;
    cp_index.reserve(wtxt.size());
    {
        size_t ci = 0;
        for (size_t i = 0; i < wtxt.size(); ++i) {
            cp_index.push_back(ci);
            const wchar_t u = wtxt[i];
            if (!(u >= 0xDC00 && u <= 0xDFFF)) ++ci;
        }
    }

    Timer timer("    record_char_boxes");
    LineBoxes line;
    const float originX = static_cast<float>(pos.x);
    const float originY = static_cast<float>(pos.y);
    auto advance_of = [&](size_t idx) -> float {
        if (idx < advance_cum.size()) return advance_cum[idx];
        return advance_cum.empty() ? 0.0f : advance_cum.back();
    };

    for (size_t i = 0; i < wtxt.size(); ++i)
    {
        const size_t k = cp_index[i];
        const bool is_low = (wtxt[i] >= 0xDC00 && wtxt[i] <= 0xDFFF);
        const float left = originX + advance_of(k);
        // 单元宽：code point 前进量；代理对低位并入高位盒（宽 0）
        const float width = is_low ? 0.0f
            : (advance_of(k + 1) - advance_of(k));
        CharBox cb;
        cb.ch = wtxt[i];
        cb.rect = D2D1::RectF(left, originY, left + width, originY + static_cast<float>(pos.height));
        cb.offset = m_plainText.size() + i;
        cb.familyName = familyW;
        line.push_back(cb);
    }
    m_lines.emplace_back(std::move(line));

    // 同时累积纯文本
    m_plainText += wtxt;
}
#endif
void SimpleContainer::draw_text(litehtml::uint_ptr hdc,
    const char* text,
    litehtml::uint_ptr hFont,
    litehtml::web_color color,
    const litehtml::position& pos)
{
    // M-2：绘制主体（brush 池 + DrawTextLayout + layout 缓存访问）迁
    // render::D2DBackend::draw_text（hdc 契约丢弃——后端自持渲染目标）；
    // 选区字符盒收集经文本观察者回传（构造时注入，见构造函数），本回调纯转发。
    if (m_rt) m_rt->draw_text(hFont, text, color, pos);
}

// M-2：draw_decoration 注释残块（从未启用的装饰线实现）随绘制迁移移除；
// clip_box（无引用死函数）/ getBitmap / is_all_zero / draw_solid_fill /
// draw_linear_gradient / draw_radial_gradient / draw_conic_gradient（P2-4
// conic 位图缓存随迁）/ draw_list_marker / draw_borders 本体见 render/D2DBackend.cpp。

// ----------------------------------------------------------
// 主函数：draw_image
// ----------------------------------------------------------
void SimpleContainer::draw_image(litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const std::string& url,
    const std::string& base_url)
{
    Timer t("  draw_image");
    if (url.empty()) return;

    // M-2：位图创建 / cover-fit / DrawBitmap 迁 render::D2DBackend::draw_image；
    // 帧查找 / 懒解码 / B5 记账留在容器（自研图片缓存——render-split-plan §2
    // 容器职责）。锁范围与原 getBitmap 一致：覆盖后端 CreateBitmap 对 rgba
    // 的读取，防 worker 线程 B5 淘汰（img_cache_store）释放帧数据。
    std::lock_guard<std::mutex> lock(m_imgCacheMutex);
    auto it = m_img_cache.find(url);
    if (it == m_img_cache.end()) { return; }

    ImageFrame& frame = it->second;

    if (frame.rgba.empty())
    {
        if (!g_book) { return; }

        std::string ext = fs::path(url).extension().generic_string();

        const size_t rawBytes = frame.raw_data.size();
        frame = decode_img(frame.raw_data, ext.empty() ? nullptr : ext.c_str());
        if (!frame.rgba.empty())
        {
            // B5：解码完成后压缩字节不再需要（raw+rgba 双份占内存），释放并扣账
            frame.raw_data.clear();
            frame.raw_data.shrink_to_fit();
            m_imgCacheBytes -= rawBytes;
        }
        else
        {
            OutputDebugStringA(("EPUB decode failed: " + std::string(url) + "\n").c_str());
            return;
        }
    }

    if (frame.rgba.empty()) return;
    if (m_rt) m_rt->draw_image(layer, url, frame.rgba.data(), frame.stride,
                               static_cast<int>(frame.width), static_cast<int>(frame.height));
}

void SimpleContainer::draw_solid_fill(litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const litehtml::web_color& color)
{
    // M-2：纯转发（本体迁 render::D2DBackend::draw_solid_fill，hdc 丢弃）
    if (m_rt) m_rt->draw_solid_fill(layer, color);
}

void SimpleContainer::draw_linear_gradient(
    litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const litehtml::background_layer::linear_gradient& g)
{
    // M-2：纯转发（本体迁 render::D2DBackend::draw_linear_gradient）
    if (m_rt) m_rt->draw_linear_gradient(g, layer);
}

void SimpleContainer::draw_radial_gradient(
    litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const litehtml::background_layer::radial_gradient& g)
{
    // M-2：纯转发（本体迁 render::D2DBackend::draw_radial_gradient）
    if (m_rt) m_rt->draw_radial_gradient(g, layer);
}

void SimpleContainer::draw_conic_gradient(
    litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const litehtml::background_layer::conic_gradient& g)
{
    // M-2：纯转发（本体迁 render::D2DBackend::draw_conic_gradient）
    if (m_rt) m_rt->draw_conic_gradient(g, layer);
}

void SimpleContainer::draw_list_marker(
    litehtml::uint_ptr hdc,
    const litehtml::list_marker& marker)
{
    // M-2：纯转发（本体迁 render::D2DBackend::draw_list_marker）
    if (m_rt) m_rt->draw_list_marker(marker);
}

void SimpleContainer::draw_borders(litehtml::uint_ptr hdc,
    const litehtml::borders& borders,
    const litehtml::position& draw_pos,
    bool root)
{
    // M-2：纯转发（本体迁 render::D2DBackend::draw_borders）
    if (m_rt) m_rt->draw_borders(borders, draw_pos, root);
}


// 工具：转小写
std::wstring  SimpleContainer::toLower(std::wstring s)
{
    std::transform(s.begin(), s.end(), s.begin(), towlower);
    return s;
}

// ========== M-1：度量子系统（字体集合/度量回调）纯转发层 ==========
// 实现体见 render/DWriteMetrics.cpp；此处仅保持对外签名（VirtualDoc/
// MainWindow/wx_shell 的既有调用点与 litehtml 回调契约不变）。

// 字体家族别名（EPUB @font-face；别名索引 m_fontBin 已注入 DWriteMetrics）。
// batch31 替换 R1：skia 路径无 DWrite 别名索引——SkiaMetrics 直注册书内字体，
// CSS family 与字体内部族名一致时自然命中；别名≠内部名的极端场景为已知缺口。
std::vector<std::string> SimpleContainer::get_font_alias(std::string fontName)
{
#ifdef SR_RENDER_BACKEND_SKIA
    (void)fontName;
    return {};
#else
    return m_metricsDw->get_font_alias(fontName);
#endif
}
void SimpleContainer::InitDefaultFont()
{
#ifdef SR_RENDER_BACKEND_SKIA
    // skia：SkFontMgr 系统默认字面在 SkiaMetrics 构造内就绪，无集合重建概念
#else
    // M-1：系统阅读字体装载 + 集合重建（实现在 DWriteMetrics::init_default_fonts）
    m_metricsDw->init_default_fonts();
#endif
}

bool SimpleContainer::AddPrivateFont(const wchar_t* path)
{
    // M-1：字体文件登记（实现在 DWriteMetrics::add_private_font_file；
    // VirtualDoc::load_book 的既有调用点保持不变）。
    // batch31：走 IMetrics 接口（skia = SkiaMetrics::add_private_font_file）
    return m_metrics ? m_metrics->add_private_font_file(path) : false;
}

bool SimpleContainer::BuildFontCollection()
{
    // M-1：私有集合重建（实现在 DWriteMetrics::build_font_collection；
    // skia = IMetrics 默认 false——无集合概念）
    return m_metrics->build_font_collection();
}

litehtml::uint_ptr SimpleContainer::create_font(const litehtml::font_description& descr,
    const litehtml::document* doc,
    litehtml::font_metrics* fm)
{
    // M-1：litehtml 度量回调纯转发（实现在 DWriteMetrics::create_font，D2 修复随迁）
    return m_metrics->create_font(descr, fm);
}

void SimpleContainer::delete_font(litehtml::uint_ptr h)
{
    // M-1：litehtml 度量回调纯转发（D9 句柄注销随迁）
    m_metrics->delete_font(h);
}

litehtml::pixel_t SimpleContainer::text_width(const char* text,
    litehtml::uint_ptr hFont)
{
    // M-1：litehtml 度量回调纯转发（D9 稳定缓存键随迁，与 draw_text 共享 layout 缓存）
    return m_metrics->text_width(text, hFont);
}


// ---------- 容器审计 D4：split_text 覆写 ----------
// litehtml 默认实现（document_container.cpp）CJK 仅 0x4E00-0x9FCC 逐字：
// 全角标点 0x3000-0x303F / 0xFF00-0xFFEF 粘进下一词、假名 0x3040-0x30FF 不可断。
// 这里（不引 ICU，最小实现）：
//   - 拉丁按空白切分，连续空白合并为一次 on_space；
//   - CJK 统一逐字切分范围：0x3000-0x9FFF（含 CJK 标点/假名/汉字）+ 0xFF00-0xFFEF（全角形式）。
// 契约：on_word(词) / on_space(空白)，回调顺序与原文一致。
static bool sc_is_split_space(char32_t c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}
static bool sc_is_split_cjk(char32_t c)
{
    return (c >= 0x3000 && c <= 0x9FFF) || (c >= 0xFF00 && c <= 0xFFEF);
}

void SimpleContainer::split_text(const char* text,
    const std::function<void(const char*)>& on_word,
    const std::function<void(const char*)>& on_space)
{
    if (!text || !*text) return;

    const std::u32string cps = static_cast<const char32_t*>(litehtml::utf8_to_utf32(text));
    std::u32string word, space;
    auto flush_word = [&]() {
        if (!word.empty()) { on_word(litehtml::utf32_to_utf8(word).c_str()); word.clear(); }
    };
    auto flush_space = [&]() {
        if (!space.empty()) { on_space(litehtml::utf32_to_utf8(space).c_str()); space.clear(); }
    };

    for (char32_t c : cps)
    {
        if (sc_is_split_space(c))
        {
            flush_word();
            space += c;               // 连续空白合并进一次 on_space
        }
        else if (sc_is_split_cjk(c))
        {
            flush_word();
            flush_space();
            word += c;
            flush_word();             // CJK（含全角标点/假名）逐字成词，提供断行点
        }
        else
        {
            flush_space();
            word += c;                // 拉丁/其他：累积成词
        }
    }
    flush_word();
    flush_space();
}



// M-2：build_rounded_rect_path / set_clip / del_clip 本体迁 render::D2DBackend
//（PathGeometry 圆角裁剪 + clip 栈随迁）；litehtml 回调纯转发。

void SimpleContainer::set_clip(const litehtml::position& pos,
    const litehtml::border_radiuses& bdr)
{
    if (m_rt) m_rt->push_clip(pos, bdr);
}

void SimpleContainer::del_clip()
{
    if (m_rt) m_rt->pop_clip();
}




litehtml::uint_ptr SimpleContainer::getContext()
{
    // M-2：绘制实现自持渲染目标（hdc 契约丢弃），回调不再透传 hdc——
    // 保留 API 兼容，恒返回 0（litehtml 对 hdc 不作解释）
    return 0;
}



void SimpleContainer::resize(int w, int h)
{
    if (w <= 0 || h <= 0) return;
    m_w = w;
    m_h = h;

    // 清除高亮选择的文字
    clear_selection();

    // M-2：交换链 ResizeBuffers / 目标位图重绑 / SetDpi 迁 render::D2DBackend::resize
    if (m_rt) m_rt->resize(w, h);

    // P1 分页：缩放按窗口适配整页（高度优先），纸面水平居中
    // batch10（E1）：w/h 退化（0 或负）时跳过缩放与居中更新——zw/zh 除以纸面尺寸
    // 会把 m_zoom_factor 写成 0，随后的 get_viewport 除零产生垃圾视口高度，
    // body{height:100%} 解析爆炸（章节高度 1329351px 根因链第一环）
    if (w > 0 && h > 0)
    {
        // 渲染 DC 按 m_dpi_x 设置过 DPI，doc 坐标 -> 物理像素 = zoom * dpi_s，
        // 适配计算必须带 dpi_s，否则 125% 下列距/纸面尺寸放大 1.25 倍超出窗口。
        const float dpi_s = dc_dpi_scale();
        // F6 FXL：固定版式书按章 viewport meta 适配整页（与 Tools.cpp UpdateCache
        // 同口径；g_book/g_vd 为激活实例指针，与既有全局口径一致）
        float fxl_w = 0.0f, fxl_h = 0.0f;
        const bool fxl = g_book && g_book->is_fxl() && g_vd && g_vd->fxl_viewport(fxl_w, fxl_h);
        if (fxl)
        {
            m_zoom_factor = std::min((float)w / (fxl_w * dpi_s), (float)h / (fxl_h * dpi_s));
            const float doc_w = (float)w / (m_zoom_factor * dpi_s);
            g_center_offset = static_cast<int>((doc_w - fxl_w) * 0.5f);
        }
        else if (g_cfg.page_mode)
        {
            const float zw = (float)w / ((float)g_cfg.page_phys_w() * dpi_s);
            const float zh = (float)h / ((float)g_cfg.page_phys_h() * dpi_s);
            m_zoom_factor = (zw < zh) ? zw : zh;
            // 与 Tools.cpp UpdateCache 同口径：g_center_offset 是 present() 缩放前的
            // **文档坐标**，可视宽 = w / (zoom * dpi_s)；按纸面内容列宽居中。
            const float doc_w = (float)w / (m_zoom_factor * dpi_s);
            g_center_offset = static_cast<int>((doc_w - (float)g_cfg.page_content_w()) * 0.5f);
        }
    }
}



SimpleContainer::SimpleContainer(int w, int h, HWND hwnd) :
    m_w(w), m_h(h), m_hwnd(hwnd)
{
#ifdef SR_RENDER_BACKEND_SKIA
    /* batch31 替换 R1：skia 窗口通道 ——
       0) 度量实现 = SkiaMetrics（书内字体经 add_private_font_memory 直注册）；
       1) 绘制实现 = SkiaWindowBackend（离屏光栅 + GDI 上屏，无 D2D/DXGI）；
       2) 选区字符盒观察者 = advance_cum 回传（门控判定在 record_char_boxes_skia 内） */
    m_metrics = render::create_skia_metrics();
    if (!m_metrics) {
        OutputDebugStringA("create_skia_metrics failed\n");
        return;
    }
    auto sk = render::create_skia_window_target(m_hwnd, m_w, m_h);
    if (!sk || !sk->ok()) {
        OutputDebugStringA("create_skia_window_target failed\n");
        return;
    }
    sk->set_text_observer([this](const char* utf8_text,
                                 const litehtml::position& pos,
                                 const std::vector<float>& advance_cum,
                                 float ascent_px,
                                 const std::string& family_name) {
        record_char_boxes_skia(utf8_text, pos, advance_cum, ascent_px, family_name);
    });
    m_rt = std::move(sk);
    init_dpi();
#else
    /* 0) 度量实现（M-1：IMetrics 抽取）——先行创建，保证 litehtml 度量回调
       在任何 D2D 初始化路径下都有接收方；DWrite 工厂/集合加载器注册在
       DWriteMetrics 构造内完成（原构造 4) 段的搬移） */
    m_metrics = render::create_dwrite_metrics();
    m_metricsDw = static_cast<render::DWriteMetrics*>(m_metrics.get());
    m_metricsDw->set_font_alias_index(&m_fontBin);   // EPUB @font-face 别名索引（build_font_index 填充）

    /* 1) 绘制实现（M-2：IRenderTarget 抽取）——D2D 工厂/D3D11 设备/DXGI
       交换链/设备上下文/目标位图绑定（原构造 1)-3)、5)-7) 段）整体迁入
       D2DBackend 构造；失败早退与原 D2D1CreateFactory 路径一致 */
    auto d2d = std::make_unique<render::D2DBackend>(m_hwnd, m_metrics.get());
    if (!d2d->ok()) {
        OutputDebugStringA("D2D1CreateFactory failed\n");
        return;
    }

    /* 2) M-2：选区字符盒收集钩子——原 draw_text 尾部的 P2-2 门控记录逻辑
       随迁为文本观察者（D2DBackend 在 DrawTextLayout 后回传 layout/宽文本） */
    d2d->set_text_observer([this](const void* native_layout,
                                  const std::wstring& wtxt,
                                  const litehtml::position& pos) {
        auto* layout = reinterpret_cast<IDWriteTextLayout*>(const_cast<void*>(native_layout));
        if (!layout) return;
        // P2-2 门控：逐字符 HitTestTextPosition 很贵，仅在可能用到字符盒的帧记录
        // （条件见 s_charBoxGateOn 处注释）；纯文本始终累积，保证无选区时 Ctrl+F 仍可查找。
        static const UINT dblclkMs = GetDoubleClickTime();
        const bool needBoxes = !s_charBoxGateOn || m_selecting ||
            (m_selStart >= 0 && m_selEnd >= 0) || !m_pending_highlight.empty() ||
            (GetTickCount() - s_lastLButtonDownMs) <= dblclkMs + 100;
        if (needBoxes)
            record_char_boxes(ComPtr<IDWriteTextLayout>(layout), wtxt,
                              GetMainFontNameFromTextLayout(layout), pos);
        else
            m_plainText += wtxt;
    });
    m_rt = std::move(d2d);   // 此后 init_dpi 的 set_dpi 同步才有接收方

    /* 3) 计算窗口 DPI 缩放（原构造步骤 2，C-6：PMv2 per-monitor DPI；
       GetDesktopDpi 兜底改经后端工厂查询；set_dpi 同步 = 原构造步骤 7 末
       的 SetDpi 时机，每帧 begin 再设） */
    init_dpi();

    /* 4) DirectWrite 工厂检查（原构造 4) 段）——M-1：DWrite 工厂/加载器/
       私有字体集合已迁入 DWriteMetrics（构造时已创建）；失败早退路径与
       原实现一致（跳过 InitDefaultFont 与画刷创建） */
    if (!m_metricsDw->ok()) {
        OutputDebugStringA("DWriteCreateFactory failed\n");
        return;
    }
#endif
    /* 5) 系统阅读字体集合（原构造 5) 段；skia 路径 = no-op（SkFontMgr 就绪） */
    InitDefaultFont();
}



void SimpleContainer::BuildFontList()
{
    m_fontList.clear();

#ifdef SR_RENDER_BACKEND_SKIA
    // batch31 替换 R1：skia 路径无 DWriteMetrics 集合可借——本地建 DWrite 工厂
    // 枚举系统字体集合（设置 UI 的字体列表是纯枚举数据，与渲染后端无关；
    // DWrite 链接依赖不变）
    ComPtr<IDWriteFactory> factory;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                   __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(factory.GetAddressOf()))))
        return;
    ComPtr<IDWriteFontCollection> collCom;
    if (FAILED(factory->GetSystemFontCollection(&collCom)) || !collCom)
        return;
    IDWriteFontCollection* sysColl = collCom.Get();
#else
    // M-1：私有字体集合在 DWriteMetrics（过渡期经 m_metricsDw 枚举）
    IDWriteFontCollection* sysColl = m_metricsDw ? m_metricsDw->private_collection() : nullptr;
    if (!sysColl)
        return;
#endif

    UINT32 count = sysColl->GetFontFamilyCount();
    for (UINT32 i = 0; i < count; ++i)
    {
        ComPtr<IDWriteFontFamily> family;
        if (FAILED(sysColl->GetFontFamily(i, &family)))
            continue;

        ComPtr<IDWriteLocalizedStrings> names;
        if (FAILED(family->GetFamilyNames(&names)))
            continue;

        // 1. 取英文字体原名
        UINT32 idx = 0;
        BOOL exists = FALSE;
        names->FindLocaleName(L"en-us", &idx, &exists);
        if (!exists) idx = 0; // fallback

        UINT32 len = 0;
        names->GetStringLength(idx, &len);
        std::wstring familyName(len + 1, 0);
        names->GetString(idx, familyName.data(), len + 1);

        // 2. 尝试取中文名
        std::wstring displayName = familyName; // 默认
        names->FindLocaleName(L"zh-cn", &idx, &exists);
        if (exists)
        {
            names->GetStringLength(idx, &len);
            displayName.resize(len + 1);   // P0-1：先为末尾 NUL 留位，原 resize(len) 会越界写 1 个 wchar_t
            names->GetString(idx, displayName.data(), len + 1);
            displayName.resize(len);       // 去掉末尾 NUL
        }

        m_fontList.push_back({ familyName, displayName });
    }

    // 可选：按 displayName 排序
    std::sort(m_fontList.begin(), m_fontList.end(),
        [](const FontItem& a, const FontItem& b)
        { return a.displayName < b.displayName; });
}
SimpleContainer::~SimpleContainer()
{
    clear();
}

// ---------- 截图保存（P2.5）：当前画面 → PNG ----------
static void shot_diag(const char* step, HRESULT hr) {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    const size_t slash = dir.find_last_of(L"/\\");
    if (slash != std::wstring::npos) dir = dir.substr(0, slash + 1);
    std::ofstream f(dir + L"shot_diag.log", std::ios::app);
    if (f) { char line[128]; sprintf_s(line, "shot: %s hr=0x%08lX\n", step, (unsigned long)hr); f << line; }
}

bool SimpleContainer::save_screenshot(const wchar_t* path)
{
    // M-2：D3D staging 后台缓冲拷贝 + GDI+ PNG 落盘迁
    // render::D2DBackend::snapshot_png（设备读取段随迁，含 Present 前捕获约束）；
    // 此处保留文件命名与 shot_diag 诊断
    shot_diag("save_begin", 0);
    std::wstring file = path;
    if (file.empty()) {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe);
        const size_t slash = dir.find_last_of(L"/\\");
        if (slash != std::wstring::npos) dir = dir.substr(0, slash + 1);
        SYSTEMTIME st; GetLocalTime(&st);
        wchar_t name[64];
        swprintf_s(name, L"SimpleReader_shot_%04u%02u%02u_%02u%02u%02u.png",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        file = dir + name;
    }
    if (m_w <= 0 || m_h <= 0 || !m_rt) return false;
    const bool ok = m_rt->snapshot_png(file);
    shot_diag(ok ? "PNG_OK" : "SAVE_FAIL", 0);
    return ok;
}


// ---------- 坐标服务（batch9：唯一权威实现） ----------
// 绘制链：present() 里 DC SetDpi(m_dpi_x) + Scale(m_zoom_factor)，故 1 doc 单位
// = zoom * dpi_s 物理像素。此前输入/失效侧散落 5 处各自换算且只除/乘 zoom
//（125% 屏整体偏 25%），本节收敛为唯一口径。
float SimpleContainer::doc_scale() const
{
    return m_zoom_factor * dc_dpi_scale();
}

POINT SimpleContainer::screen_to_view(POINT screen) const
{
    const float k = doc_scale();
    if (k <= 0.0f) return screen;
    POINT v;
    v.x = static_cast<LONG>(screen.x / k);
    v.y = static_cast<LONG>(screen.y / k);
    return v;
}

POINT SimpleContainer::screen_to_doc(POINT screen) const
{
    const float k = doc_scale();
    if (k <= 0.0f) return screen;
    POINT doc;
    doc.x = static_cast<LONG>(screen.x / k - g_center_offset);
    doc.y = static_cast<LONG>(screen.y / k + g_offsetY.load(std::memory_order_relaxed));
    return doc;
}

POINT SimpleContainer::doc_to_screen(POINT doc) const
{
    const float k = doc_scale();
    POINT s;
    s.x = static_cast<LONG>((doc.x + g_center_offset) * k);
    s.y = static_cast<LONG>((doc.y - g_offsetY.load(std::memory_order_relaxed)) * k);
    return s;
}

RECT SimpleContainer::view_rect_to_screen(const litehtml::position& view) const
{
    const float k = doc_scale();
    RECT rc;
    rc.left   = static_cast<LONG>(view.left().value() * k);
    rc.top    = static_cast<LONG>(view.top().value() * k);
    rc.right  = static_cast<LONG>(view.right().value() * k);
    rc.bottom = static_cast<LONG>(view.bottom().value() * k);
    return rc;
}

litehtml::position SimpleContainer::clip_from_screen(const RECT& physical) const
{
    const float k = doc_scale();
    return litehtml::position(
        static_cast<litehtml::pixel_t>(physical.left / k),
        static_cast<litehtml::pixel_t>(physical.top / k),
        static_cast<litehtml::pixel_t>((physical.right - physical.left) / k),
        static_cast<litehtml::pixel_t>((physical.bottom - physical.top) / k));
}

RECT SimpleContainer::doc_rect_to_screen(const litehtml::position& doc, float chapter_prefix) const
{
    const float k = doc_scale();
    const float dy = chapter_prefix - g_offsetY.load(std::memory_order_relaxed);
    RECT rc;
    rc.left   = static_cast<LONG>((doc.left().value() + g_center_offset) * k);
    rc.top    = static_cast<LONG>((doc.top().value() + dy) * k);
    rc.right  = static_cast<LONG>((doc.right().value() + g_center_offset) * k);
    rc.bottom = static_cast<LONG>((doc.bottom().value() + dy) * k);
    return rc;
}

// ---------- 分章渲染支持（P0） ----------
void SimpleContainer::adopt_docs(std::vector<litehtml::document::ptr>&& docs, std::vector<float>&& heights)
{
    m_docs = std::move(docs);
    m_doc_heights = std::move(heights);
    m_doc_prefix.assign(m_docs.size() + 1, 0.0f);
    for (size_t i = 0; i < m_doc_heights.size(); ++i)
        m_doc_prefix[i + 1] = m_doc_prefix[i] + m_doc_heights[i];
}

litehtml::document::ptr SimpleContainer::doc_of_id(const char* id, float* global_y)
{
    if (global_y) *global_y = 0.0f;
    if (!id || !*id) return nullptr;
    std::string cssSel = "[id=\"";
    cssSel += id;
    cssSel += "\"]";
    if (!m_docs.empty())
    {
        for (size_t i = 0; i < m_docs.size(); ++i)
        {
            if (!m_docs[i]) continue;
            if (auto el = m_docs[i]->root()->select_one(cssSel.c_str()))
            {
                if (global_y) *global_y = m_doc_prefix[i] + el->get_placement().y;
                return m_docs[i];
            }
        }
        return nullptr;
    }
    if (!m_doc) return nullptr;
    if (auto el = m_doc->root()->select_one(cssSel.c_str()))
    {
        if (global_y) *global_y = el->get_placement().y;
        return m_doc;
    }
    return nullptr;
}

litehtml::document::ptr SimpleContainer::doc_at_y(float global_y, float* local_y)
{
    if (local_y) *local_y = global_y;
    if (!m_docs.empty())
    {
        size_t i = 0;
        while (i + 1 < m_docs.size() && global_y >= m_doc_prefix[i + 1]) ++i;
        if (local_y) *local_y = global_y - m_doc_prefix[i];
        return m_docs[i];
    }
    return m_doc;
}

void SimpleContainer::clear()
{
    std::lock_guard<std::mutex> lock(m_imgCacheMutex);
    clear_selection();
    m_img_cache.clear();
    m_imgOrder.clear();
    m_imgCacheBytes = 0;   // B5：字节记账随缓存清零
    // M-2：m_d2dBmpCache / s_conicBmpCache（P2-4）/ m_clipStack / m_brushPool
    //     四项缓存清理迁 render::D2DBackend::clear_device_caches
    if (m_rt) m_rt->clear_device_caches();
    m_anchor_map.clear();
    m_doc.reset();
    m_docs.clear();
    m_doc_heights.clear();
    m_doc_prefix.clear();
#ifdef SR_RENDER_BACKEND_SKIA
    if (m_metrics) m_metrics->reset_font_cache();   // skia：度量缓存失效（batch31）
#else
    if (m_metricsDw) m_metricsDw->clear_book_state();
#endif
    // M-1：度量相关清理（m_privateFontFiles / B2 layout 缓存释放 /
    // m_textWidthCache / D9 m_fontDesc）随度量子系统迁入 DWriteMetrics

    m_css_cache.clear();   // D6：换书清空 CSS 缓存（键含 baseurl，跨书必须失效）

    m_fontBin.clear();
    m_font_path.clear();

}

// M-1：layout + 文本宽度缓存失效（原内联体迁入 DWriteMetrics::clear_font_cache；
// MainWindow/RenderHost/wx_shell 既有调用点保持）
void SimpleContainer::clear_font_cache()
{
#ifdef SR_RENDER_BACKEND_SKIA
    if (m_metrics) m_metrics->reset_font_cache();
#else
    if (m_metricsDw) m_metricsDw->clear_font_cache();
#endif
}

std::vector<FontItem> SimpleContainer::getFontList()
{
    BuildFontList();
    return m_fontList;
}

litehtml::pixel_t SimpleContainer::get_default_font_size() const
{
    // M-1：litehtml 度量回调纯转发（读全局配置，实现在 DWriteMetrics）
    return m_metrics->get_default_font_size();
}
const char* SimpleContainer::get_default_font_name() const
{
    // M-1：litehtml 度量回调纯转发（读全局配置，实现在 DWriteMetrics）
    return m_metrics->get_default_font_name();
}

