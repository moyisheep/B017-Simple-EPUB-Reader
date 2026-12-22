// 语言包字形守护：状态栏/界面渲染出来的每个码点，必须在 UI 字体 cmap 里有字形。
//
// 背景（2026-12-22 用户实测）：状态栏显示「全书：□0.0%」——`0.0%` 前多了一个方框。
// 根因是 `assets/lang/zh-CN.lang` 里 `status.progress_whole` 那行写成 `\r\r\n`，
// 解析后值尾带一个 **U+000D（CR）**；CR 没有任何字体有字形，渲染成 tofu 方框。
//
// 本测试做两件事：
//   1) **控制字符一律失败**：值里出现 U+0000..U+001F / U+007F 直接判红（CR 就在这里）；
//   2) **cmap 缺字形失败**：对 Windows 上 UI 实际会用到的字体（雅黑 / Segoe UI）取 cmap，
//      任何一个码点在所有候选字体里都找不到字形即判红。字体缺失时该项跳过（打印 SKIP），
//      但第 1 项永远执行。
//
// 运行：ctest -R lang_glyphs；也可直接跑 exe，参数 1 = 语言包目录（默认 assets/lang）。
#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_checked = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

// 与 src/Core/Lang.cpp 的解析口径**完全一致**：value 原样保留，**只剥行尾的 CR（全部）**。
// （Loader 2026-12-22 起剥全部尾部 CR；这里同步，才只对「真正会被渲染的脏字符」报警。）
std::string strip_line_end(std::string s)
{
    while (!s.empty() && s.back() == '\n') s.pop_back();
    while (!s.empty() && s.back() == '\r') s.pop_back();
    return s;
}

// UTF-8 → 码点（非法序列按 U+FFFD 记，交由缺字形判定兜住）。
std::vector<unsigned> codepoints(const std::string& s)
{
    std::vector<unsigned> out;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        unsigned cp = 0xFFFD;
        size_t len = 1;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; len = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07u; len = 4; }
        if (i + len > s.size()) { out.push_back(0xFFFD); break; }
        for (size_t k = 1; k < len; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) { cp = 0xFFFD; break; }
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        out.push_back(cp);
        i += len;
    }
    return out;
}

struct Face {
    FT_Face face = nullptr;
    bool Has(unsigned cp) const { return FT_Get_Char_Index(face, cp) != 0; }
};

std::vector<std::string> ui_font_paths()
{
    return { "C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/msyhbd.ttc",
             "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/seguisym.ttf" };
}

}  // namespace

int main(int argc, char** argv)
{
    std::string lang_dir = (argc > 1 && argv[1] && *argv[1]) ? argv[1] : "assets/lang";

    FT_Library lib = nullptr;
    std::vector<Face> faces;
    if (FT_Init_FreeType(&lib) == 0) {
        for (const auto& path : ui_font_paths()) {
            if (!std::filesystem::exists(path)) continue;
            Face f;
            if (FT_New_Face(lib, path.c_str(), 0, &f.face) == 0) faces.push_back(f);
        }
    }
    if (faces.empty()) std::printf("SKIP cmap check: no UI font found on this machine\n");

    int files = 0, entries = 0;
    for (const std::string name : { std::string("zh-CN.lang"), std::string("en-US.lang") }) {
        const std::string path = lang_dir + "/" + name;
        // 必须二进制读：Lang.cpp 用 ios::binary 整文件读入后按 LF 切行，文本模式会把
        // CRCRLF 先翻译掉，测试就永远看不到那个多余 CR（M1：验证手段失效）。
        std::ifstream f(path, std::ios::binary);
        if (!f) { std::printf("SKIP %s (not found)\n", path.c_str()); continue; }
        ++files;
        std::string line;
        int lineNo = 0;
        while (std::getline(f, line)) {
            ++lineNo;
            const auto bar = line.find('|');
            if (bar == std::string::npos) continue;
            const std::string key = line.substr(0, bar);
            const std::string value = strip_line_end(line.substr(bar + 1));
            if (value.empty()) continue;
            ++entries;
            for (unsigned cp : codepoints(value)) {
                ++g_checked;
                // 1) 控制字符一律不许出现在 UI 文案里（CR 就是当日那个 tofu）。
                //    唯一例外：菜单键的 `&F	Ctrl+O` 加速键分隔符用 TAB，且 tr_label()
                //    在绘制前会把 TAB 之后截掉，所以 menu.* 的 U+0009 允许。
                const bool tabInMenuKey = (cp == 0x09) && key.rfind("menu.", 0) == 0;
                if ((cp < 0x20 || cp == 0x7F) && !tabInMenuKey) {
                    std::printf("FAIL %s:%d key=%s: control char U+%04X in value\n",
                                name.c_str(), lineNo, key.c_str(), static_cast<unsigned>(cp));
                    ++g_fail;
                    continue;
                }
                // 2) cmap 里必须有字形（任一 UI 字体有即可，模拟字体回退栈）。
                if (tabInMenuKey) continue;   // TAB 是加速键分隔符，绘制前已被截掉
                if (faces.empty()) continue;
                bool ok = false;
                for (const Face& fa : faces) {
                    if (fa.Has(cp)) { ok = true; break; }
                }
                if (!ok) {
                    std::printf("FAIL %s:%d key=%s: no glyph for U+%04X\n", name.c_str(),
                                lineNo, key.c_str(), static_cast<unsigned>(cp));
                    ++g_fail;
                }
            }
        }
    }

    for (Face& f : faces)
        if (f.face) FT_Done_Face(f.face);
    if (lib) FT_Done_FreeType(lib);

    CHECK(files == 2);          // 两个语言包都真的被读到（防「文件没找到→0 检查」假绿）
    CHECK(entries > 500);       // 且真扫了足够多的条目
    CHECK(g_checked > 10000);   // 码点数也是非零样本
    std::printf("lang_glyphs: files=%d entries=%d codepoints=%d fonts=%zu fail=%d\n", files,
                entries, g_checked, faces.size(), g_fail);
    return g_fail == 0 ? 0 : 1;
}
