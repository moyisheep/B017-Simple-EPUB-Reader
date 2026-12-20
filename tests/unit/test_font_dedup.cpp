// ============================================================
// test_font_dedup.cpp —— 包内字面「同一个字面」判定（fontdedup::same_font）
//
// 锁住的语义（每条都有一正一反）：
//   1. **同名同大小 = 同一个字面**（manifest 与 @font-face 指向同一文件时只登记一次）；
//   2. **同名不同大小 = 不同字面**（不同目录下同名但内容不同的字体，不能被误合并——
//      这是本轮最危险的一类：误合并会让一个字面顶替另一个，表现为整页字形错乱）；
//   3. 名字比较大小写不敏感、忽略目录前缀（EPUB 包里 manifest 给绝对路径、CSS 给相对 url）；
//   4. 空 href / 零大小一律不相等（防止「都没读到」被当成「同一个」）。
// 边界：大小写 + 反斜杠混合、只有目录不同、只有扩展名不同。
// ============================================================
#include "../App/FontDedup.h"

#include <cstdio>
#include <string>

static int g_fail = 0;

static void check(bool ok, const char* what)
{
    if (ok) std::printf("[PASS] %s\n", what);
    else { std::printf("[FAIL] %s\n", what); ++g_fail; }
}

int main()
{
    using fontdedup::key_of;
    using fontdedup::same_font;

    // ---- 1) 同名同大小：manifest 绝对路径 vs CSS 相对 url ----
    check(same_font("OEBPS/fonts/serif.ttf", 1000, "../fonts/serif.ttf", 1000),
          "同名同大小：manifest 绝对路径与 CSS 相对 url 视为同一字面");
    check(same_font("fonts/a.ttf", 42, "fonts\\A.TTF", 42),
          "同名同大小：大小写与斜杠方向都不影响判定");

    // ---- 2) 反向：同名不同大小 → 不同字面（不得误去重） ----
    check(!same_font("OEBPS/fonts/serif.ttf", 1000, "../fonts/serif.ttf", 1001),
          "同名不同大小：不是同一字面（同名不同文件不得合并）");
    check(!same_font("a/dup.ttf", 2048, "b/dup.ttf", 4096),
          "同名不同大小（不同目录两份 dup.ttf）：不得合并");

    // ---- 3) 反向：不同名同大小 → 不同字面 ----
    check(!same_font("fonts/serif.ttf", 1000, "fonts/sans.ttf", 1000),
          "不同名同大小：不是同一字面");
    check(!same_font("fonts/serif.ttf", 1000, "fonts/serif.otf", 1000),
          "只有扩展名不同：不是同一字面（字体格式不同 = 不同字面）");

    // ---- 4) 边界：空 href / 零大小 ----
    check(!same_font("", 1000, "", 1000), "空 href 不判定为同一字面");
    check(!same_font("fonts/a.ttf", 0, "fonts/a.ttf", 0), "零大小不判定为同一字面");
    check(key_of("OEBPS/fonts/Serif.TTF") == "serif.ttf", "key_of 去目录并小写");
    check(key_of("").empty(), "key_of 对空串返回空");

    // ---- 5) 反向：同文件不同 weight/字号仍算同一字面（那是 SdlFontRec 属性，不是面身份）----
    // 这条写清语义：去重键里**故意**不含 weight/size；同一字面在不同字号/weight 下复用
    // 是正确的（栅格化按字号分别缓存在字形缓存里，key 含 size_q）。
    check(same_font("fonts/serif.ttf", 1000, "fonts/serif.ttf", 1000),
          "同一字面被不同字号/weight 引用时仍只登记一次（weight/size 不进面身份）");

    std::printf("TEST_FONT_DEDUP: %s (failures=%d)\n", g_fail == 0 ? "ALL PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
