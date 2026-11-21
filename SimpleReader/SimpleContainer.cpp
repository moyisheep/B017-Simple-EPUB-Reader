#include "SimpleContainer.h"
#include "VirtualDoc.h"    // batch10 飞行记录仪：读 g_vd 的 m_height/m_workerBusy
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



static inline std::string trim_any(const std::string& s,
    const char* ws = " \t\"'")
{
    if (s.empty()) return s;
    size_t first = s.find_first_not_of(ws);
    if (first == std::string::npos) return "";
    size_t last = s.find_last_not_of(ws);
    return s.substr(first, last - first + 1);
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
        frame.rgba.assign(pixels, pixels + frame.stride * h);
        for (size_t i = 0; i < frame.rgba.size(); i += 4)
            std::swap(frame.rgba[i], frame.rgba[i + 2]);   // BGRA → RGBA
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

    m_dc->BeginDraw();

    // C-6：DPI 与缩放必须同帧生效。此前 SetDpi 只在构造/resize 设定，跨 DPI
    // 显示器拖动时 m_dpi_x 若已被 WM_DPICHANGED 更新而 DC 尚未同步，会出
    // 现"一帧错位"窗口期；每帧一起设定消除该窗口（属性设置，代价可忽略）。
    m_dc->SetDpi(m_dpi_x, m_dpi_y);

    // 保存原始矩阵
    m_dc->GetTransform(&m_oldMatrix);

    // 缩放
    m_dc->SetTransform(
        D2D1::Matrix3x2F::Scale(
            m_zoom_factor,
            m_zoom_factor,
            D2D1::Point2F(0.0f, 0.0f)));

    // 绘制 html
    m_dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);


    D2D1_RECT_F rc{ eff->left(), eff->top(), eff->right(), eff->bottom() };
    m_dc->FillRectangle(rc, m_backgroundBrush.Get());

    // P1 分页：灰底 + 白色内容列（文档坐标系绘制，随缩放/居中自然对齐）
    if (g_cfg.page_mode)
    {
        if (!m_pageBackBrush)
        {
            m_dc->CreateSolidColorBrush(D2D1::ColorF(0.86f, 0.86f, 0.88f, 1.0f), &m_pageBackBrush);
            m_dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_pageWhiteBrush);
        }
        m_dc->FillRectangle(D2D1::RectF(-50000.0f, -50000.0f, 50000.0f, 50000.0f), m_pageBackBrush.Get());
        const float cw = (float)g_cfg.page_content_w();
        // 白纸列必须与正文一起按 g_center_offset 平移，否则正文居中而纸面留在原点
        // （纸面看似贴左、正文跑到灰底上）。x 为文档坐标，随 Scale(zoom) 生效。
        m_dc->FillRectangle(D2D1::RectF(x - 60.0f, -50000.0f, x + cw + 60.0f, 50000.0f),
                            m_pageWhiteBrush.Get());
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
            m_docs[i]->draw(getContext(), x, y + tp, eff);
            anyDrawn = true;
        }
    }
    else if (m_doc)
    {
        m_doc->draw(getContext(), x, y, eff);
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

    //m_dc->DrawRectangle(rc, m_debugBrush.Get());

    // 高亮选中行
    if (!m_selBrush)
    {
        m_dc->CreateSolidColorBrush(
            g_cfg.highlight_color_d2d,
            &m_selBrush);
    }
    if (m_selStart != m_selEnd && m_selBrush && m_selStart >= 0 && m_selEnd >= 0)
    {
        //m_dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        for (const auto& r : m_sel_rects)
        {
            m_dc->FillRectangle(r, m_selBrush.Get());
        }
    }

    // 恢复矩阵
    m_dc->SetTransform(m_oldMatrix);

    HRESULT hr = m_dc->EndDraw();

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
    if (hr == D2DERR_RECREATE_TARGET)
    {
        // 设备丢失，重建
        return;
    }

    // 呈现
    m_swapChain->Present(1, 0);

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
    if (m_dc)
        m_dc->CreateSolidColorBrush(g_cfg.background_color, &m_backgroundBrush);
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

    //svgBmp.convertToRGBA();   // 1. 原地转格式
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
    m_dc->BeginDraw();
    m_dc->Clear(g_cfg.background_color);
    m_dc->EndDraw();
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
    else
    {
        m_d2dFactory->GetDesktopDpi(&m_dpi_x, &m_dpi_y);  // 兜底：D2D 的桌面 DPI
    }
}

// M4：pt 按 96 DPI 折算为 CSS px（排版单位），不随屏幕 DPI 放大正文；
// 视觉大小统一由窗口 zoom 决定（原 pt*dpi/72 在 125% 缩放下把 14pt 放大到 23px，
// 覆盖了用户的字号设置）
litehtml::pixel_t SimpleContainer::pt_to_px(float pt) const {
    // 乘法 + 位移，比 MulDiv 更快
    Timer t("  pt_to_px");
    return pt * 96.0f / 72.0f;
}




std::wstring SimpleContainer::normalize_quotes(const std::wstring& src)
{
    //Timer timer("      normalize_quotes");
    std::wstring out;
    out.reserve(src.size());
    for (wchar_t ch : src)
    {
        switch (ch)
        {
        case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0xFF07:
            out.push_back(L'\''); break;
        case 0x201C: case 0x201D: case 0x201E: case 0x201F: case 0xFF02:
            out.push_back(L'\"'); break;
        default:
            out.push_back(ch);
        }
    }
    return out;
}

// ---------- 实现 ----------
ComPtr<ID2D1SolidColorBrush> SimpleContainer::getBrush(litehtml::uint_ptr hdc, const litehtml::web_color& c)
{
    //Timer timer("    getBrush");
    uint32_t key = (c.alpha << 24) | (c.red << 16) | (c.green << 8) | c.blue;
    auto it = m_brushPool.find(key);
    if (it != m_brushPool.end()) return it->second;
    ID2D1DeviceContext* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
    ComPtr<ID2D1SolidColorBrush> brush;
    rt->CreateSolidColorBrush(
        D2D1::ColorF(c.red / 255.f, c.green / 255.f, c.blue / 255.f, c.alpha / 255.f),
        &brush);
    m_brushPool[key] = brush;
    return brush;
}
const SimpleContainer::LayoutEntry* SimpleContainer::getLayout(const std::string& txt,
    litehtml::uint_ptr hFont)
{
    // 1. 先替换花引号
    auto* textFormat = reinterpret_cast<IDWriteTextFormat*>(hFont);
    if (!textFormat) { return nullptr; }
    // B2：原实现每次调用 textFormat->AddRef() 且从不 Release（每次文本运行泄漏一个引用），
    // layout 内部自持 format 引用，此处无需 AddRef
    // D10（batch10）：缓存键不再含句柄裸值——delete_font Release 后 IDWriteTextFormat
    // 地址可被新 create_font 复用，旧 LayoutEntry 会以新字体句柄命中（Layout 跨字体
    // 污染 → 折行/度量错乱 → 章节高度非确定性爆炸，batch9 第五节遗留观察 1）。
    // 与 D9（text_width 键）同构：键 = create_font 登记的 size/family + 字重/斜体 + text。
    // 描述相同的字体（同族/字号/字重/斜体）复用同一 LayoutEntry 本就语义等价，安全。
    std::string key;
    if (auto fd = m_fontDesc.find(hFont); fd != m_fontDesc.end())
    {
        // 稳定键：size/family 来自 create_font 登记，weight/style 取自
        // TextFormat 本体（与 D9 text_width 键完全同构）
        key = ":fw=" + std::to_string(fd->second.first)
            + ":fn=" + fd->second.second
            + ":w=" + std::to_string(static_cast<int>(textFormat->GetFontWeight()))
            + ":i=" + std::to_string(static_cast<int>(textFormat->GetFontStyle()))
            + ":text=" + txt;
    }
    else
    {
        // 防御路径：句柄未登记（正常不会发生），退回句柄键保底
        key = ":font=" + std::to_string(hFont) + ":text=" + txt;
    }
    auto it = m_layoutCache.find(key);
    if (it != m_layoutCache.end()) { return &it->second; }

    // B3：宽文本与布局一起入缓存，命中路径不再做 a2w/normalize_quotes
    std::wstring clean = normalize_quotes(a2w(txt));

    IDWriteTextLayout* layout = nullptr;
    HRESULT hr = m_dwrite->CreateTextLayout(clean.c_str(), (UINT32)clean.size(),
        textFormat, 8192.f, 512.f, &layout);
    if (FAILED(hr))
    {
        OutputDebugStringA("[getLayout] failed to create layout");
    }
    if (!layout) return nullptr;


    auto& entry = m_layoutCache[key];
    entry.layout = layout;          // 缓存持有创建引用（计数 1），clear_font_cache 统一 Release
    entry.wtxt = std::move(clean);
    return &entry;
}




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
void SimpleContainer::draw_text(litehtml::uint_ptr hdc,
    const char* text,
    litehtml::uint_ptr hFont,
    litehtml::web_color color,
    const litehtml::position& pos)
{
    Timer t("  draw_text");
    if (!text || !*text || !hFont) return;
    auto* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
    auto* textFormat = reinterpret_cast<IDWriteTextFormat*>(hFont);
    if (!textFormat) return;

    // 1. 画刷
    //std::unique_ptr<Timer> timer = std::make_unique<Timer> ("    [getBrush]");
    auto brush = getBrush(hdc, color);
    if (!brush) return;
    //timer.reset();
    // 2. 文本
    const auto* entry = getLayout(text, hFont);
    if (!entry || !entry->layout) { return; }
    auto* layout = entry->layout;
    const std::wstring& wtxt = entry->wtxt;   // B3：复用缓存内宽文本







    //timer = std::make_unique<Timer>("    [record_char_boxes]");

    //timer.reset();
    // 3. 绘制文本
    //timer = std::make_unique<Timer>("    [DrawTextLayout]");
    rt->DrawTextLayout(D2D1::Point2F(static_cast<float>(pos.x),
        static_cast<float>(pos.y)),
        layout, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
    // 记录字符盒：选区/命中测试/复制的基础（含 DjVu 透明文字层）
    // P2-2 门控：逐字符 HitTestTextPosition 很贵，仅在可能用到字符盒的帧记录
    // （条件见 s_charBoxGateOn 处注释）；纯文本始终累积，保证无选区时 Ctrl+F 仍可查找。
    static const UINT dblclkMs = GetDoubleClickTime();
    const bool needBoxes = !s_charBoxGateOn || m_selecting ||
        (m_selStart >= 0 && m_selEnd >= 0) || !m_pending_highlight.empty() ||
        (GetTickCount() - s_lastLButtonDownMs) <= dblclkMs + 100;
    if (needBoxes)
        record_char_boxes(layout, wtxt, GetMainFontNameFromTextLayout(layout), pos);
    else
        m_plainText += wtxt;
   //timer.reset();

    // 4. 绘制装饰线（下划线 / 删除线 / 上划线）
    //timer = std::make_unique<Timer>("    [draw_decoration]");
    //draw_decoration(hdc, fp, color, pos, layout.Get());
    //timer.reset();
}
//void SimpleContainer::draw_decoration(litehtml::uint_ptr hdc, const FontPair* fp,
//    litehtml::web_color color,
//    const litehtml::position& pos,
//    IDWriteTextLayout* layout)
//{
//    Timer timer("    draw_decoration");
//    if (fp->descr.decoration_line == litehtml::text_decoration_line_none)
//        return;
//    auto* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
//    /* 1. 文本整体尺寸 */
//    DWRITE_TEXT_METRICS tm{};
//    layout->GetMetrics(&tm);
//    if (tm.width <= 0) return;
//
//    /* 2. 取第一行的 baseline */
//    std::vector<DWRITE_LINE_METRICS> lineMetrics;
//    UINT32 lineCount = 0;
//    layout->GetLineMetrics(nullptr, 0, &lineCount);
//    if (lineCount == 0) return;
//    lineMetrics.resize(lineCount);
//    layout->GetLineMetrics(lineMetrics.data(), lineCount, &lineCount);
//
//    const float baseline = lineMetrics[0].baseline;
//    const float yBase = static_cast<float>(pos.y) + baseline;
//
//    /* 3. 画刷 */
//    auto brush = getBrush(hdc, fp->descr.decoration_color.is_current_color
//        ? color
//        : fp->descr.decoration_color);
//    if (!brush) return;
//
//    /* 4. 线粗：先用 1 px，后续可按 decoration_thickness 计算 */
//    const float thick = fp->descr.decoration_thickness.val();
//
//    /* 5. 绘制三种装饰线 */
//    const float x0 = static_cast<float>(pos.x);
//    const float x1 = x0 + tm.width;
//
//    /* 下划线 */
//    if (fp->descr.decoration_line & litehtml::text_decoration_line_underline)
//    {
//        const float y = yBase + 1.0f;   // 可根据字体度量再微调
//        rt->DrawLine({ x0, y }, { x1, y }, brush.Get(), thick);
//    }
//
//    /* 删除线 */
//    if (fp->descr.decoration_line & litehtml::text_decoration_line_line_through)
//    {
//        const float y = yBase - lineMetrics[0].height * 0.35f;
//        rt->DrawLine({ x0, y }, { x1, y }, brush.Get(), thick);
//    }
//
//    /* 上划线 */
//    if (fp->descr.decoration_line & litehtml::text_decoration_line_overline)
//    {
//        const float y = yBase - lineMetrics[0].height;
//        rt->DrawLine({ x0, y }, { x1, y }, brush.Get(), thick);
//    }
//}
// ----------------------------------------------------------
// 工具：根据 box 类型返回实际矩形
// ----------------------------------------------------------
static litehtml::position clip_box(const litehtml::background_layer& layer,
    litehtml::background_box box_type)
{
    switch (box_type)
    {
    case litehtml::background_box_content:
    case litehtml::background_box_padding:
        // 你的版本没有 content_box / padding_box，统一回退到 border_box
        return layer.border_box;
    default:
        return layer.border_box;
    }
}

// ----------------------------------------------------------
// 工具：加载位图（WIC -> D2D）
// ----------------------------------------------------------

ComPtr<ID2D1Bitmap> SimpleContainer::getBitmap(litehtml::uint_ptr hdc, std::string url)
{
    /* ---------- 1. 取缓存位图 ---------- */
    std::lock_guard<std::mutex> lock(m_imgCacheMutex);



    /* ---------- 2. 取/建 D2D 位图 ---------- */
    ComPtr<ID2D1Bitmap> bmp = m_d2dBmpCache[url];   // 引用现有或新建
    if (!bmp) {
        auto it = m_img_cache.find(url);

        if (it == m_img_cache.end()) { return nullptr; }

        ImageFrame& frame = it->second;

        if (frame.rgba.empty())
        {
            if (!g_book) { return nullptr; }


            auto dot = url.find_last_of('.');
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
                return nullptr;
            }


        }

        if (frame.rgba.empty()) return nullptr;
        auto* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
        D2D1_BITMAP_PROPERTIES bp =
            D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                    D2D1_ALPHA_MODE_PREMULTIPLIED));
        rt->CreateBitmap(
            D2D1::SizeU(frame.width, frame.height),
            frame.rgba.data(),
            frame.stride,
            bp,
            &bmp);
        if (!bmp) return nullptr;
        m_d2dBmpCache.emplace(url, bmp);

    }
    return bmp;
}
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
    ID2D1DeviceContext* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);

    auto bmp = getBitmap(hdc, url);
    if (!bmp) { return; }


    /* ---------- 2. 计算目标矩形 ---------- */
    D2D1_RECT_F dst = D2D1::RectF(
        float(layer.border_box.left()),
        float(layer.border_box.top()),
        float(layer.border_box.right()),
        float(layer.border_box.bottom()));

    /* ---------- 3. 计算绘制区域（cover / contain / stretch） ---------- */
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

    //std::string border_txt = "[border_box] " + \
    //    std::to_string(layer.border_box.left()) + ", " + \
    //    std::to_string(layer.border_box.top()) + ", " + \
    //    std::to_string(layer.border_box.right()) + ", " + \
    //    std::to_string(layer.border_box.bottom()) + "\n";
    //std::string clip_txt = "[clip_box]   " + \
    //    std::to_string(layer.clip_box.left()) + ", " + \
    //    std::to_string(layer.clip_box.top()) + ", " + \
    //    std::to_string(layer.clip_box.right()) + ", " + \
    //    std::to_string(layer.clip_box.bottom()) + "\n";
    //std::string origin_txt = "[origin_box] " + \
    //    std::to_string(layer.origin_box.left()) + ", " + \
    //    std::to_string(layer.origin_box.top()) + ", " + \
    //    std::to_string(layer.origin_box.right()) + ", " + \
    //    std::to_string(layer.origin_box.bottom()) + "\n";
    //std::string draw_txt = "[draw_box]   " + \
    //    std::to_string(drawRect.left) + ", " + \
    //    std::to_string(drawRect.top) + ", " + \
    //    std::to_string(drawRect.right) + ", " + \
    //    std::to_string(drawRect.bottom) + "\n";
    //OutputDebugStringA(origin_txt.c_str());
    //OutputDebugStringA(border_txt.c_str());
    //OutputDebugStringA(clip_txt.c_str());
    //OutputDebugStringA(draw_txt.c_str());
    //OutputDebugStringA("\n");
    /* ---------- 4. 绘制 ---------- */

    rt->DrawBitmap(bmp.Get(), drawRect, 1.0f,
        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,
        D2D1::RectF(0, 0, imgW, imgH));

}

inline bool SimpleContainer::is_all_zero(const litehtml::border_radiuses& r)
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
void SimpleContainer::draw_solid_fill(litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const litehtml::web_color& color)
{
    Timer t("  draw_solid_fill");
    // 1. 取出 D2D 渲染目标
    ID2D1DeviceContext* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
    if (!rt) return;

    // 2. 创建/复用纯色画刷
    auto brush = getBrush(hdc, color);

    if (!brush) return;

    // 3. 计算要填充的矩形（border_box）
    D2D1_RECT_F rc = D2D1::RectF(
        static_cast<float>(layer.border_box.left()),
        static_cast<float>(layer.border_box.top()),
        static_cast<float>(layer.border_box.right()),
        static_cast<float>(layer.border_box.bottom()));


    // 4. 若存在圆角，用圆角矩形；否则直接矩形
    if (is_all_zero(layer.border_radius))
    {
        rt->FillRectangle(rc, brush.Get());
    }
    else
    {
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            rc,
            static_cast<float>(layer.border_radius.top_left_x),
            static_cast<float>(layer.border_radius.top_left_y));
        rt->FillRoundedRectangle(rr, brush.Get());
    }
}


void SimpleContainer::draw_linear_gradient(
    litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const litehtml::background_layer::linear_gradient& g)
{
    Timer t("  draw_linear_gradient");
    ID2D1DeviceContext* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
    if (!rt) return;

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
    if (FAILED(rt->CreateGradientStopCollection(
        stops.data(),
        static_cast<UINT>(stops.size()),
        D2D1_GAMMA_2_2,
        D2D1_EXTEND_MODE_CLAMP,
        &stopColl)))
        return;

    // 3. 创建线性渐变画刷
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> brush;
    if (FAILED(rt->CreateLinearGradientBrush(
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
        rt->FillRectangle(rc, brush.Get());
    else
    {
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            rc,
            static_cast<float>(r.top_left_x),
            static_cast<float>(r.top_left_y));
        rt->FillRoundedRectangle(rr, brush.Get());
    }
}


void SimpleContainer::draw_radial_gradient(
    litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const litehtml::background_layer::radial_gradient& g)
{
    Timer t("  draw_radial_gradient");
    ID2D1DeviceContext* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
    if (!rt) return;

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
    if (FAILED(rt->CreateGradientStopCollection(
        stops.data(),
        static_cast<UINT>(stops.size()),
        D2D1_GAMMA_2_2,
        D2D1_EXTEND_MODE_CLAMP,
        &stopColl)))
        return;

    // 3. 创建径向渐变画刷
    ComPtr<ID2D1RadialGradientBrush> brush;
    if (FAILED(rt->CreateRadialGradientBrush(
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
        rt->FillRectangle(rc, brush.Get());
    else
    {
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            rc,
            static_cast<float>(r.top_left_x),
            static_cast<float>(r.top_left_y));
        rt->FillRoundedRectangle(rr, brush.Get());
    }
}


// 角度归一化到
static inline float normalize_angle(float a)
{
    a = fmodf(a, 2.0f * float(M_PI));
    return a < 0 ? a + 2.0f * float(M_PI) : a;
}

// 在色标数组中按角度(0..1) 线性插值颜色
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

// ---------- P2-4：conic 渐变位图缓存 ----------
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
static std::vector<std::pair<ConicBmpKey, ComPtr<ID2D1Bitmap>>> s_conicBmpCache;
static constexpr size_t CONIC_BMP_CACHE_MAX = 8;   // 每条约 1MB，设上限防内存上涨

static ComPtr<ID2D1Bitmap>* find_conic_bmp(const ConicBmpKey& key)
{
    for (auto& kv : s_conicBmpCache)
        if (kv.first == key) return &kv.second;
    return nullptr;
}

void SimpleContainer::draw_conic_gradient(
    litehtml::uint_ptr hdc,
    const litehtml::background_layer& layer,
    const litehtml::background_layer::conic_gradient& g)
{
    Timer t("  draw_conic_gradient");
    ID2D1DeviceContext* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
    if (!rt) return;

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
    ConicBmpKey conicKey{ rt, g.angle, g.color_points };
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
        if (FAILED(rt->CreateBitmap(
            D2D1::SizeU(bmpSize, bmpSize),
            pixels.data(),
            stride,
            props,
            &bmp)))
            return;

        // 写入缓存（超过上限先整体清空；换书时 clear() 也会清）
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
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (no_radius)
    {
        rt->DrawBitmap(bmp.Get(), rc);
    }
    else
    {
        // 用圆角矩形裁剪
        ComPtr<ID2D1Layer> layerPtr;
        rt->CreateLayer(nullptr, &layerPtr);
        rt->PushLayer(
            D2D1::LayerParameters(
                rc,
                nullptr,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                D2D1::IdentityMatrix(),
                1.0f,
                nullptr,
                D2D1_LAYER_OPTIONS_NONE),
            layerPtr.Get());

        rt->DrawBitmap(bmp.Get(), rc);

        rt->PopLayer();
    }
}

void SimpleContainer::draw_list_marker(
    litehtml::uint_ptr hdc,
    const litehtml::list_marker& marker)
{
    Timer t("  draw_list_marker");
    ID2D1DeviceContext* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
    if (!rt) return;

    // 1. 基础信息
    const float x = static_cast<float>(marker.pos.x);
    const float y = static_cast<float>(marker.pos.y);
    const float sz = static_cast<float>(marker.pos.width);
    const D2D1_COLOR_F color = D2D1::ColorF(
        marker.color.red / 255.0f,
        marker.color.green / 255.0f,
        marker.color.blue / 255.0f,
        marker.color.alpha / 255.0f);

    ComPtr<ID2D1SolidColorBrush> brush = getBrush(hdc, marker.color);
    if (!brush) { return; }

    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    switch (marker.marker_type)
    {
    case litehtml::list_style_type_disc:
    {
        rt->FillEllipse(
            D2D1::Ellipse(D2D1::Point2F(x + sz * 0.5f, y + sz * 0.5f), sz * 0.5f, sz * 0.5f),
            brush.Get());
    }
    break;

    case litehtml::list_style_type_circle:
    {
        rt->DrawEllipse(
            D2D1::Ellipse(D2D1::Point2F(x + sz * 0.5f, y + sz * 0.5f), sz * 0.5f, sz * 0.5f),
            brush.Get(),
            sz * 0.1f); // 线宽
    }
    break;

    case litehtml::list_style_type_square:
    {
        const D2D1_RECT_F rc = D2D1::RectF(x, y, x + sz, y + sz);
        rt->FillRectangle(rc, brush.Get());
    }
    break;

    default:
        // 其他类型（decimal、lower-alpha 等）由文本层绘制，这里忽略
        break;
    }
}


namespace {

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

void SimpleContainer::draw_borders(litehtml::uint_ptr hdc,
    const litehtml::borders& borders,
    const litehtml::position& draw_pos,
    bool root)
{
    Timer ti("  draw_borders");
    if (!hdc) return;
    auto* rt = reinterpret_cast<ID2D1DeviceContext*>(hdc);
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
    rt->GetFactory(&factory);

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
        rt->CreateSolidColorBrush(clr, &brush);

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
        rt->DrawGeometry(sidePath.Get(), brush.Get(), side.width);
    }
}
// 工具：转小写
std::wstring  SimpleContainer::toLower(std::wstring s)
{
    std::transform(s.begin(), s.end(), s.begin(), towlower);
    return s;
}



std::vector<std::string>
SimpleContainer::split_font_list(const std::string& src)
{
    //Timer timer("      split_font_list");
    std::vector<std::string> out;
    std::string token;
    for (size_t i = 0, n = src.size(); i < n; ++i)
    {
        if (src[i] == ',')
        {
            token = trim_any(token);
            if (!token.empty()) {
                auto fonAlias = get_font_alias(token);
                out.insert(out.end(), fonAlias.begin(), fonAlias.end());
                token.clear();
            }
        }
        else
        {
            token += src[i];
        }
    }
    token = trim_any(token);
    if (!token.empty())
    {
        auto fonAlias = get_font_alias(token);
        out.insert(out.end(), fonAlias.begin(), fonAlias.end());
    }
    return out;
};

std::vector<std::string> SimpleContainer::get_font_alias(std::string fontName)
{
    std::vector<std::string> fontAlias{ fontName };
    if (g_cfg.enableEPUBFonts)
    {
        for (const auto& kv : m_fontBin)
            if (kv.first.family == fontName)
            {
                fontAlias.insert(fontAlias.end(), kv.second.begin(), kv.second.end());
                break;
            }

    }
    return fontAlias;
}
void SimpleContainer::InitDefaultFont()
{
    const std::vector<std::wstring> SystemReadingFontPaths = {
        // 1. 微软雅黑 - 中英文屏幕显示效果俱佳
        L"C:\\Windows\\Fonts\\msyh.ttc",           // 微软雅黑常规
        L"C:\\Windows\\Fonts\\msyhbd.ttc",         // 微软雅黑粗体
        L"C:\\Windows\\Fonts\\msyhl.ttc",          // 微软雅黑细体

        // 2. Segoe UI系列 - Windows系统UI字体，屏幕阅读友好
        L"C:\\Windows\\Fonts\\segoeui.ttf",         // Segoe UI常规
        L"C:\\Windows\\Fonts\\segoeuib.ttf",        // Segoe UI粗体
        L"C:\\Windows\\Fonts\\segoeuii.ttf",        // Segoe UI斜体
        L"C:\\Windows\\Fonts\\segoeuiz.ttf",        // Segoe UI可变字体
        L"C:\\Windows\\Fonts\\seguisym.ttf",        // Segoe UI符号

        // 3. 衬线字体（适合打印和电子书阅读）
        L"C:\\Windows\\Fonts\\times.ttf",           // Times New Roman（经典衬线）
        L"C:\\Windows\\Fonts\\timesbd.ttf",         // Times New Roman粗体
        L"C:\\Windows\\Fonts\\timesbi.ttf",         // Times New Roman粗斜体
        L"C:\\Windows\\Fonts\\timesi.ttf",          // Times New Roman斜体

        L"C:\\Windows\\Fonts\\cambria.ttc",         // Cambria（Office默认衬线）
        L"C:\\Windows\\Fonts\\cambriab.ttf",        // Cambria粗体
        L"C:\\Windows\\Fonts\\cambriai.ttf",        // Cambria斜体
        L"C:\\Windows\\Fonts\\cambriaz.ttf",        // Cambria可变字体


        L"C:\\Windows\\Fonts\\constanb.ttf",        // Constantia粗体
        L"C:\\Windows\\Fonts\\constani.ttf",        // Constantia斜体

        // 4. 无衬线字体（现代屏幕阅读）
        L"C:\\Windows\\Fonts\\arial.ttf",           // Arial（经典无衬线）
        L"C:\\Windows\\Fonts\\arialbd.ttf",         // Arial粗体
        L"C:\\Windows\\Fonts\\arialbi.ttf",         // Arial粗斜体
        L"C:\\Windows\\Fonts\\ariali.ttf",          // Arial斜体

        L"C:\\Windows\\Fonts\\calibri.ttf",         // Calibri（Office默认）
        L"C:\\Windows\\Fonts\\calibrib.ttf",        // Calibri粗体
        L"C:\\Windows\\Fonts\\calibrii.ttf",        // Calibri斜体
        L"C:\\Windows\\Fonts\\calibriz.ttf",        // Calibri可变字体

        L"C:\\Windows\\Fonts\\verdana.ttf",         // Verdana（高可读性）
        L"C:\\Windows\\Fonts\\verdanab.ttf",        // Verdana粗体
        L"C:\\Windows\\Fonts\\verdanai.ttf",        // Verdana斜体
        L"C:\\Windows\\Fonts\\verdanaz.ttf",        // Verdana可变字体

        // 5. 等宽字体（代码和技术文档）
        L"C:\\Windows\\Fonts\\consola.ttf",         // Consolas（编程字体）
        L"C:\\Windows\\Fonts\\consolab.ttf",        // Consolas粗体
        L"C:\\Windows\\Fonts\\consolai.ttf",        // Consolas斜体
        L"C:\\Windows\\Fonts\\consolaz.ttf",        // Consolas可变字体

        L"C:\\Windows\\Fonts\\cour.ttf",            // Courier New（经典等宽）
        L"C:\\Windows\\Fonts\\courbd.ttf",          // Courier New粗体
        L"C:\\Windows\\Fonts\\courbi.ttf",          // Courier New粗斜体
        L"C:\\Windows\\Fonts\\couri.ttf",           // Courier New斜体

        // 6. 现代字体（Windows 10/11新增）

        L"C:\\Windows\\Fonts\\CascadiaCode.ttf",    // Cascadia Code（新编程字体）
        L"C:\\Windows\\Fonts\\CascadiaMono.ttf",    // Cascadia Mono
    };
    for (auto& name : SystemReadingFontPaths)
    {
        ComPtr<IDWriteFontFile> file;
        if (FAILED(m_dwrite->CreateFontFileReference(name.c_str(), nullptr, &file)))
            continue;
        BOOL isSupported = FALSE;
        DWRITE_FONT_FILE_TYPE fileType = DWRITE_FONT_FILE_TYPE_UNKNOWN;
        DWRITE_FONT_FACE_TYPE faceType = DWRITE_FONT_FACE_TYPE_UNKNOWN;
        UINT32  faceCount = 0;
        if (FAILED(file->Analyze(
            &isSupported,
            &fileType,
            &faceType,
            &faceCount)) || !isSupported || faceCount < 1)
        {
            continue;
        }
        m_defaultFontFiles.push_back(file);

        //std::wstring wtxt = L" 加载系统字体成功：" + name + L"\n";
        //OutputDebugStringW(wtxt.c_str());
    }
    BuildFontCollection();
}

bool SimpleContainer::AddPrivateFont(const wchar_t* path)
{
    ComPtr<IDWriteFontFile> file;
    if (FAILED(m_dwrite->CreateFontFileReference(path, nullptr, &file)))
        return false;
    BOOL isSupported = FALSE;
    DWRITE_FONT_FILE_TYPE fileType = DWRITE_FONT_FILE_TYPE_UNKNOWN;
    DWRITE_FONT_FACE_TYPE faceType = DWRITE_FONT_FACE_TYPE_UNKNOWN;
    UINT32  faceCount = 0;
    if (FAILED(file->Analyze(
        &isSupported,
        &fileType,
        &faceType,
        &faceCount)) || !isSupported || faceCount < 1)
    {
        return false;
    }
    // 用系统自带的“文件集合加载器”

    m_privateFontFiles.push_back(file);

    return true;
}
bool SimpleContainer::BuildFontCollection()
{
    if (m_privateFontFiles.empty() && m_defaultFontFiles.empty())
        return false;

    // 将字体文件指针数组传递给创建函数
    std::vector<IDWriteFontFile*> rawFiles;
    for (auto& file : m_privateFontFiles)
    {
        rawFiles.push_back(file.Get());
    }
    for (auto& file : m_defaultFontFiles)
    {
        rawFiles.push_back(file.Get());
    }

    // 创建字体集合
    HRESULT hr = m_dwrite->CreateCustomFontCollection(
        m_loader.Get(),  // 使用默认加载器
        rawFiles.data(),
        static_cast<UINT32>(rawFiles.size()),
        &m_privateFonts);

    return SUCCEEDED(hr);
}

void PrintFontCollectionFontNames(IDWriteFontCollection* fontCollection)
{
    if (!fontCollection)
    {
        std::wcout << L"Font collection is null" << std::endl;
        return;
    }

    UINT32 familyCount = fontCollection->GetFontFamilyCount();
    std::wcout << L"Font families in collection: " << familyCount << std::endl << std::endl;

    for (UINT32 familyIndex = 0; familyIndex < familyCount; familyIndex++)
    {
        IDWriteFontFamily* family = nullptr;
        HRESULT hr = fontCollection->GetFontFamily(familyIndex, &family);
        if (FAILED(hr)) continue;

        // Get family name
        IDWriteLocalizedStrings* names = nullptr;
        hr = family->GetFamilyNames(&names);
        if (SUCCEEDED(hr))
        {
            UINT32 nameCount = names->GetCount();
            for (UINT32 nameIndex = 0; nameIndex < nameCount; nameIndex++)
            {
                wchar_t nameBuffer[100];
                UINT32 length = 0;
                names->GetStringLength(nameIndex, &length);
                if (length < 100)
                {
                    names->GetString(nameIndex, nameBuffer, length + 1);
                    std::wcout << L"[" << familyIndex << L"] " << nameBuffer << L" ";
                }
            }
            names->Release();
        }
        else
        {
            std::wcout << L"[" << familyIndex << L"] <Unknown> ";
        }

        // Get font count in this family
        UINT32 fontCount = family->GetFontCount();
        std::wcout << L"(" << fontCount << L" fonts)" << std::endl;

        // Print each font in this family
        for (UINT32 fontIndex = 0; fontIndex < fontCount; fontIndex++)
        {
            IDWriteFont* font = nullptr;
            hr = family->GetFont(fontIndex, &font);
            if (SUCCEEDED(hr))
            {
                // Get weight
                DWRITE_FONT_WEIGHT weight = font->GetWeight();
                const wchar_t* weightName = L"Normal";
                if (weight < 400) weightName = L"Light";
                else if (weight > 400) weightName = L"Bold";
                else if (weight == 400) weightName = L"Normal";
                else if (weight == 700) weightName = L"Bold";

                // Get style
                DWRITE_FONT_STYLE style = font->GetStyle();
                const wchar_t* styleName = L"Normal";
                if (style == DWRITE_FONT_STYLE_NORMAL) styleName = L"Normal";
                else if (style == DWRITE_FONT_STYLE_ITALIC) styleName = L"Italic";
                else if (style == DWRITE_FONT_STYLE_OBLIQUE) styleName = L"Oblique";

                // Get stretch
                DWRITE_FONT_STRETCH stretch = font->GetStretch();
                const wchar_t* stretchName = L"Normal";
                if (stretch == DWRITE_FONT_STRETCH_NORMAL) stretchName = L"Normal";
                else if (stretch < DWRITE_FONT_STRETCH_NORMAL) stretchName = L"Condensed";
                else if (stretch > DWRITE_FONT_STRETCH_NORMAL) stretchName = L"Expanded";

                std::wcout << L"  [" << fontIndex << L"] "
                    << weightName << L" "
                    << styleName << L" "
                    << stretchName
                    << L" (Weight: " << weight
                    << L", Stretch: " << stretch << L")" << std::endl;

                font->Release();
            }
        }

        family->Release();
        std::wcout << std::endl;
    }
}
litehtml::uint_ptr SimpleContainer::create_font(const litehtml::font_description& descr,
    const litehtml::document* doc,
    litehtml::font_metrics* fm)
{
    Timer t("  create_font");
    if (!m_dwrite || !fm) return 0;

    /*----------------------------------------------------------
      1. 把 font-family 字符串拆成单个字体名
    ----------------------------------------------------------*/
    std::vector<std::string> faces;
    if (!descr.family.empty() && !g_cfg.enableCustomFont)
    {
        faces = split_font_list(descr.family);
    }
    else
    {
        faces.push_back(g_cfg.font_name);
    }

    // 默认字体兜底

    faces.push_back(g_cfg.default_font_name);
    //PrintFontCollectionFontNames(m_privateFonts.Get());

    // 2. 从文本格式获取字体



    static const bool s_dbg = [] {
        char b[8] = {};
        return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
    }();

    std::wstring familyName = L"";
    UINT32 familyIndex = 0;
    BOOL exists = FALSE;
    for (auto& name : faces)
    {
        //std::wstring wtxt = familyName + L" ";
        //OutputDebugStringW(wtxt.c_str());
        familyName = a2w(name);
        m_privateFonts->FindFamilyName(familyName.c_str(), &familyIndex, &exists);
        if (exists) break;



    }
    //OutputDebugStringW(L"\n");
    if (!exists && s_dbg)
    {
        // 容器审计 D2：家族 miss 不再 return 0+零 metrics，改走下方回退路径
        fprintf(stderr, "[FONT] MISS family='%s' size=%d -> fallback to '%s'\n",
            descr.family.c_str(), (int)descr.size, g_cfg.default_font_name.c_str());
    }

    // 3. 获取字体族和字体（仅在家族命中时）
    Microsoft::WRL::ComPtr<IDWriteFont> font;
    if (exists)
    {
        Microsoft::WRL::ComPtr<IDWriteFontFamily> fontFamilyObj;
        if (SUCCEEDED(m_privateFonts->GetFontFamily(familyIndex, &fontFamilyObj)))
        {
            fontFamilyObj->GetFirstMatchingFont(
                static_cast<DWRITE_FONT_WEIGHT>(descr.weight),
                DWRITE_FONT_STRETCH_NORMAL,
                descr.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                &font);
        }
    }


    // P0-2：检查 HRESULT；失败时回退默认字体格式并记日志，避免把未初始化指针交给 litehtml
    IDWriteTextFormat* textFormat = nullptr;
    if (font)
    {
        HRESULT hrFmt = m_dwrite->CreateTextFormat(
            familyName.c_str(), m_privateFonts.Get(),
            static_cast<DWRITE_FONT_WEIGHT>(descr.weight),
            descr.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            static_cast<float>(descr.size), L"", &textFormat);
        if (FAILED(hrFmt) || !textFormat)
        {
            OutputDebugStringW(L"[create_font] CreateTextFormat failed, fallback to default\n");
        }
    }

    if (!textFormat)
    {
        // D2：家族 miss（或建格式失败）→ 回退 default_font_name 系统集合建 TextFormat。
        // 不能 return 0+不填 fm：litehtml add_font（document.cpp:490-508）不校验返回值，
        // 0 句柄+全零 metrics 会按 descr.hash() 永久缓存 → 文字消失/行塌缩且不可逆。
        // 仅当回退也失败才 return 0。
        familyName = a2w(g_cfg.default_font_name);
        HRESULT hrFmt = m_dwrite->CreateTextFormat(
            familyName.c_str(), nullptr,
            static_cast<DWRITE_FONT_WEIGHT>(descr.weight),
            descr.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            static_cast<float>(descr.size), L"", &textFormat);
        if (FAILED(hrFmt) || !textFormat)
        {
            OutputDebugStringW(L"[create_font] fallback CreateTextFormat failed\n");
            return 0;   // litehtml 约定 0 = 无效字体句柄；仅回退也失败才到这里
        }
        // 回退字体的 DWrite metrics 必须按成功路径算法填满 fm：从系统集合取对应 IDWriteFont
        font.Reset();
        Microsoft::WRL::ComPtr<IDWriteFontCollection> sysColl;
        if (SUCCEEDED(m_dwrite->GetSystemFontCollection(&sysColl, FALSE)))
        {
            UINT32 sysIndex = 0;
            BOOL sysExists = FALSE;
            sysColl->FindFamilyName(familyName.c_str(), &sysIndex, &sysExists);
            if (sysExists)
            {
                Microsoft::WRL::ComPtr<IDWriteFontFamily> sysFam;
                if (SUCCEEDED(sysColl->GetFontFamily(sysIndex, &sysFam)))
                {
                    sysFam->GetFirstMatchingFont(
                        static_cast<DWRITE_FONT_WEIGHT>(descr.weight),
                        DWRITE_FONT_STRETCH_NORMAL,
                        descr.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                        &font);
                }
            }
        }
        if (!font)
        {
            // 拿不到回退字体的 metrics：仍不能把零 metrics 交给 litehtml（D2）
            if (s_dbg)
                fprintf(stderr, "[FONT] FALLBACK '%s' metrics unavailable -> handle=0\n",
                    g_cfg.default_font_name.c_str());
            textFormat->Release();
            return 0;
        }
    }


    DWRITE_FONT_METRICS m{};
    font->GetMetrics(&m);
    const float dip = descr.size / static_cast<float>(m.designUnitsPerEm);

    fm->font_size = descr.size;
    fm->ascent = m.ascent * dip;
    fm->descent = m.descent * dip;
    fm->height = (m.ascent + m.descent + m.lineGap) * dip;
    fm->x_height = m.xHeight * dip;
    fm->draw_spaces = true;
    //fm->draw_spaces = descr.style == litehtml::font_style_italic || descr.decoration_line != litehtml::text_decoration_line_none;
    fm->ch_width = fm->font_size * 3 / 5;
    fm->sub_shift = descr.size / 5;
    fm->super_shift = descr.size / 3;




    // D9：成功路径登记句柄→(size, family)。text_width 改用该稳定信息做缓存键，
    // 替代句柄裸值（Release 后地址复用会把 A 字体的宽度串给 B 字体）。
    litehtml::uint_ptr hFont = reinterpret_cast<litehtml::uint_ptr>(textFormat);
    m_fontDesc[hFont] = { static_cast<int>(descr.size), w2a(familyName) };
    // batch10 任务 1 插桩：句柄复用史。若 D10 稳定键之外的路径仍出现跨字体污染，
    // 可用 (句柄, 描述, 时刻) 回查爆炸帧前的 create/delete 序列
    SCLOG("[FONT] create h=%llu size=%d family='%s' w=%d i=%d tick=%u\n",
        (unsigned long long)hFont, (int)descr.size, descr.family.c_str(),
        (int)descr.weight, (int)descr.style, (unsigned)GetTickCount());
    return hFont;
}


void SimpleContainer::delete_font(litehtml::uint_ptr h)
{
    Timer t("  delete_font");
    if (!h) return;

    // batch10 任务 1 插桩：句柄注销时刻（与 create 配对，供地址复用回查）
    SCLOG("[FONT] delete h=%llu tick=%u\n", (unsigned long long)h, (unsigned)GetTickCount());
    m_fontDesc.erase(h);   // D9：句柄注销，防地址复用后误配旧字体描述
    auto textFormat = reinterpret_cast<IDWriteTextFormat*>(h);
    if (textFormat) { textFormat->Release(); }
}


litehtml::pixel_t SimpleContainer::text_width(const char* text,
    litehtml::uint_ptr hFont)
{
    Timer t("  text_width");
    if (!text || !*text || !hFont) return 0;
    auto* textFormat = reinterpret_cast<IDWriteTextFormat*>(hFont);

    // D9：缓存键不再含句柄裸值——句柄 Release 后地址可被复用，跨字体同址串宽导致
    // 非确定性折行。改用 create_font 登记的 size/family 稳定键（family 含逗号/引号
    // 也不影响：键只需稳定唯一）；同族同号不同字重/斜体再按 TextFormat 的
    // GetFontWeight/GetFontStyle 区分，避免 bold/normal 宽度互串。
    std::string key;
    if (auto fd = m_fontDesc.find(hFont); fd != m_fontDesc.end())
    {
        key = ":fw=" + std::to_string(fd->second.first)
            + ":fn=" + fd->second.second
            + ":w=" + std::to_string(static_cast<int>(textFormat->GetFontWeight()))
            + ":i=" + std::to_string(static_cast<int>(textFormat->GetFontStyle()))
            + ":text=" + std::string(text);
    }
    else
    {
        // 防御路径：句柄未登记（正常不会发生），退回句柄键保底
        key = ":font=" + std::to_string(hFont) + ":text=" + std::string(text);
    }
    auto it = m_textWidthCache.find(key);
    if (it != m_textWidthCache.end()) { return it->second; }

    // 1. 创建 TextLayout


    const auto* entry = getLayout(text, hFont);
    if (!entry || !entry->layout) { return 0; }
    auto* layout = entry->layout;





    // 3. 取逻辑宽度（已含空白、连字、kerning）
    DWRITE_TEXT_METRICS tm{};
    HRESULT hr = layout->GetMetrics(&tm);
    if (FAILED(hr)) { return 0; }


    // 4. DWrite 度量已是 96 DPI 基准 DIP，与布局坐标（px）同域，不再乘 DPI 因子
    //    （原 *m_dpi_x/96 在 125% 缩放下把宽度放大 1.25 倍，导致折行/行高异常）
    float physical = tm.widthIncludingTrailingWhitespace;
    m_textWidthCache.emplace(key, physical);
    return physical;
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



void SimpleContainer::build_rounded_rect_path(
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

void SimpleContainer::set_clip(const litehtml::position& pos,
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
    build_rounded_rect_path(sink, pos, bdr);        // 见下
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

void SimpleContainer::del_clip()
{
    Timer t("  del_clip");
    if (m_clipStack.empty()) return;
    if (m_clipStack.back())
        m_dc->PopLayer();           // 圆角
    else
        m_dc->PopAxisAlignedClip(); // 矩形
    m_clipStack.pop_back();
}




litehtml::uint_ptr SimpleContainer::getContext() { return reinterpret_cast<litehtml::uint_ptr>(m_dc.Get()); }




void SimpleContainer::resize(int w, int h)
{
    if (w <= 0 || h <= 0) return;
    m_w = w;
    m_h = h;

    // 清除高亮选择的文字
    clear_selection();
    // 1) 释放所有依赖后台缓冲的 D2D 资源
    m_dc->SetTarget(nullptr);          // 解绑
    m_targetBmp.Reset();               // 你之前叫 targetBmp，这里起名叫 m_targetBmp
    m_d2dBmpCache.clear();             // 你自己的缓存

    // 2) 调整交换链缓冲大小
    HRESULT hr = m_swapChain->ResizeBuffers(
        0,                             // 保持 BufferCount
        static_cast<UINT>(w),
        static_cast<UINT>(h),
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

    // 4) 更新 DPI（可选）

    m_dc->SetDpi(m_dpi_x, m_dpi_y);

    // P1 分页：缩放按窗口适配整页（高度优先），纸面水平居中
    // batch10（E1）：w/h 退化（0 或负）时跳过缩放与居中更新——zw/zh 除以纸面尺寸
    // 会把 m_zoom_factor 写成 0，随后的 get_viewport 除零产生垃圾视口高度，
    // body{height:100%} 解析爆炸（章节高度 1329351px 根因链第一环）
    if (g_cfg.page_mode && w > 0 && h > 0)
    {
        // 渲染 DC 按 m_dpi_x 设置过 DPI，doc 坐标 -> 物理像素 = zoom * dpi_s，
        // 适配计算必须带 dpi_s，否则 125% 下列距/纸面尺寸放大 1.25 倍超出窗口。
        const float dpi_s = dc_dpi_scale();
        const float zw = (float)w / ((float)g_cfg.page_phys_w() * dpi_s);
        const float zh = (float)h / ((float)g_cfg.page_phys_h() * dpi_s);
        m_zoom_factor = (zw < zh) ? zw : zh;
        // 与 Tools.cpp UpdateCache 同口径：g_center_offset 是 present() 缩放前的
        // **文档坐标**，可视宽 = w / (zoom * dpi_s)；按纸面内容列宽居中。
        const float doc_w = (float)w / (m_zoom_factor * dpi_s);
        g_center_offset = static_cast<int>((doc_w - (float)g_cfg.page_content_w()) * 0.5f);
    }
}





SimpleContainer::SimpleContainer(int w, int h, HWND hwnd) :
    m_w(w), m_h(h), m_hwnd(hwnd)
{

    /* 1) D2D 工厂（1.1 ） */
    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory1),
        nullptr,
        reinterpret_cast<void**>(m_d2dFactory.GetAddressOf()));
    if (FAILED(hr)) {
        OutputDebugStringA("D2D1CreateFactory failed\n");
        return;
    }

    /* 2) 计算窗口 DPI 缩放 */
    init_dpi();
    const float scale = m_dpi_x / 96.0f;


    // 2) 创建 D3D11 设备（flag 选 D3D11_CREATE_DEVICE_BGRA_SUPPORT）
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

    m_dc->SetDpi(m_dpi_x, m_dpi_y);

    /* 4) DirectWrite 工厂 */
    IDWriteFactory3* pRaw = nullptr;
    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory3),
        reinterpret_cast<IUnknown**>(&pRaw));   // OK
    m_dwrite.Attach(pRaw);   // 把裸指针交给 ComPtr 管理
    if (FAILED(hr)) {
        OutputDebugStringA("DWriteCreateFactory failed\n");
        return;
    }
    m_dwrite->CreateTextAnalyzer(&m_analyzer);
    m_loader = new FileCollectionLoader();
    m_dwrite->RegisterFontCollectionLoader(m_loader.Get());
    /* 5) 系统字体集合 */
    //hr = m_dwrite->GetSystemFontCollection(&m_systemFonts, FALSE);
    //if (FAILED(hr)) {
    //    OutputDebugStringA("GetSystemFontCollection failed\n");
    //}
    //BuildFontList();
    InitDefaultFont();
    m_dc->CreateSolidColorBrush(
        g_cfg.background_color,
        &m_backgroundBrush);
    m_dc->CreateSolidColorBrush(
        D2D1_COLOR_F{ 1.0, 0.0, 0.0, 1.0 },
        &m_debugBrush);
}


void SimpleContainer::BuildFontList()
{
    m_fontList.clear();

    auto sysColl = m_privateFonts;
    if (!sysColl)
        return;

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
    if (m_w <= 0 || m_h <= 0 || !m_dc || !m_targetBmp || !m_swapChain) return false;

    // 1) D3D11：后台缓冲 → CPU 可读暂存纹理（Present 前调用，内容为当前帧）
    Microsoft::WRL::ComPtr<IDXGISurface> back;
    HRESULT hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    if (FAILED(hr)) { shot_diag("GetBuffer", hr); return false; }
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    hr = back.As(&tex);
    if (FAILED(hr)) { shot_diag("QITex", hr); return false; }
    Microsoft::WRL::ComPtr<ID3D11Device> d3d;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    tex->GetDevice(&d3d);
    if (!d3d) { shot_diag("GetDevice", E_FAIL); return false; }
    d3d->GetImmediateContext(&ctx);
    D3D11_TEXTURE2D_DESC desc;
    tex->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> stagingTex;
    hr = d3d->CreateTexture2D(&desc, nullptr, &stagingTex);
    if (FAILED(hr)) { shot_diag("CreateTexture", hr); return false; }
    ctx->CopyResource(stagingTex.Get(), tex.Get());
    D3D11_MAPPED_SUBRESOURCE mr{};
    hr = ctx->Map(stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mr);
    if (FAILED(hr)) { shot_diag("Map", hr); return false; }

    // 2) GDI+ PNG 落盘（WIC WritePixels 在部分环境返回 0x88982F8C，弃用）
    bool ok = false;
    {
        Gdiplus::GdiplusStartupInput gsi;
        ULONG_PTR tok = 0;
        const Gdiplus::Status st0 = GdiplusStartup(&tok, &gsi, nullptr);
        do {
            if (st0 != Gdiplus::Ok) { shot_diag("gdip_start", (HRESULT)st0); break; }
            Gdiplus::Bitmap bmp(m_w, m_h, mr.RowPitch, PixelFormat32bppARGB, reinterpret_cast<BYTE*>(mr.pData));
            CLSID pngCls;
            if (FAILED(IIDFromString(L"{557CF406-1A04-11D3-9A73-0000F81EF32E}", &pngCls))) { shot_diag("clsid", E_FAIL); break; }
            const Gdiplus::Status st = bmp.Save(file.c_str(), &pngCls, nullptr);
            shot_diag(st == Gdiplus::Ok ? "gdiplus_ok" : "gdiplus_save", (HRESULT)st);
            ok = (st == Gdiplus::Ok);
        } while (false);
        Gdiplus::GdiplusShutdown(tok);
    }
    ctx->Unmap(stagingTex.Get(), 0);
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
    m_d2dBmpCache.clear();
    s_conicBmpCache.clear();   // P2-4：换书清空 conic 渐变位图缓存
    m_anchor_map.clear();
    m_doc.reset();
    m_docs.clear();
    m_doc_heights.clear();
    m_doc_prefix.clear();
    m_privateFontFiles.clear();
    //m_privateFonts.Reset();

    m_clipStack.clear();
    //m_fontCache.clear();
    for (auto& kv : m_layoutCache) {
        if (kv.second.layout) kv.second.layout->Release();   // B2：清缓存需释放布局引用
    }
    m_layoutCache.clear();
    m_brushPool.clear();
    m_textWidthCache.clear();
    m_css_cache.clear();   // D6：换书清空 CSS 缓存（键含 baseurl，跨书必须失效）
    m_fontDesc.clear();    // D9：句柄→字体描述登记随换书失效

    m_fontBin.clear();
    m_font_path.clear();

}

std::vector<FontItem> SimpleContainer::getFontList()
{
    BuildFontList();
    return m_fontList;
}

litehtml::pixel_t SimpleContainer::get_default_font_size() const
{
    Timer t("  get_default_font_size");
    return g_cfg.font_size;
}
const char* SimpleContainer::get_default_font_name() const
{
    Timer t("  get_default_font_name");
    return g_cfg.default_font_name.c_str();
}

