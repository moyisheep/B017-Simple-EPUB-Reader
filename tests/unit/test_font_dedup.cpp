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

    // ---- 5b) 百分号编码：《东周列国志》实测的失效形态（manifest 未编码 / CSS 编码）----
    // 正例：两条 href 只差 `%XX` 编码，必须判为同一字面（否则每容器登记两遍，字节翻倍）。
    check(same_font("OEBPS/Fonts/*|*:*|*|:_**:::|:***.ttf", 6544,
                    "../Fonts/%2A%7C%2A%3A%2A%7C%2A%7C%3A_%2A%2A%3A%3A%3A%7C%3A%2A%2A%2A.ttf", 6544),
          "百分号编码：manifest 未编码 + CSS 编码指向同一字面必须合并");
    check(key_of("../Fonts/%2A%2A_%7C%3A%2A%3A%3A%7C_%2A%2A%3A_%2A%2A%7C%7C%2A.ttf") ==
              key_of("OEBPS/Fonts/**_|:*::|_**:_**||*.ttf"),
          "key_of 对编码/未编码两条路径给出同一个键");
    // 反向：解码不得改变「不同名」判定。
    check(!same_font("../Fonts/%41.ttf", 100, "OEBPS/Fonts/B.ttf", 100),
          "编码解码后仍不同名：不得合并");
    // 反向（阴性对照）：把解码拿掉，两条路径的键必然不同 —— 这条锁住「解码这行真的在起作用」。
    {
        const std::string raw_a = "*|*:*|*|:_**:::|:***.ttf";
        const std::string raw_b = "%2A%7C%2A%3A%2A%7C%2A%7C%3A_%2A%2A%3A%3A%3A%7C%3A%2A%2A%2A.ttf";
        check(raw_a != raw_b && key_of(raw_a) != raw_b,
              "阴性对照：未解码的编码串与明文名不同（解码缺失时键必然失配）");
    }
    // 边界：非法转义与尾部孤 `%` 原样保留，不吞字符。
    check(fontdedup::percent_decode("a%zz.ttf") == "a%zz.ttf", "非法转义 %zz 原样保留");
    check(fontdedup::percent_decode("a%2") == "a%2", "尾部孤 %2 原样保留");
    check(fontdedup::percent_decode("%41.TTF") == "A.TTF", "合法转义 %41 → A");

    // ---- 6) 登记量不变量 check_bound（两臂实测数各喂一组，与 app 侧 trace 同源）----
    // 去重臂《东周列国志》实测：unique=11、containers=11、resets=9、add_calls=187。
    check(fontdedup::check_bound(11, 11, 9, 187),
          "去重臂实测数满足不变量（11 字面 × (11 容器 + 9 次清空) = 220 >= 187）");
    // 旧口径臂同一条等式：resets=617（每次 sync 都 clear）、add_calls=11211 → 必须判 false。
    // 这一条就是 GUARD：若它返回 true，说明判据根本测不到「全量重登记」回退。
    check(!fontdedup::check_bound(11, 11, 617, 11211),
          "旧口径臂（11211 次）必须违反不变量 —— 判据的阴性对照");
    // 边界：零值一律 false（没量到不算通过），取等号算通过。
    check(!fontdedup::check_bound(0, 11, 9, 187), "unique=0 不判通过（零样本不算验证）");
    check(!fontdedup::check_bound(11, 0, 0, 187), "containers=0 不判通过");
    check(!fontdedup::check_bound(11, 11, 9, 0), "add_calls=0 不判通过（没登记就不是通过）");
    check(fontdedup::check_bound(11, 11, 0, 121), "恰好等于上限（11 × 11 = 121）算通过");
    check(!fontdedup::check_bound(11, 11, 0, 122), "超出上限 1 次即判不通过");

    std::printf("TEST_FONT_DEDUP: %s (failures=%d)\n", g_fail == 0 ? "ALL PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
