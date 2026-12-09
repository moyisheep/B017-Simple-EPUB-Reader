// UiCss.cpp —— 共享 UI 样式片段实现（见 UiCss.h）。
//
// 设计口径（静墨 Quiet Ink）：
//   · 层级靠字号/字重/留白/1px 细线，不靠色块；accent 只用于进度、选中、焦点。
//   · 主按钮为墨色实心（text_primary 底 + bg 字），次按钮透明底细描边。
//   · 8px 间距基调；圆角 8px（卡片）/ 6px（控件）；无渐变、无阴影。
#include "UiCss.h"

namespace ui_css {

std::string base()
{
    // 只使用 var(--sr-*)；任何颜色字面量都不允许出现在这里（test_ui_css 守护）。
    return
        "body{margin:0;padding:0;background:var(--sr-bg);color:var(--sr-text);"
        "font-family:\"Segoe UI Variable Text\",\"Segoe UI\",-apple-system,"
        "\"PingFang SC\",\"Hiragino Sans GB\",\"Microsoft YaHei UI\","
        "\"Noto Sans CJK SC\",sans-serif;font-size:14px;line-height:1.65;}"
        "a{color:var(--sr-accent);text-decoration:none;}"
        "a:hover{text-decoration:underline;}"
        ".sr-page{max-width:720px;margin:0 auto;padding:32px 24px 48px;}"
        ".sr-eyebrow{font-size:11px;font-weight:600;letter-spacing:1.2px;"
        "color:var(--sr-text2);margin:0 0 8px;}"
        ".sr-h1{font-size:20px;font-weight:600;letter-spacing:-0.2px;line-height:1.35;"
        "margin:0 0 6px;color:var(--sr-text);}"
        ".sr-h2{font-size:15px;font-weight:600;line-height:1.5;margin:0 0 8px;"
        "color:var(--sr-text);}"
        ".sr-display{font-size:28px;font-weight:700;letter-spacing:-0.4px;"
        "line-height:1.2;color:var(--sr-text);}"
        ".sr-sub{font-size:13px;color:var(--sr-text2);margin:0 0 28px;}"
        ".sr-label{font-size:12px;color:var(--sr-text2);letter-spacing:0.2px;}"
        ".sr-muted{color:var(--sr-text2);}"
        ".sr-hairline{height:1px;background:var(--sr-border);margin:20px 0;border:0;}"
        ".sr-section{font-size:12px;font-weight:600;letter-spacing:0.8px;"
        "color:var(--sr-text2);margin:32px 0 4px;padding-bottom:8px;"
        "border-bottom:1px solid var(--sr-border);}"
        ".sr-card{background:var(--sr-card);border:1px solid var(--sr-border);"
        "border-radius:8px;padding:20px;}"
        ".sr-inset{background:var(--sr-inset);border-radius:6px;padding:12px 14px;}"
        ".sr-row{display:block;padding:12px 0;border-bottom:1px solid var(--sr-border);"
        "color:var(--sr-text);text-decoration:none;}"
        ".sr-row:last-child{border-bottom:none;}"
        ".sr-row:hover{background:var(--sr-hover);}"
        ".sr-kv{padding:7px 0;}"
        ".sr-kv .sr-k{display:inline-block;min-width:96px;color:var(--sr-text2);font-size:12px;}"
        ".sr-kv .sr-v{color:var(--sr-text);font-size:14px;}"
        ".sr-num{font-size:24px;font-weight:600;letter-spacing:-0.3px;color:var(--sr-text);}"
        ".sr-btn{display:inline-block;padding:7px 16px;border:1px solid var(--sr-border);"
        "border-radius:6px;color:var(--sr-text);background:transparent;"
        "text-decoration:none;font-size:13px;font-weight:500;margin-right:8px;}"
        ".sr-btn:hover{border-color:var(--sr-accent);color:var(--sr-accent);}"
        ".sr-btn-primary{background:var(--sr-text);border-color:var(--sr-text);"
        "color:var(--sr-bg);}"
        ".sr-btn-primary:hover{background:var(--sr-accent);border-color:var(--sr-accent);"
        "color:var(--sr-card);}"
        ".sr-track{display:block;height:4px;background:var(--sr-track);border-radius:2px;}"
        ".sr-bar{display:block;height:4px;background:var(--sr-accent);border-radius:2px;}"
        ".sr-list{margin:0;padding:0;list-style:none;}"
        ".sr-selected{background:var(--sr-accent-soft);}"
        ".sr-chip{display:inline-block;padding:3px 10px;border:1px solid var(--sr-border);"
        "border-radius:999px;font-size:12px;color:var(--sr-text2);margin:0 6px 6px 0;}"
        ".sr-stats{width:100%;border-collapse:collapse;margin:0;}"
        ".sr-stats td{width:25%;padding:0 20px;border-left:1px solid var(--sr-border);"
        "vertical-align:top;}"
        ".sr-stats td:first-child{border-left:none;padding-left:0;}"
        ".sr-stats .sr-num{font-size:26px;font-weight:600;}"
        ".sr-stats .sr-label{display:block;margin-top:4px;}"
        ".sr-hint{margin:40px 0 0;font-size:12px;color:var(--sr-text2);}";
}

} // namespace ui_css
