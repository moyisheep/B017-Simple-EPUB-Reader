// ============================================================
// FontDedup.height —— 包内字面的「同一个字面」判定（纯函数，无 I/O）
//
// 为什么要单独一份：`sync_private_fonts()` 在开书窗口里会被调用上百次（CSS 每命中一处
// @font-face 一次），而 manifest 与 @font-face 会指向**同一个文件**——一个用包内绝对
// 路径、一个用 CSS 里的相对 url。只按 href 去重会把同一批字面重复登记一遍，实测
// `add_private_font_memory` 被调用 4505 次 / 累计约 1.65 s，其中真正首次解析只有 21 次。
//
// 判定口径（两条都要成立才算同一个）：
//   1. **文件名（大小写不敏感）**相同 —— 忽略目录前缀，因为 manifest 与 CSS 给的路径
//      前缀本来就不同（"OEBPS/fonts/a.ttf" vs "../fonts/a.ttf"）；
//   2. **字节数**相同 —— 同名不同文件（不同书、不同子目录）不会被误合并。
//
// 刻意**不**把字号/weight/faux 放进这个键：那些是 SdlFontRec 的属性，同一个字面在不同
// 字号/weight 下复用是**正确**的（栅格化按字号分别缓存，见 SdlFont 的字形缓存 key）。
// 反过来，把 size/weight 放进键会让同一字面被登记 N 次——那正是要消掉的开销。
// 纯函数 + 无状态，便于单测覆盖「同名不同大小不得合并」这条反向用例。
// ============================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace fontdedup {

// URL 百分号解码：`%2A` → `*`。非法转义原样保留（不吞字符，便于排障）。
inline std::string percent_decode(const std::string& s)
{
    auto hexv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hexv(s[i + 1]);
            const int lo = hexv(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

// 文件名词干（去掉目录、URL 解码、统一小写）。空 href 返回空串。
// 解码这一步是必需的：manifest 给包内绝对路径 `OEBPS/Fonts/a.ttf`，CSS 的 @font-face
// 给相对 url `../Fonts/%2A%7C…ttf`；中文/符号文件名在 CSS 里必然被百分号编码，不解码
// 两个键就永远不同——去重失效，同一字面每容器登记两遍（实测 5.6 MB 字面常驻 11.3 MB）。
inline std::string key_of(const std::string& href)
{
    const std::size_t cut = href.find_last_of("/\\");
    std::string name = percent_decode((cut == std::string::npos) ? href : href.substr(cut + 1));
    for (char& c : name) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return name;
}

// 两个来源是否指同一个字面：名字键相同 **且** 字节数相同。
inline bool same_font(const std::string& href_a, std::size_t size_a,
                      const std::string& href_b, std::size_t size_b)
{
    if (size_a == 0 || size_a != size_b) return false;
    const std::string ka = key_of(href_a);
    return !ka.empty() && ka == key_of(href_b);
}

// ----------------------------------------------------------------------------
// 登记量验收不变量（纯函数，进 ctest）
//
// 每个 PortableContainer 有自己的后端私有字面表，族名解析在容器内做，所以一个字面
// **每个容器需要登记一次**；后端表被 clear 过一次，那个容器还要重登记一轮。于是正确的
// 上限是：
//
//     累计 add_private_font_memory 调用  <=  唯一字面数 × (容器数 + 后端表清空次数)
//
// 这条不等式是「每容器每字面只登记一次」的可执行形式：一旦有人把「每次 sync 全量重登记」
// 加回来，左项会立刻按 sync 次数（几百倍）超界。实测《东周列国志》去重臂 (11,11,9) → 187
// 次（占上限 0.85），旧口径臂同一条等式下 (11,11,617) → 11211 次，判据当场红。
//
// 参数为 0 一律判 false（没量到就不是「通过」——零样本假绿）。
inline bool check_bound(int unique_faces, int containers, int resets, int add_calls)
{
    if (unique_faces <= 0 || containers <= 0 || add_calls <= 0) return false;
    if (resets < 0) return false;
    const long long bound = static_cast<long long>(unique_faces) * (containers + resets);
    return static_cast<long long>(add_calls) <= bound;
}

} // namespace fontdedup
