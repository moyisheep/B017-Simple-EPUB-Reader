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
#include "ChromeFade.h"
#include "StatusFields.h"

class StatusBarView : public wxPanel {
public:
    explicit StatusBarView(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 24))
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(wxSize(-1, 24));
        Bind(wxEVT_PAINT, &StatusBarView::OnPaint, this);
    }

    // 内容：章节名 + 字段段 + 全书进度（0..1）+ 完整字段（Ctrl+hover 兜底）。
    void SetContent(const std::string& chapter, std::vector<status_fields::Seg> segs,
                    float progress, const std::string& fullMeta)
    {
        // 内容未变不触发重绘（帧率定时器 4Hz 刷新在高 DPI 下会放大成整窗重绘成本）。
        if (chapter == m_chapter && progress == m_progress && fullMeta == m_full &&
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
    static wxColour col(const C& c) { return chrome::fade(c); }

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

        // 顶边发丝线 + 2px accent 进度段（进度不再用独立粗线，视觉更安静）。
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
        wxFont segFont = GetFont();
        wxFont chapFont = GetFont();
        chapFont.MakeBold();

        // 右侧可用宽先量：每段宽 + “ · ”分隔宽。
        dc.SetFont(segFont);
        const auto measure = [&dc](const std::string& t) {
            return dc.GetTextExtent(wxString::FromUTF8(t.c_str())).x;
        };
        const int sepW = dc.GetTextExtent(wxT("  ·  ")).x;

        // 章节宽度（决定右侧可用宽）。
        dc.SetFont(chapFont);
        const wxString chap = wxString::FromUTF8(m_chapter.c_str());
        const int chapW = chap.empty() ? 0 : dc.GetTextExtent(chap).x;

        dc.SetFont(segFont);
        const int availMeta = sz.x - kPadX * 2 - chapW - kGap;
        // 段间实际绘制的是 "  ·  " 分隔符，其宽度必须与 fit() 的度量口径一致：
        // 传 kGap 会让排布宽被低估，绘制的 metaW 超出可用区后左侧起点被夹回 kPadX，
        // 结果右侧字段溢出窗口、左侧章节名被挤成一个字并与页码重叠。
        const std::vector<status_fields::Seg> kept = status_fields::fit(
            m_segs, std::max(0, availMeta), measure,
            drop_order(), keep_keys(), sepW);

        // 自右向左定位总宽，再从左向右绘制（保持段序与圆点分隔）。
        int metaW = 0;
        for (size_t i = 0; i < kept.size(); ++i) {
            metaW += measure(kept[i].text);
            if (i + 1 < kept.size()) metaW += sepW;
        }
        int x = std::max(kPadX, sz.x - kPadX - metaW);
        const int metaLeft = x;
        for (size_t i = 0; i < kept.size(); ++i) {
            const bool primary = kept[i].key == "progress";
            dc.SetTextForeground(col(primary ? tk.text_primary : tk.text_secondary));
            dc.DrawText(wxString::FromUTF8(kept[i].text.c_str()),
                        x, textTop + (textH - dc.GetCharHeight()) / 2);
            x += measure(kept[i].text);
            if (i + 1 < kept.size()) {
                dc.SetTextForeground(col(tk.text_secondary));
                dc.DrawText(wxT("  ·  "), x, textTop + (textH - dc.GetCharHeight()) / 2);
                x += sepW;
            }
        }

        // 左侧章节：可用宽不足时尾部省略。
        if (!chap.empty()) {
            const int availChap = metaLeft - kPadX - kGap;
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

    static constexpr int kPadX = 12;
    static constexpr int kGap = 20;

    std::string m_chapter;
    std::vector<status_fields::Seg> m_segs;
    float m_progress = 0.0f;
    std::string m_full;
};
