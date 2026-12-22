// StatusBarView.h —— 状态栏自绘行（静墨版，两行）。
//
// 布局（2026-12-22 用户最终口径）：
//   行一 = **瞬时信息**（由事件写入、过一会儿自己消失的消息：复制成功 / 打开失败 /
//          悬停提示）。没有消息时这一行为空，它不是常驻骨架。
//   行二 = **可选字段**（节/页码/进度/格式/编码/缩放/字号/行距/宽度/阅读时长/帧率/
//          渲染耗时），由字段配置决定显示哪些；一个都没配时**整行收起**。
// 两行各自独立落位：行二增删字段不改行一任何一项的 x 坐标，反之亦然。
//
// 高度只有两种取值：行二有字段 → 40 DIP（两行）；行二为空 → 24 DIP（单行）。
// 悬停 / 翻页 / 开合目录都不改高度，也不改行一文本——高度只在「配置变化」或
// 「行二空/非空」时变。
//
// 顶边 1px 发丝线（border），已读进度以 2px accent 段叠加其上；颜色全部取自
// theme::current()。
#pragma once

#include <wx/wx.h>
#include <wx/dcbuffer.h>

#include <algorithm>
#include <string>
#include <vector>

#include "../Core/Theme.h"
#include "StatusFields.h"

#include <cstdlib>
#include <cstring>

// 诊断开关（默认关）：`SR_STATUS_DIAG=1` 才计算「改前算法」对照（old_*）。
inline bool status_diag_enabled()
{
    static const bool on = [] {
        const char* env = std::getenv("SR_STATUS_DIAG");
        return env && *env && std::strcmp(env, "0") != 0;
    }();
    return on;
}

class StatusBarView : public wxPanel {
public:
    explicit StatusBarView(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, kBarHeightTwoRows))
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(wxSize(-1, kBarHeightTwoRows));
        Bind(wxEVT_PAINT, &StatusBarView::OnPaint, this);
    }

    // 内容：可选字段段 + 全书进度（0..1）+ 完整字段（右键菜单兜底）。瞬时信息走
    // SetChapterText()（老名字保留，语义是「行一的瞬时消息」）。
    void SetContent(const std::string& /*chapter*/, std::vector<status_fields::Seg> segs,
                    float progress, const std::string& fullMeta)
    {
        // 高度跟着「行二有没有字段」走，必须在早退之前判：字段从有到无（或反过来）时
        // 段集合可能先一步就与内部状态相同，早退会把高度切换吃掉（实测 alloff 仍是 40）。
        if (!segs.empty() != m_hasRow2) {
            m_hasRow2 = !segs.empty();
            SetHeight(m_hasRow2 ? kBarHeightTwoRows : kBarHeightSingleRow);
        }
        // 内容未变不触发重绘（帧率定时器 4Hz 刷新在高 DPI 下会放大成整窗重绘成本）。
        if (m_transient.empty() && progress == m_progress && fullMeta == m_full &&
            segs.size() == m_segs.size()) {
            bool same = true;
            for (size_t i = 0; i < segs.size(); ++i) {
                if (segs[i].key != m_segs[i].key || segs[i].text != m_segs[i].text) {
                    same = false;
                    break;
                }
            }
            if (same) return;
        }
        m_transient.clear();          // 正式内容到达即结束瞬时消息
        m_segs = std::move(segs);
        m_progress = std::clamp(progress, 0.0f, 1.0f);
        m_full = fullMeta;
        ApplyHeight();                // 行二有/无字段 -> 双行/单行（高度只在这里变）
        Refresh(false);
    }

    // 行一的瞬时消息（set_status_text）：整行替换行一，行二照常显示字段。
    void SetChapterText(const std::string& text)
    {
        if (m_transient == text) return;
        m_transient = text;
        Refresh(false);
    }

    // 钩子取证：行一当前文本（无消息时为空）。
    const std::string& ChapterText() const { return m_transient; }
    const std::string& FullMeta() const { return m_full; }
    bool HasMeta() const { return !m_segs.empty(); }
    // 钩子取证：行二当前是否存在。
    bool HasSecondRow() const { return m_hasRow2; }
    int BarHeight() const { return GetSize().GetHeight(); }

    // 行二实际渲染的字段文本（测试/诊断用）：段间以 " · " 连接。
    std::string MetaText() const
    {
        std::string out;
        for (const auto& s : m_segs) {
            if (!out.empty()) out += " · ";
            out += s.text;
        }
        return out;
    }

    void ApplyTheme() { Refresh(false); }

    // 离屏渲染（取证用）：同一套绘制代码画进内存位图。本机没有桌面抓图、状态栏又是
    // wx 子窗口（不进画布合成），所以位图只能这样拿。suppressTransient=true 时
    // 临时抑制行一，得到「只有字段」的基准帧。
    bool RenderToBitmap(wxBitmap& out, const wxSize& sz, bool suppressTransient)
    {
        if (sz.x <= 0 || sz.y <= 0) return false;
        wxBitmap bmp(sz.x, sz.y, 32);
        if (!bmp.IsOk()) return false;
        const std::string saved = m_transient;
        if (suppressTransient) m_transient.clear();
        {
            wxMemoryDC mdc(bmp);
            Render(mdc, sz);
            mdc.SelectObject(wxNullBitmap);
        }
        m_transient = saved;
        out = bmp;
        return true;
    }

private:
    template <typename C>
    static wxColour col(const C& c) { return wxColour(c.r, c.g, c.b, c.a); }

    // 窄窗口丢弃顺序（重要性逆序）：时长 → 格式 → 编码 → 文档宽 → 行距 → 字号 → 缩放。
    static const std::vector<std::string>& drop_order()
    {
        static const std::vector<std::string> v = {
            "open_time", "time", "format", "encoding", "doc_width", "line_height", "font_size",
            "zoom", "render_speed", "frame_rate" };
        return v;
    }
    // 永不丢弃的关键字段。
    static const std::vector<std::string>& keep_keys()
    {
        static const std::vector<std::string> v = { "page", "progress" };
        return v;
    }

    // 行二是否有可显示字段（决定单行/双行）。只有配置变化才会翻这个值。
    bool Row2Present() const { return !m_segs.empty(); }

    void ApplyHeight()
    {
        const bool want = Row2Present();
        if (want == m_hasRow2) return;
        m_hasRow2 = want;
        SetHeight(want ? kBarHeightTwoRows : kBarHeightSingleRow);
    }

    void SetHeight(int h)
    {
        SetMinSize(wxSize(-1, h));
        SetSize(wxSize(GetSize().x, h));
        if (wxWindow* parent = GetParent()) {
            parent->Layout();
            parent->Refresh(false);
        }
    }

    void OnPaint(wxPaintEvent&)
    {
        wxAutoBufferedPaintDC dc(this);
        Render(dc, GetClientSize());
    }

    void Render(wxDC& dc, const wxSize& sz)
    {
        const theme::ThemeTokens& tk = theme::current();

        dc.SetBackground(wxBrush(col(tk.status_bg)));
        dc.Clear();

        // 顶边发丝线 + 2px accent 进度段（两行共用一条进度线）。
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(col(tk.border)));
        dc.DrawRectangle(0, 0, sz.x, 1);
        const int fill = static_cast<int>(static_cast<float>(sz.x) * m_progress + 0.5f);
        if (fill > 0) {
            dc.SetBrush(wxBrush(col(tk.accent)));
            dc.DrawRectangle(0, 0, fill, 2);
        }

        dc.SetFont(GetFont());
        const int charH = dc.GetCharHeight();
        const int topPad = 4;
        const bool two = m_hasRow2;
        const int rowH = two ? std::max(2, (sz.y - topPad - 1) / 2) : (sz.y - topPad);
        // 行一固定在上半（单行时占满整条），行二固定在下半——两行互不参与对方排版。
        const int y1 = topPad + (rowH - charH) / 2;
        const int y2 = topPad + rowH + (rowH - charH) / 2;

        const auto measure = [&dc](const std::string& t) {
            return dc.GetTextExtent(wxString::FromUTF8(t.c_str())).x;
        };
        const int sepW = dc.GetTextExtent(wxT("  \u00b7  ")).x;
        const int avail = std::max(0, sz.x - kPadX * 2);

        const std::vector<status_fields::Seg> kept =
            status_fields::fit(m_segs, avail, measure, drop_order(), keep_keys(), sepW);

        // 行一：瞬时信息（只在有消息时画）。
        int infoX = -1, infoW = 0;
        if (!m_transient.empty()) {
            infoX = kPadX;
            infoW = measure(m_transient);
            dc.SetTextForeground(col(tk.text_secondary));
            dc.DrawText(wxString::FromUTF8(m_transient.c_str()), kPadX, y1);
        }

        // 行二：可选字段流水线（顺序绘制，逐项量 x）。
        int pipeX = -1, pipeW = 0, pipeEnd = kPadX;
        std::string row2Xs;
        if (two) {
            int x = kPadX;
            for (size_t i = 0; i < kept.size(); ++i) {
                dc.SetTextForeground(col(tk.text_secondary));
                const int wpx = measure(kept[i].text);
                if (pipeX < 0) pipeX = x;
                if (!row2Xs.empty()) row2Xs += ",";
                row2Xs += std::to_string(x);
                dc.DrawText(wxString::FromUTF8(kept[i].text.c_str()), x, y2);
                x += wpx;
                if (i + 1 < kept.size()) {
                    dc.SetTextForeground(col(tk.text_secondary));
                    dc.DrawText(wxT("  \u00b7  "), x, y2);
                    x += sepW;
                }
            }
            pipeEnd = x;
            if (pipeX >= 0) pipeW = pipeEnd - pipeX;
        }

        // 两栏矩形（取证）：行一文本包围盒 vs 行二绘制区间；isect 是相交像素面积。
        int isect = 0;
        if (infoX >= 0 && pipeX >= 0 && y1 == y2) {
            const int l = std::max(infoX, pipeX);
            const int r = std::min(infoX + infoW, pipeX + pipeW);
            if (r > l) isect = (r - l) * charH;
        }

        m_dropped = static_cast<int>(m_segs.size() - kept.size());
        m_lastDiag = "sz_x=" + std::to_string(sz.x) + " h=" + std::to_string(sz.y) +
                     " rows=" + (two ? "2" : "1") +
                     " segs=" + std::to_string(m_segs.size()) +
                     " kept=" + std::to_string(kept.size()) +
                     " dropped=" + std::to_string(m_dropped) +
                     " meta_w=" + std::to_string(pipeW) +
                     " avail=" + std::to_string(avail) +
                     " overflow=" + ((pipeEnd > sz.x - kPadX) ? "1" : "0") +
                     " chap_w=" + std::to_string(kept.empty() ? 0 : measure(kept[0].text)) +
                     " overlap=0" +
                     " row1_h=" + std::to_string(m_transient.empty() ? 0 : rowH) +
                     " row2_h=" + std::to_string(two ? rowH : 0) +
                     " info_x=" + std::to_string(infoX) +
                     " info_rect=" + std::to_string(infoX) + "," + std::to_string(y1) + "," +
                     std::to_string(infoW) + "," + std::to_string(charH) +
                     " pipe_rect=" + std::to_string(pipeX) + "," + std::to_string(y2) + "," +
                     std::to_string(pipeW) + "," + std::to_string(charH) +
                     " isect=" + std::to_string(isect) +
                     " row2_xs=" + row2Xs;
    }

public:
    // 钩子取证：上一帧布局。
    const std::string& LastDiag() const { return m_lastDiag; }
    // 钩子取证：上一帧被 fit() 丢掉的字段数（0 = 全部字段都画上了）。
    int DroppedCount() const { return m_dropped; }

private:
    static constexpr int kPadX = 12;
    static constexpr int kBarHeightTwoRows = 40;    // 2 x 18 + 上 4 下 1（Captain 上限 40）
    static constexpr int kBarHeightSingleRow = 24;  // 行二收起时的单行高

    std::string m_transient;   // 行一：瞬时信息
    std::vector<status_fields::Seg> m_segs;   // 行二：可选字段
    float m_progress = 0.0f;
    std::string m_full;
    std::string m_lastDiag;    // 上一帧布局诊断（钩子取证）
    int m_dropped = 0;         // 上一帧被丢弃的字段数
    bool m_hasRow2 = true;     // 行二当前是否存在（决定单行/双行高度）
};
