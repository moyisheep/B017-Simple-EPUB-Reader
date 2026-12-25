// UiFont.cpp —— 界面（UI）字体族：进程级设置值 + 平台默认 + 回退链（SIMP-123）。
//
// 与 plat::ui_scale 同一形态（Widgets/WindowScale.cpp）：值由设置页/启动时写入，
// 绘制层（widgets 文本、HTML UI 样式）在任何线程读取。写在 UI 线程，读侧只做一次拷贝。
#include "Platform.h"

#include <mutex>

namespace plat {

namespace {

std::mutex& ui_font_mutex()
{
    static std::mutex m;
    return m;
}

std::string& ui_font_storage()
{
    static std::string s;
    return s;
}

} // namespace

std::string ui_font_default()
{
#if defined(_WIN32)
    // 用户 2026-12-25：Windows 下默认微软雅黑 UI。
    return "Microsoft YaHei UI";
#else
    return std::string();
#endif
}

std::string ui_font_setting()
{
    std::lock_guard<std::mutex> lk(ui_font_mutex());
    return ui_font_storage();
}

void set_ui_font_setting(const std::string& family8)
{
    std::lock_guard<std::mutex> lk(ui_font_mutex());
    ui_font_storage() = family8;
}

std::vector<std::string> ui_font_candidates()
{
    std::vector<std::string> out;
    const std::string sel = ui_font_setting();
    const std::string def = ui_font_default();
    const auto add = [&out](const std::string& fam) {
        if (fam.empty()) return;
        for (const std::string& e : out)
            if (e == fam) return;
        out.push_back(fam);
    };
    add(sel);
    add(def);
#if defined(_WIN32)
    // 默认族缺席（精简版/非中文 Windows）时的回退链：雅黑本体（同一 msyh 字族的旧名）
    // → 系统西文 UI 字体 → 开源 CJK 无衬线。
    add("Microsoft YaHei");
    add("Segoe UI");
    add("Noto Sans CJK SC");
#endif
    return out;
}

} // namespace plat
