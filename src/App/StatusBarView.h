// StatusBarView.h —— 状态栏自绘行（静墨版，固定单行 24 DIP）。
//
// 布局（2026-12-22 用户拍板 C；2026-12-23 SIMP-75 按 spec §22 + SIMP-74 实测重排）：
//   · 总高恒 24 DIP 单行；瞬时消息一律走画布底部提示带（HostState::show_toast），
//     状态栏只放常驻参考字段。40 DIP 双行只保留为反臂（SR_TOAST_TO_STATUS=1）。
//   · 字段分三组：位置（section/page/progress）| 排版（其余）| 性能（fps/ms/open_time）。
//     组内 `  ·  ` 分隔，组间 **32 DIP** 间距；字号 12/16；字色 text_muted（≥4.5:1）。
//   · 数字等宽：会自动变化的值（页码/节/进度/帧率/渲染）进固定槽（StatusFields::numeric_slot），
//     值变长不改变本段宽度 ⇒ 右侧字段零位移。
//   · 左端 **24 DIP 告警槽常驻预留**（16 图标 + 8 间距）：本次会话有未读开书错误时画出
//     `!` 红点，点击把最近一条错误按「错误」档重新弹成提示带。文本永不进常驻区。
//
// 顶边 1px 发丝线（border），已读进度以 2px accent 段叠加其上；颜色全部取自
// theme::current()。
#pragma once

#include <wx/wx.h>
#include <wx/dcbuffer.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "../Core/Theme.h"
#include "StatusFields.h"

#include <cstdlib>
#include <cstring>

// 诊断开关（默认关）：`SR_STATUS_DIAG=1` 才计算「改前算法」对照（old_*）。
// 那段曾在**每帧绘制**里跑一遍 bold 字体 + 逐字符 GetTextExtent —— 属「诊断代码进了
// 产品路径」：不慢，但它让判据代码和被测量的绘制混在一起。默认关，取证时才开。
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
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, kBarHeight))
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(wxSize(-1, kBarHeight));
        Bind(wxEVT_PAINT, &StatusBarView::OnPaint, this);
        Bind(wxEVT_LEFT_UP, &StatusBarView::OnLeftUp, this);
    }

    // 内容：可选字段段 + 全书进度（0..1）+ 完整字段（右键菜单兜底）。瞬时信息走
    // SetChapterText()（老名字保留，语义是「行一的瞬时消息」，仅反臂用）。
    void SetContent(const std::string& /*chapter*/, std::vector<status_fields::Seg> segs,
                    float progress, const std::string& fullMeta)
    {
        // 2026-12-22 用户拍板 C：状态栏**固定单行**（恒 24 DIP），瞬时消息改由画布底部的
        // 提示带承载（见 HostState.cpp 的 show_toast）。所以这里不再有高度切换。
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
        Refresh(false);
    }

    // 告警槽（单写者的「状态指示」侧）：true = 本次会话有未读开书错误。
    void SetAlert(bool on)
    {
        if (m_alert == on) return;
        m_alert = on;
        Refresh(false);
    }
    bool AlertShown() const { return m_alert; }
    // 点击告警槽的处理器（由宿主装配：把最近一条错误按错误档重新弹一次）。
    void SetAlertClickHandler(std::function<void()> fn) { m_onAlertClick = std::move(fn); }

    // 反臂开关（只给取证）：SR_TOAST_TO_STATUS=1 恢复「瞬时消息占一行、总高 40」的旧行为。
    static bool legacy_status_toast()
    {
        static const bool on = [] {
            const char* env = std::getenv("SR_TOAST_TO_STATUS");
            return env && *env && std::strcmp(env, "0") != 0;
        }();
        return on;
    }

    // 行一的瞬时消息（set_status_text）：仅反臂下使用。
    void SetChapterText(const std::string& text)
    {
        if (m_transient == text) return;
        m_transient = text;
        if (legacy_status_toast()) {
            const int want = text.empty() ? kBarHeight : kBarHeightTwoRows;
            SetMinSize(wxSize(-1, want));
            SetSize(wxSize(GetSize().x, want));
            if (wxWindow* parent = GetParent()) { parent->Layout(); parent->Refresh(false); }
        }
        Refresh(false);
    }

    // 钩子取证：行一当前文本（无消息时为空）。
    const std::string& ChapterText() const { return m_transient; }
    const std::string& FullMeta() const { return m_full; }
    bool HasMeta() const { return !m_segs.empty(); }
    // 钩子取证：当前高度。
    int BarHeight() const { return GetSize().GetHeight(); }

    // 实际渲染的字段文本（测试/诊断用）：段间以 " · " 连接。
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

    // 窄窗口丢弃顺序（重要性逆序）：时长 → 格式 → 编码 → 文档宽 → 行距 → 字号 → 缩放 →
    // 明细(均·高·低) → 开书耗时 → 微形 → 渲染 → 帧率。
    // 性能两段最后才丢（用户点名的数据）；降级链为「完整 → 短值 → 微形 → 丢弃」。
    // 注意：open_time 排在哨兵之后，所以它总是先降级成短值、再考虑整段丢弃（C18）。
    static const std::vector<std::string>& drop_order()
    {
        static const std::vector<std::string> v = {
            "time", "format", "encoding", "doc_width", "line_height", "font_size",
            "zoom", status_fields::kShedDetail, "open_time", status_fields::kShedMicro,
            "render_speed", "frame_rate" };
        return v;
    }
    // 永不丢弃的关键字段。
    static const std::vector<std::string>& keep_keys()
    {
        static const std::vector<std::string> v = { "page", "progress" };
        return v;
    }

    // 状态栏字号：12 DIP（行高 16）。显式 token，不跟系统 UI 字体漂。
    wxFont UiFont()
    {
        if (!m_font.IsOk()) {
            wxFont f = GetFont();
            f.SetPixelSize(wxSize(0, kFontPx));
            m_font = f;
        }
        return m_font;
    }

    void OnLeftUp(wxMouseEvent& e)
    {
        const wxPoint p = e.GetPosition();
        // 命中区 24×24（WCAG 2.5.8）：视觉 16 DIP 不变，向左借 8 DIP 左内边距、
        // 向右吃 8 DIP 槽后间距；右缘 28 == 第一个字段的起点，与文字墨迹不相交。
        const int hx0 = kPadX - kGapAfterAlert, hx1 = hx0 + 24;
        if (m_alert && p.x >= hx0 && p.x < hx1 && p.y >= 0 && p.y < kBarHeight) {
            if (m_onAlertClick) m_onAlertClick();
            return;
        }
        e.Skip();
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

        // 顶边只有一条 1 px 发丝线（「一块区域 ≤1 种边界手段」）。
        // 原 2 px accent 进度段已删：进度由字段表达，两种边界叠在同一行读成两套编码。
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(col(tk.border)));
        dc.DrawRectangle(0, 0, sz.x, 1);

        dc.SetFont(UiFont());
        const int charH = dc.GetCharHeight();
        // 垂直居中（SIMP-74 实测旧实现文字偏下 1.5 DIP：24−17 的余量被整段压到上边距）。
        const int y = std::max(1, (sz.y - charH) / 2);

        const auto measure = [&dc](const std::string& t) {
            if (t.empty()) return 0;
            return dc.GetTextExtent(wxString::FromUTF8(t.c_str())).x;
        };
        // 等宽数字：本帧最宽数字的字宽作为所有数字的格宽。
        int digitW = 0;
        for (char c = '0'; c <= '9'; ++c) digitW = std::max(digitW, measure(std::string(1, c)));
        // 段内分隔：固定 8 + 点 + 8 ≈ 19 DIP（SIMP-74 实测口径）。
        // 不用「两空格+·+两空格」的整串宽度：本后端 GetTextExtent 给空格的宽度偏大
        // （实测 35 DIP），7 个间隙多吃 112 DIP，会把 1280 下的字段挤掉一个。
        const std::string dotText = "\u00b7";
        const int dotW = measure(dotText);
        const int sepW = 6 + dotW + 6;   // ≈19 DIP（实测点宽 7）

        // 数字按固定格宽计宽（含多字节的串退回整串实测）。
        const auto tab_w = [&](const std::string& s) {
            int w = 0;
            for (unsigned char c : s) {
                if (c >= 0x80) return measure(s);
                if (c >= '0' && c <= '9') w += digitW;
                else w += measure(std::string(1, static_cast<char>(c)));
            }
            return w;
        };
        // 段的数值尾部（value 是 text 后缀时进固定槽；否则整段自然排）。
        const auto value_suffix = [](const status_fields::Seg& s) {
            return status_fields::numeric_slot(s.key) && !s.value.empty() &&
                   s.text.size() >= s.value.size() &&
                   s.text.compare(s.text.size() - s.value.size(), s.value.size(), s.value) == 0;
        };
        // 槽宽 = max(模板宽, 当前值宽)：模板给「典型位数」稳住右侧，值真的更长时槽跟着长
        // （否则右对齐会把值画到标签上）。
        const auto slot_px = [&](const status_fields::Seg& s) {
            return std::max(status_fields::slot_width(status_fields::numeric_slot(s.key), digitW, measure),
                            tab_w(s.value));
        };
        const auto seg_w = [&](const status_fields::Seg& s) -> int {
            if (value_suffix(s)) {
                const std::string prefix = s.text.substr(0, s.text.size() - s.value.size());
                return measure(prefix) + slot_px(s);
            }
            return tab_w(s.text);
        };

        const int firstX = kPadX + kAlertSlotW;   // 告警槽常驻预留
        const int avail = std::max(0, sz.x - firstX - kPadX);
        const std::vector<status_fields::Seg> kept = status_fields::fit(
            m_segs, avail, seg_w, drop_order(), keep_keys(), sepW, kGroupGap);

        // 告警槽：常驻预留 24 DIP（16 图标 + 8 间距），热区 24×24。
        if (m_alert) {
            const int d = 12;
            const int cx = kPadX + (kAlertSlotW - d) / 2;
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.danger)));
            dc.DrawEllipse(cx, (sz.y - d) / 2, d, d);
            dc.SetTextForeground(col(tk.status_bg));
            const wxString bang = wxT("!");
            const wxSize bw = dc.GetTextExtent(bang);
            dc.DrawText(bang, cx + (d - bw.x) / 2, y);
        }

        // 字段流水线：组内 sepW，组间 32 DIP。
        int pipeX = -1, pipeW = 0, pipeEnd = firstX;
        std::string row2Xs;
        int overlapPx = 0;
        int firstSegX = -1, firstSegEnd = -1;
        {
            int x = firstX;
            int prevEnd = firstX;
            dc.SetTextForeground(col(tk.text_muted));
            for (size_t i = 0; i < kept.size(); ++i) {
                if (i) {
                    const int g = status_fields::gap_between(kept[i - 1], kept[i], sepW, kGroupGap);
                    if (g == sepW) {
                        dc.SetTextForeground(col(tk.text_muted));
                        dc.DrawText(wxString::FromUTF8(dotText.c_str()), x + 6, y);
                    }
                    x += g;
                }
                const int segStart = x;
                if (pipeX < 0) pipeX = x;
                if (!row2Xs.empty()) row2Xs += ",";
                row2Xs += std::to_string(x);
                dc.SetTextForeground(col(tk.text_muted));
                if (value_suffix(kept[i])) {
                    const status_fields::Seg& s = kept[i];
                    const std::string prefix = s.text.substr(0, s.text.size() - s.value.size());
                    const int prefixW = measure(prefix);
                    dc.DrawText(wxString::FromUTF8(prefix.c_str()), x, y);
                    const int slotW = slot_px(s);
                    int cx = x + prefixW + slotW - tab_w(s.value);   // 槽内右对齐
                    for (char c : s.value) {
                        dc.DrawText(wxString::FromUTF8(std::string(1, c).c_str()), cx, y);
                        cx += (c >= '0' && c <= '9') ? digitW : measure(std::string(1, c));
                    }
                    x += prefixW + slotW;
                } else {
                    dc.DrawText(wxString::FromUTF8(kept[i].text.c_str()), x, y);
                    x += tab_w(kept[i].text);
                }
                if (prevEnd > segStart) overlapPx = std::max(overlapPx, prevEnd - segStart);
                prevEnd = x;
                if (firstSegX < 0) { firstSegX = segStart; firstSegEnd = x; }
            }
            pipeEnd = x;
            if (pipeX >= 0) pipeW = pipeEnd - pipeX;
        }
        // 告警圆点与首段文字的真实相交量（只在有告警且首段存在时有意义）。
        int alertIsect = 0;
        if (m_alert && firstSegX >= 0) {
            const int d = 12;
            const int cx = kPadX + (kAlertSlotW - d) / 2;
            alertIsect = std::max(0, std::min(cx + d, firstSegEnd) - std::max(cx, firstSegX));
        }

        m_dropped = static_cast<int>(m_segs.size() - kept.size());
        const bool two = legacy_status_toast() && !m_transient.empty();
        m_lastDiag = "sz_x=" + std::to_string(sz.x) + " h=" + std::to_string(sz.y) +
                     " rows=" + (two ? "2" : "1") +
                     " font_px=" + std::to_string(kFontPx) +
                     " char_h=" + std::to_string(charH) +
                     " text_y=" + std::to_string(y) +
                     " segs=" + std::to_string(m_segs.size()) +
                     " kept=" + std::to_string(kept.size()) +
                     " dropped=" + std::to_string(m_dropped) +
                     " meta_w=" + std::to_string(pipeW) +
                     " avail=" + std::to_string(avail) +
                     " first_x=" + std::to_string(firstX) +
                     " alert=" + (m_alert ? "1" : "0") +
                     " alert_w=" + std::to_string(kAlertSlotW) +
                     " alert_hit=" + std::to_string(kPadX - kGapAfterAlert) + "," +
                     std::to_string(kPadX - kGapAfterAlert + 24) + "x" + std::to_string(kBarHeight) +
                     " group_gap=" + std::to_string(kGroupGap) +
                     " digit_w=" + std::to_string(digitW) +
                     " sep_w=" + std::to_string(sepW) +
                     " overflow=" + ((pipeEnd > sz.x - kPadX) ? "1" : "0") +
                     " chap_w=" + std::to_string(kept.empty() ? 0 : measure(kept[0].text)) +
                     " overlap=" + std::to_string(overlapPx) +
                     " row1_h=" + std::to_string(m_transient.empty() ? 0 : (two ? sz.y / 2 : sz.y)) +
                     " row2_h=" + std::to_string(two ? sz.y / 2 : 0) +
                     " info_x=-1 info_rect=-1,0,0,0" +
                     " pipe_rect=" + std::to_string(pipeX) + "," + std::to_string(y) + "," +
                     std::to_string(pipeW) + "," + std::to_string(charH) +
                     " isect=" + std::to_string(alertIsect) +
                     " row2_xs=" + row2Xs +
                     " keys=" + [&] {
                         std::string k;
                         for (const auto& s2 : kept) {
                             if (!k.empty()) k += ",";
                             k += s2.key + ":" + std::to_string(seg_w(s2));
                         }
                         return k;
                     }();
    }

public:
    // 钩子取证：上一帧布局。
    const std::string& LastDiag() const { return m_lastDiag; }
    // 钩子取证：上一帧被 fit() 丢掉的字段数（0 = 全部字段都画上了）。
    int DroppedCount() const { return m_dropped; }

private:
    static constexpr int kPadX = 12;
    // 固定单行高（拍板 C：总高恒 24 DIP；瞬时消息走画布底部提示带）。
    static constexpr int kBarHeight = 24;
    static constexpr int kBarHeightTwoRows = 40;   // 仅反臂（旧行为）用
    static constexpr int kFontPx = 12;             // 状态栏字号（行高 16）
    // 告警槽：固定 **16 DIP**（brief A2），不计入 fit() 宽度预算（avail 从槽右侧起算），
    // 字段带整体右移 16。热区 = 16 宽 × 24 高（行高）。
    static constexpr int kGapAfterAlert = 8;      // 视觉槽左借的余量（热区用）
    static constexpr int kAlertSlotW = 16;
    // 组间间距（位置 | 排版 | 性能），spec §22：组内 19 DIP，组间 32 DIP（比 1.67 ≥ 1.5）。
    static constexpr int kGroupGap = 32;

    wxFont m_font;
    std::string m_transient;   // 行一：瞬时信息（仅反臂）
    std::vector<status_fields::Seg> m_segs;   // 可选字段
    float m_progress = 0.0f;
    std::string m_full;
    std::string m_lastDiag;    // 上一帧布局诊断（钩子取证）
    int m_dropped = 0;         // 上一帧被丢弃的字段数
    bool m_alert = false;      // 告警槽是否有未读错误
    std::function<void()> m_onAlertClick;
};
