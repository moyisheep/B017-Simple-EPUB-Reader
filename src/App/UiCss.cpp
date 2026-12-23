// UiCss.cpp —— 共享 UI 样式片段实现（见 UiCss.h）。
//
// 设计口径（静墨 Quiet Ink）：
//   · 层级靠字号/字重/留白/1px 细线，不靠色块；accent 只用于进度、选中、焦点。
//   · 主按钮为墨色实心（text_primary 底 + bg 字），次按钮透明底细描边。
//   · 8px 间距基调；圆角 8px（卡片）/ 6px（控件）；无渐变、无阴影。
//
// 样式外置（方案 1a）：运行时优先读 <exe>/ui/base.css 与 <exe>/ui/<page>.css，
// 改风格只需替换部署目录下的 CSS；base.css 缺失时回退下方内置副本。
#include "UiCss.h"

#include "../Core/Theme.h"
#include "../Platform/Platform.h"

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>

namespace ui_css {

namespace {

std::string rgb_hex(const ColorRGBA8& c)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", c.r, c.g, c.b);
    return buf;
}

std::string rgb_hex(const Color4F& c)
{
    auto ch = [](float v) {
        const float x = v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
        return static_cast<int>(x * 255.f + 0.5f);
    };
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", ch(c.r), ch(c.g), ch(c.b));
    return buf;
}

// 内置基础样式（assets/ui/base.css 的编译期副本；运行期以文件为准）。
const char* const kBuiltinBase = R"CSS(
body{margin:0;padding:0;background:var(--sr-bg);color:var(--sr-text);
font-family:"Segoe UI Variable Text","Segoe UI",-apple-system,
"PingFang SC","Hiragino Sans GB","Microsoft YaHei UI",
"Noto Sans CJK SC",sans-serif;font-size:14px;line-height:1.65;}
a{color:var(--sr-accent);text-decoration:none;}
a:hover{text-decoration:underline;}
.sr-page{max-width:720px;margin:0 auto;padding:32px 24px 48px;}
.sr-eyebrow{font-size:11px;font-weight:600;letter-spacing:1.2px;
color:var(--sr-text2);margin:0 0 8px;}
.sr-h1{font-size:20px;font-weight:600;letter-spacing:-0.2px;line-height:1.35;
margin:0 0 6px;color:var(--sr-text);}
.sr-h2{font-size:15px;font-weight:600;line-height:1.5;margin:0 0 8px;
color:var(--sr-text);}
.sr-display{font-size:28px;font-weight:700;letter-spacing:-0.4px;
line-height:1.2;color:var(--sr-text);}
.sr-sub{font-size:13px;color:var(--sr-text2);margin:0 0 28px;}
.sr-label{font-size:12px;color:var(--sr-text2);letter-spacing:0.2px;}
.sr-muted{color:var(--sr-text2);}
.sr-hairline{height:1px;background:var(--sr-border);margin:20px 0;border:0;}
.sr-section{font-size:12px;font-weight:600;letter-spacing:0.8px;
color:var(--sr-text2);margin:32px 0 4px;padding-bottom:8px;
border-bottom:1px solid var(--sr-border);}
.sr-card{background:var(--sr-card);border:1px solid var(--sr-border);
border-radius:8px;padding:20px;}
.sr-inset{background:var(--sr-inset);border-radius:6px;padding:12px 14px;}
.sr-row{display:block;padding:12px 0;border-bottom:1px solid var(--sr-border);
color:var(--sr-text);text-decoration:none;}
.sr-row:last-child{border-bottom:none;}
.sr-row:hover{background:var(--sr-hover);}
.sr-kv{padding:7px 0;}
.sr-kv .sr-k{display:inline-block;min-width:96px;color:var(--sr-text2);font-size:12px;}
.sr-kv .sr-v{color:var(--sr-text);font-size:14px;}
.sr-num{font-size:24px;font-weight:600;letter-spacing:-0.3px;color:var(--sr-text);}
.sr-btn{display:inline-block;padding:7px 16px;border:1px solid var(--sr-border);
border-radius:6px;color:var(--sr-text);background:transparent;
text-decoration:none;font-size:13px;font-weight:500;margin-right:8px;}
.sr-btn:hover{border-color:var(--sr-accent);color:var(--sr-accent);}
.sr-btn-primary{background:var(--sr-text);border-color:var(--sr-text);
color:var(--sr-bg);}
.sr-btn-primary:hover{background:var(--sr-accent);border-color:var(--sr-accent);
color:var(--sr-card);}
.sr-track{display:block;height:4px;background:var(--sr-track);border-radius:2px;}
.sr-bar{display:block;height:4px;background:var(--sr-accent);border-radius:2px;}
.sr-list{margin:0;padding:0;list-style:none;}
.sr-selected{background:var(--sr-accent-soft);}
.sr-chip{display:inline-block;padding:3px 10px;border:1px solid var(--sr-border);
border-radius:999px;font-size:12px;color:var(--sr-text2);margin:0 6px 6px 0;}
.sr-stats{width:100%;border-collapse:collapse;margin:0;}
.sr-stats td{width:25%;padding:0 20px;border-left:1px solid var(--sr-border);
vertical-align:top;}
.sr-stats td:first-child{border-left:none;padding-left:0;}
.sr-stats .sr-num{font-size:26px;font-weight:600;}
.sr-stats .sr-label{display:block;margin-top:4px;}
.sr-hint{margin:40px 0 0;font-size:12px;color:var(--sr-text2);}

/* ================= 控件状态矩阵（规范 §12.1）· 只追加，不改上方既有段落 =================
   五态：normal / hover / active / focus / disabled。
   三条硬规则：① 换色不换几何（任何态 border-width 恒 1px、padding 恒定）；
   ② 焦点环画在盒子外（outline，不占布局）；③ active 必须比 hover 更深一档。 */
.sr-btn:hover,.sr-btn-primary:hover{border-color:var(--sr-st-hover);
color:var(--sr-text);background:var(--sr-st-hover);}
.sr-btn-primary:hover{background:var(--sr-text);color:var(--sr-bg);}
.sr-btn:active,.sr-btn-primary:active{background:var(--sr-st-press);
border-color:var(--sr-text3);color:var(--sr-text);}
.sr-btn-primary:active{background:var(--sr-st-press);color:var(--sr-text);}
.sr-btn:disabled,.sr-btn-primary:disabled,.sr-btn[aria-disabled="true"],
.sr-btn-primary[aria-disabled="true"]{background:transparent;
border-color:var(--sr-rule);color:var(--sr-st-disabled);}
.sr-btn:focus,.sr-btn-primary:focus,.sr-row:focus,.sr-chip:focus{
outline:2px solid var(--sr-accent);outline-offset:2px;}
.sr-row:hover{background:var(--sr-st-hover);color:var(--sr-text);}
.sr-row:active{background:var(--sr-st-press);}
.sr-row[aria-disabled="true"]{color:var(--sr-st-disabled);background:transparent;}
.sr-chip:hover{border-color:var(--sr-text3);color:var(--sr-text);background:var(--sr-st-hover);}
.sr-chip:active{background:var(--sr-st-press);border-color:var(--sr-text3);}
)CSS";

std::string ui_dir_file(const std::string& file)
{
    const std::filesystem::path dir =
        std::filesystem::path(plat::fs_path_from_utf8(plat::exe_dir())) / "ui";
    const auto p = dir / file;
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool read_utf8_file(const std::string& path, std::string& out)
{
    // 按路径 + 修改时间 + 大小缓存：页面切换/重绘不再重复读盘；文件被替换
    //（改样式免重编译）时签名变化自动重读。
    const std::filesystem::path fp(plat::fs_path_from_utf8(path));
    std::error_code ec;
    const auto sz = std::filesystem::file_size(fp, ec);
    if (ec) return false;
    const auto mt = std::filesystem::last_write_time(fp, ec);
    if (ec) return false;
    const long long mtc = static_cast<long long>(mt.time_since_epoch().count());
    struct Entry { std::uintmax_t sz; long long mtc; std::string content; };
    static std::mutex mtx;
    static std::map<std::string, Entry> cache;
    {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = cache.find(path);
        if (it != cache.end() && it->second.sz == sz && it->second.mtc == mtc) {
            out = it->second.content;
            return !out.empty();
        }
    }
    std::ifstream in(fp, std::ios::binary);
    if (!in.is_open()) return false;
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
    {
        std::lock_guard<std::mutex> lk(mtx);
        Entry& e = cache[path];
        e.sz = sz;
        e.mtc = mtc;
        e.content = content;
    }
    out = std::move(content);
    return !out.empty();
}

} // namespace

ColorRGBA8 mix_rgb(const ColorRGBA8& a, const ColorRGBA8& b, float k)
{
    const float kk = k < 0.f ? 0.f : (k > 1.f ? 1.f : k);
    auto lerp = [kk](unsigned char x, unsigned char y) {
        const float v = static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * kk;
        return static_cast<unsigned char>(v + 0.5f);
    };
    // 注意 CharTypes 的构造顺序是 (a, r, g, b)，不是 RGBA。
    return ColorRGBA8{ a.a, lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b) };
}

std::string theme_vars(const theme::ThemeTokens& t)
{
    std::string css = ":root{";
    css += "--sr-bg:" + rgb_hex(t.window_bg) + ";";
    css += "--sr-card:" + rgb_hex(t.content_bg) + ";";
    css += "--sr-inset:" + rgb_hex(t.status_bg) + ";";
    css += "--sr-sunken:" + rgb_hex(t.surface_sunken) + ";";
    css += "--sr-hover:" + rgb_hex(t.hover_bg) + ";";
    css += "--sr-accent:" + rgb_hex(t.accent) + ";";
    css += "--sr-accent-soft:" + rgb_hex(t.accent_soft) + ";";
    css += "--sr-text:" + rgb_hex(t.text_primary) + ";";
    css += "--sr-text2:" + rgb_hex(t.text_secondary) + ";";
    css += "--sr-text3:" + rgb_hex(t.text_muted) + ";";
    // --sr-rule 是新名（规范 §4.3）；--sr-border 是**旧名**，base.css 与现有模板仍在用，
    // 第二批统一切到 --sr-rule 后删除这一行（在此之前两者必须同值）。
    css += "--sr-rule:" + rgb_hex(t.border) + ";";
    css += "--sr-border:" + rgb_hex(t.border) + ";";
    css += "--sr-rule-strong:" + rgb_hex(t.rule_strong) + ";";
    css += "--sr-track:" + rgb_hex(t.track_bg) + ";";
    css += "--sr-danger:" + rgb_hex(t.danger) + ";";
    css += "--sr-warning:" + rgb_hex(t.warning) + ";";
    css += "--sr-success:" + rgb_hex(t.success) + ";";
    // 静态字体链（规范 §2 第 5 条）：不随主题变化，但模板要用。
    css += "--sr-sans:\"Segoe UI Variable Text\",\"Segoe UI\",\"Microsoft YaHei UI\","
           "\"Microsoft YaHei\",\"PingFang SC\",\"Noto Sans CJK SC\",sans-serif;";
    css += "--sr-serif:\"Iowan Old Style\",Georgia,\"Songti SC\",SimSun,"
           "\"Noto Serif CJK SC\",serif;";
    css += "--sr-mono:\"Cascadia Mono\",Consolas,\"DejaVu Sans Mono\",monospace;";
    // 控件状态派生色（规范 §12.1）。只在此处生成，页面不得自造；
    // 追加在最后，既有变量与顺序一律不动。
    css += "--sr-st-hover:" + rgb_hex(t.hover_bg) + ";";
    css += "--sr-st-press:" + rgb_hex(mix_rgb(t.window_bg, t.text_primary, 0.06f)) + ";";
    css += "--sr-st-disabled:" + rgb_hex(mix_rgb(t.text_muted, t.window_bg, 0.55f)) + ";";
    // 错误页图标环（design-spec §8 给的是 Paper / Ink 两支具体色）——两支都等于
    // 「bg 与 ink 按 25% 混合」（与规范差 ≤2/255），所以 Sepia 用同一比例派生，
    // 不新增 token、也不在页面里写死颜色。
    css += "--sr-ring:" + rgb_hex(mix_rgb(t.window_bg, t.text_primary, 0.25f)) + ";";
    css += "}";
    return css;
}

std::string base()
{
    std::string loaded;
    if (read_utf8_file(ui_dir_file("base.css"), loaded)) return loaded;
    return kBuiltinBase;
}

} // namespace ui_css
