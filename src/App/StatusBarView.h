// StatusBarView.h —— 状态栏自绘行（静墨版）。
//
// 显示模式：顶边 1px 发丝线（border），已读进度以 2px accent 段叠加其上；
// 一行文本——左侧章节名（主文字、超长省略），右侧分段指标（次要文字，
// “ · ”圆点分隔；当前进度段用主文字）。高度 24，与标题行同紧凑。
// 颜色全部取自 theme::current()，主题切换后重绘即可。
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
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 24))
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(wxSize(-1, 24));
        Bind(wxEVT_PAINT, &StatusBarView::OnPaint, this);
    }

    // 内容：字段段（一条流水线，无左区）+ 全书进度（0..1）+ 完整字段（Ctrl+hover 兜底）。
    void SetContent(const std::string& /*chapter*/, std::vector<status_fields::Seg> segs,
                    float progress, const std::string& fullMeta)
    {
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

    // 瞬时消息（set_status_text）：整行替换字段流水线，下次 update_status_context 恢复。
    void SetChapterText(const std::string& text) { m_transient = text; Refresh(false); }

    // 钩子取证用：瞬时消息文本（左区已取消，正式内容不再有独立章名文本）。
    const std::string& ChapterText() const { return m_transient; }
    const std::string& FullMeta() const { return m_full; }
    bool HasMeta() const { return !m_segs.empty(); }

    // 当前实际渲染的指标文本（测试/诊断用）：段间以 " · " 连接。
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

    void OnPaint(wxPaintEvent&)
    {
        wxAutoBufferedPaintDC dc(this);
        const wxSize sz = GetClientSize();
        const theme::ThemeTokens& tk = theme::current();

        dc.SetBackground(wxBrush(col(tk.status_bg)));
        dc.Clear();

        // 顶边发丝线 + 2px accent 进度段。
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(col(tk.border)));
        dc.DrawRectangle(0, 0, sz.x, 1);
        const int fill = static_cast<int>(static_cast<float>(sz.x) * m_progress + 0.5f);
        if (fill > 0) {
            dc.SetBrush(wxBrush(col(tk.accent)));
            dc.DrawRectangle(0, 0, fill, 2);
        }

        const int textTop = 2;
        const int textH = sz.y - textTop;
        const int textY = textTop + (textH - dc.GetCharHeight()) / 2;

        // 一条流水线（2026-12-22）：没有常驻左区，所有字段来自可配置字段集，
        // 按字段表顺序从左往右排；放不下时按 drop_order 丢低优先级字段。
        // 瞬时消息（set_status_text）单独占整行，不与字段混排。
        if (!m_transient.empty()) {
            dc.SetTextForeground(col(tk.text_primary));
            dc.DrawText(wxString::FromUTF8(m_transient.c_str()), kPadX, textY);
            m_dropped = 0;
            m_lastDiag = "sz_x=" + std::to_string(sz.x) + " transient=1 dropped=0";
            return;
        }

        wxFont segFont = GetFont();
        dc.SetFont(segFont);
        const auto measure = [&dc](const std::string& t) {
            return dc.GetTextExtent(wxString::FromUTF8(t.c_str())).x;
        };
        const int sepW = dc.GetTextExtent(wxT("  \u00b7  ")).x;

        const int avail = std::max(0, sz.x - kPadX * 2);
        const std::vector<status_fields::Seg> kept = status_fields::fit(
            m_segs, avail, measure, drop_order(), keep_keys(), sepW);

        int x = kPadX;
        int drawn = 0;
        int firstX = -1, lastX = -1;
        for (size_t i = 0; i < kept.size(); ++i) {
            const bool primary = kept[i].key == "progress";
            dc.SetTextForeground(col(primary ? tk.text_primary : tk.text_secondary));
            const int wpx = measure(kept[i].text);
            if (firstX < 0) firstX = x;
            dc.DrawText(wxString::FromUTF8(kept[i].text.c_str()), x, textY);
            lastX = x + wpx;
            x += wpx;
            ++drawn;
            if (i + 1 < kept.size()) {
                dc.SetTextForeground(col(tk.text_secondary));
                dc.DrawText(wxT("  \u00b7  "), x, textY);
                x += sepW;
            }
        }

        m_dropped = static_cast<int>(m_segs.size() - kept.size());
        m_lastDiag = "sz_x=" + std::to_string(sz.x) + " segs=" + std::to_string(m_segs.size()) +
                     " kept=" + std::to_string(drawn) +
                     " dropped=" + std::to_string(m_dropped) +
                     " meta_w=" + std::to_string(x > kPadX ? x - kPadX : 0) +
                     " first_x=" + std::to_string(firstX) + " last_x=" + std::to_string(lastX) +
                     " avail=" + std::to_string(avail) +
                     " overflow=" + ((lastX > sz.x - kPadX) ? "1" : "0");
    }

public:
    // 钩子取证：上一帧的两区布局（缺陷②）。
    const std::string& LastDiag() const { return m_lastDiag; }
    // 钩子取证：上一帧被 fit() 丢掉的字段数（0 = 全部字段都画上了）。
    // 判据要求「长章名时也不许静默丢字段」，所以这个数必须是 0 而不是「看起来没重叠」。
    int DroppedCount() const { return m_dropped; }

private:

    // 只剩左内边距：常驻左区取消后没有「章名区」需要留白。
    static constexpr int kPadX = 12;

    std::string m_transient;
    std::vector<status_fields::Seg> m_segs;
    float m_progress = 0.0f;
    std::string m_full;
    std::string m_lastDiag;   // 上一帧布局诊断（钩子取证）
    int m_dropped = 0;         // 上一帧被丢弃的字段数
};
