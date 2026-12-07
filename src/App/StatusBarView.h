// StatusBarView.h —— 状态栏 v3 自绘行（UI 重设计批 5）。
//
// 显示模式：顶边 2px 进度线（轨 track_bg / 已读 accent）+ 一行文本——
// 左侧章节名（加粗、text_primary、超长省略），右侧分段指标（text_secondary，
// 当前进度段用 text_primary，段间 1px border 竖线）。不再使用原生控件与
// 强调色竖分隔条；颜色全部取自 theme::current()，主题切换后重绘即可。
#pragma once

#include <wx/wx.h>
#include <wx/dcbuffer.h>

#include <algorithm>
#include <string>
#include <vector>

#include "../Core/Theme.h"
#include "StatusFields.h"

class StatusBarView : public wxPanel {
public:
    explicit StatusBarView(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 26))
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(wxSize(-1, 26));
        Bind(wxEVT_PAINT, &StatusBarView::OnPaint, this);
    }

    // 内容：章节名 + 字段段 + 全书进度（0..1）+ 完整字段（Ctrl+hover 兜底）。
    void SetContent(const std::string& chapter, std::vector<status_fields::Seg> segs,
                    float progress, const std::string& fullMeta)
    {
        m_chapter = chapter;
        m_segs = std::move(segs);
        m_progress = std::clamp(progress, 0.0f, 1.0f);
        m_full = fullMeta;
        Refresh(false);
    }

    // 瞬时消息（set_status_text）：直接替换左侧文本，下次 update_status_context 覆盖。
    void SetChapterText(const std::string& text) { m_chapter = text; Refresh(false); }

    const std::string& ChapterText() const { return m_chapter; }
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
            "time", "format", "encoding", "doc_width", "line_height", "font_size", "zoom" };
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

        // 顶边进度线：轨 + 已读。
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(col(tk.track_bg)));
        dc.DrawRectangle(0, 0, sz.x, kLineH);
        const int fill = static_cast<int>(static_cast<float>(sz.x) * m_progress + 0.5f);
        if (fill > 0) {
            dc.SetBrush(wxBrush(col(tk.accent)));
            dc.DrawRectangle(0, 0, fill, kLineH);
        }

        const int textTop = kLineH;
        const int textH = sz.y - kLineH;
        wxFont segFont = GetFont();
        wxFont chapFont = GetFont();
        chapFont.MakeBold();

        // 章节宽度（决定右侧可用宽）。
        dc.SetFont(chapFont);
        const wxString chap = wxString::FromUTF8(m_chapter.c_str());
        const int chapW = chap.empty() ? 0 : dc.GetTextExtent(chap).x;

        // 右侧字段：按重要性逆序丢弃，直到放得下。
        dc.SetFont(segFont);
        const auto measure = [&dc](const std::string& t) {
            return dc.GetTextExtent(wxString::FromUTF8(t.c_str())).x;
        };
        const int availMeta = sz.x - kPadX * 2 - chapW - kGap;
        const std::vector<status_fields::Seg> kept = status_fields::fit(
            m_segs, std::max(0, availMeta), measure, drop_order(), keep_keys(), kGap);

        // 自右向左排布，段间画 1px 竖线。
        int x = sz.x - kPadX;
        for (size_t i = kept.size(); i-- > 0;) {
            const wxString t = wxString::FromUTF8(kept[i].text.c_str());
            const int w = dc.GetTextExtent(t).x;
            x -= w;
            const bool primary = kept[i].key == "progress";
            dc.SetTextForeground(col(primary ? tk.text_primary : tk.text_secondary));
            dc.DrawText(t, x, textTop + (textH - dc.GetCharHeight()) / 2);
            if (i > 0) {
                const int lineX = x - kGap / 2;
                dc.SetPen(wxPen(col(tk.border), 1));
                dc.DrawLine(lineX, textTop + 3, lineX, sz.y - 3);
                x -= kGap;
            }
        }

        // 左侧章节：可用宽不足时尾部省略。
        if (!chap.empty()) {
            const int availChap = sz.x - kPadX * 2 - (sz.x - x) - kGap;
            dc.SetFont(chapFont);
            wxString shown = chap;
            while (shown.length() > 1 &&
                   dc.GetTextExtent(shown + wxT("…")).x > std::max(0, availChap)) {
                shown.RemoveLast();
            }
            if (shown != chap) shown += wxT("…");
            dc.SetTextForeground(col(tk.text_primary));
            dc.DrawText(shown, kPadX, textTop + (textH - dc.GetCharHeight()) / 2);
        }
    }

    static constexpr int kLineH = 2;
    static constexpr int kPadX = 12;
    static constexpr int kGap = 18;

    std::string m_chapter;
    std::vector<status_fields::Seg> m_segs;
    float m_progress = 0.0f;
    std::string m_full;
};
