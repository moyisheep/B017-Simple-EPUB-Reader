// UiCss.cpp —— 共享 UI 样式片段实现（见 UiCss.h）。
#include "UiCss.h"

namespace ui_css {

std::string base()
{
    // 只使用 var(--sr-*)；任何颜色字面量都不允许出现在这里（test_ui_css 守护）。
    return
        "body{margin:0;padding:0;background:var(--sr-bg);color:var(--sr-text);"
        "font-family:sans-serif;font-size:14px;line-height:1.6;}"
        ".sr-page{max-width:640px;margin:0 auto;padding:28px 24px 40px;}"
        ".sr-h1{font-size:22px;font-weight:600;margin:0 0 4px;color:var(--sr-text);}"
        ".sr-sub{font-size:13px;color:var(--sr-text2);margin:0 0 24px;}"
        ".sr-label{font-size:12px;color:var(--sr-text2);}"
        ".sr-hairline{height:1px;background:var(--sr-border);margin:16px 0;}"
        ".sr-card{background:var(--sr-card);border:1px solid var(--sr-border);"
        "border-radius:6px;padding:16px;}"
        ".sr-inset{background:var(--sr-inset);border-radius:6px;padding:12px 16px;}"
        ".sr-row{padding:10px 0;border-bottom:1px solid var(--sr-border);}"
        ".sr-row:last-child{border-bottom:none;}"
        ".sr-row:hover{background:var(--sr-hover);}"
        ".sr-section{font-size:12px;color:var(--sr-text2);margin:24px 0 8px;"
        "padding-bottom:6px;border-bottom:1px solid var(--sr-border);}"
        ".sr-stats{width:100%;border-collapse:collapse;margin-top:28px;"
        "border-top:1px solid var(--sr-border);}"
        ".sr-stats td{width:25%;padding:16px 16px 0 0;vertical-align:top;"
        "border-left:1px solid var(--sr-border);}"
        ".sr-stats td:first-child{border-left:none;padding-left:0;}"
        ".sr-stats .sr-num{font-size:22px;line-height:30px;}"
        ".sr-stats .sr-label{margin-top:2px;}"
        ".sr-kv{padding:8px 0;}"
        ".sr-kv .sr-k{color:var(--sr-text2);font-size:12px;}"
        ".sr-kv .sr-v{color:var(--sr-text);font-size:14px;}"
        ".sr-num{font-size:24px;font-weight:600;color:var(--sr-text);}"
        ".sr-muted{color:var(--sr-text2);}"
        ".sr-btn{display:inline-block;padding:6px 14px;border:1px solid var(--sr-border);"
        "border-radius:6px;color:var(--sr-text);background:var(--sr-card);"
        "text-decoration:none;}"
        ".sr-btn-primary{background:var(--sr-accent);color:var(--sr-card);"
        "border:1px solid var(--sr-accent);}"
        ".sr-track{height:4px;background:var(--sr-track);border-radius:2px;}"
        ".sr-bar{height:4px;background:var(--sr-accent);border-radius:2px;}"
        ".sr-list{margin:0;padding:0;}"
        ".sr-selected{background:var(--sr-accent-soft);}";
}

} // namespace ui_css
