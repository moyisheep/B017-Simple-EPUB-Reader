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

        // 章节宽度（未截断，仅用于诊断与上界）。
        dc.SetFont(chapFont);
        const wxString chap = wxString::FromUTF8(m_chapter.c_str());
        const int chapW = chap.empty() ? 0 : dc.GetTextExtent(chap).x;

        // 右侧保底区：永不被丢弃的段（页码 / 进度）先量出宽度。章节名再长也不许吃它，
        // 否则 availMeta 被压成 0、fit() 仍按 keep_keys 保留页码，页码左起点夹回 kPadX
        // 后与章节名画在同一段横坐标上——「章名压页码」的重叠就是这个形状。
        dc.SetFont(segFont);
        int minMetaW = 0;
        int minMetaSegs = 0;
        for (const auto& seg : m_segs) {
            const auto& keys = keep_keys();
            if (std::find(keys.begin(), keys.end(), seg.key) == keys.end()) continue;
            minMetaW += measure(seg.text);
            ++minMetaSegs;
        }
        if (minMetaSegs > 1) minMetaW += sepW * (minMetaSegs - 1);

        // 章名上限按「当前实际启用的**全部字段**」反推（2026-12-22 修）：
        // 旧实现只扣 keep_keys()（page/progress）的宽度，于是章名被允许吃到 87% 窗宽，
        // 其余字段随后被 fit() 按 drop_order 静默丢弃——用户看到的就是「章名很长、
        // 右边孤零零一个页码、中间空一片」。现在：章名先按全部字段实测宽让位，
        // 只保留 kChapMin 的下限；两者之和仍超窗才是真放不下（那时才该丢字段）。
        int metaNeedW = 0;
        for (size_t i = 0; i < m_segs.size(); ++i) {
            metaNeedW += measure(m_segs[i].text);
            if (i + 1 < m_segs.size()) metaNeedW += sepW;
        }
        const int chapMaxW = std::max(kChapMin, sz.x - kPadX * 2 - metaNeedW - kGap);
        wxString chapShown = chap;
        dc.SetFont(chapFont);
        while (chapShown.length() > 1 &&
               dc.GetTextExtent(chapShown + wxT("…")).x > chapMaxW) {
            chapShown.RemoveLast();
        }
        if (chapShown != chap) chapShown += wxT("…");
        const int chapShownW = chapShown.empty() ? 0 : dc.GetTextExtent(chapShown).x;

        // 章节名截断完成后才决定元数据区：它只拿剩下的宽，永远不会与章名共用横坐标。
        dc.SetFont(segFont);
        const int availMeta = std::max(0, sz.x - kPadX * 2 - chapShownW - kGap);
        // 段间实际绘制的是 "  ·  " 分隔符，其宽度必须与 fit() 的度量口径一致：
        // 传 kGap 会让排布宽被低估，绘制的 metaW 超出可用区。
        const std::vector<status_fields::Seg> kept = status_fields::fit(
            m_segs, availMeta, measure, drop_order(), keep_keys(), sepW);

        // 自右向左定位总宽，再从左向右绘制（保持段序与圆点分隔）。
        int metaW = 0;
        for (size_t i = 0; i < kept.size(); ++i) {
            metaW += measure(kept[i].text);
            if (i + 1 < kept.size()) metaW += sepW;
        }
        const int metaRight = sz.x - kPadX;
        int x = std::max(kPadX + chapShownW + (chapShownW > 0 ? kGap : 0), metaRight - metaW);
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

        if (!chapShown.empty()) {
            dc.SetFont(chapFont);
            dc.SetTextForeground(col(tk.text_primary));
            dc.DrawText(chapShown, kPadX, textTop + (textH - dc.GetCharHeight()) / 2);
        }

        // 「改前算法」对照（同一帧实测宽度，仅换回旧公式）：旧代码用章名**全宽**算
        // availMeta，页码永不被丢弃，左起点被夹回 kPadX —— 这里把它算出来，作为
        // 缺陷②「改前确实重叠」的状态量证据，而不是只靠截图。
        // 只在 `SR_STATUS_DIAG=1` 时算：这是取证代码，不该每帧跑在产品路径上。
        const bool diag = status_diag_enabled();
        int oldAvailMeta = 0;
        int oldMetaLeft = 0;
        int oldChapW = 0;
        if (diag) {
            oldAvailMeta = sz.x - kPadX * 2 - chapW - kGap;
            oldMetaLeft = std::max(kPadX, sz.x - kPadX - metaW);
            wxString shownOld = chap;
            const int oldAvailChap = std::max(0, oldMetaLeft - kPadX - kGap);
            wxFont oldFont = GetFont();
            oldFont.MakeBold();
            dc.SetFont(oldFont);
            while (shownOld.length() > 1 &&
                   dc.GetTextExtent(shownOld + wxT("…")).x > oldAvailChap)
                shownOld.RemoveLast();
            if (shownOld != chap) shownOld += wxT("…");
            oldChapW = shownOld.empty() ? 0 : dc.GetTextExtent(shownOld).x;
            dc.SetFont(segFont);
        }

        // 诊断（缺陷②取证）：两区各自的横坐标区间与宽度；overlap 由区间直接判定。
        m_dropped = static_cast<int>(m_segs.size() - kept.size());
        m_lastDiag = "sz_x=" + std::to_string(sz.x) + " chap_w=" + std::to_string(chapW) +
                     " meta_need_w=" + std::to_string(metaNeedW) +
                     " dropped=" + std::to_string(m_dropped) +
                     " chap_shown_w=" + std::to_string(chapShownW) + " chap_x=" +
                     std::to_string(kPadX) + ".." + std::to_string(kPadX + chapShownW) +
                     " min_meta_w=" + std::to_string(minMetaW) + " meta_w=" +
                     std::to_string(metaW) + " meta_x=" + std::to_string(metaLeft) + ".." +
                     std::to_string(metaLeft + metaW) + " avail_meta=" +
                     std::to_string(availMeta) + " chap_max_w=" + std::to_string(chapMaxW) +
                     " overlap=" + (((chapShownW > 0) && (kPadX + chapShownW > metaLeft)) ? "1"
                                                                                            : "0");
        if (diag) {
            m_lastDiag += " old_avail_meta=" + std::to_string(oldAvailMeta) +
                          " old_meta_left=" + std::to_string(oldMetaLeft) +
                          " old_chap_w=" + std::to_string(oldChapW) + " old_overlap=" +
                          (((oldChapW > 0) && (kPadX + oldChapW > oldMetaLeft)) ? "1" : "0");
        }
    }

public:
    // 钩子取证：上一帧的两区布局（缺陷②）。
    const std::string& LastDiag() const { return m_lastDiag; }
    // 钩子取证：上一帧被 fit() 丢掉的字段数（0 = 全部字段都画上了）。
    // 判据要求「长章名时也不许静默丢字段」，所以这个数必须是 0 而不是「看起来没重叠」。
    int DroppedCount() const { return m_dropped; }

private:

    static constexpr int kPadX = 12;
    static constexpr int kGap = 20;
    // 章名最小可读宽（≈6 个汉字）：低于它就宁可丢字段，也不把章名压成一个省略号。
    static constexpr int kChapMin = 96;

    std::string m_chapter;
    std::vector<status_fields::Seg> m_segs;
    float m_progress = 0.0f;
    std::string m_full;
    std::string m_lastDiag;   // 上一帧布局诊断（钩子取证）
    int m_dropped = 0;         // 上一帧被丢弃的字段数
};
