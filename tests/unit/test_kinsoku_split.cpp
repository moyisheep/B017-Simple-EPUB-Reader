// 中文避头尾断行切分回归（TextBreak::split_text_kinsoku）
//
//  1) 对照：litehtml 默认 document_container::split_text 的行为（复制自
//     third_party/litehtml/src/document_container.cpp，仅用于证明「旧行为确实会
//     把收尾标点切到行首候选位」——本文件不参与生产路径）。
//  2) 断言新切分出来的词元之间可断点合法：收尾标点不落在词元首、开首标点不落在词元尾、
//     连续标点不被拆开、数字与英文单词整体不拆。
#include "../Render/TextBreak.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

// 与 third_party/litehtml/src/document_container.cpp 的默认实现逐行一致（仅对照用）。
void default_split_text(const char* text, std::vector<std::string>& words,
                        std::vector<std::string>& spaces)
{
    std::string cur;
    const std::size_t n = std::strlen(text);
    std::size_t i = 0;
    while (i < n) {
        std::uint32_t cp = 0;
        const std::size_t adv = render::utf8_next_cp(text, n, i, &cp);
        i += adv;
        char buf[5] = {0};
        std::memcpy(buf, text + i - adv, adv);
        if (cp <= ' ' && (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f')) {
            if (!cur.empty()) { words.push_back(cur); cur.clear(); }
            spaces.emplace_back(buf, adv);
        } else if (cp >= 0x4E00 && cp <= 0x9FCC) {
            if (!cur.empty()) { words.push_back(cur); cur.clear(); }
            words.emplace_back(buf, adv);
        } else {
            cur.append(buf, adv);
        }
    }
    if (!cur.empty()) words.push_back(cur);
}

struct Split {
    std::vector<std::string> words;
    std::vector<std::string> spaces;
};

Split run_kinsoku(const std::string& text, std::string* ordered = nullptr)
{
    Split out;
    render::split_text_kinsoku(
        text.c_str(),
        [&](const char* w) {
            out.words.emplace_back(w);
            if (ordered) ordered->append(w);
        },
        [&](const char* s) {
            out.spaces.emplace_back(s);
            if (ordered) ordered->append(s);
        });
    return out;
}

std::uint32_t first_cp(const std::string& s)
{
    std::uint32_t cp = 0;
    if (!s.empty()) render::utf8_next_cp(s.c_str(), s.size(), 0, &cp);
    return cp;
}

std::uint32_t last_cp(const std::string& s)
{
    std::uint32_t cp = 0, last = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t adv = render::utf8_next_cp(s.c_str(), s.size(), i, &cp);
        last = cp;
        i += adv;
    }
    return last;
}

void dump(const char* tag, const std::vector<std::string>& v)
{
    std::printf("  %s:", tag);
    for (const auto& w : v) std::printf(" [%s]", w.c_str());
    std::printf("\n");
}

int index_of(const std::vector<std::string>& v, const std::string& needle)
{
    for (std::size_t i = 0; i < v.size(); ++i)
        if (v[i] == needle) return static_cast<int>(i);
    return -1;
}

} // namespace

int main()
{
    struct Sample {
        const char* text;
        const char* why;
    };
    const Sample samples[] = {
        {"你好，世界。", "收尾标点（，。）在 CJK 字之后"},
        {"他说：「中文排版」很重要。", "开首标点「与收尾标点」"},
        {"等等……我想想！？", "连续标点（……！？）"},
        {"共1000字，用了10000次。", "数字串整体不拆"},
        {"Hello, world! Read it.", "西文单词 + 收尾标点"},
        {"混合 English 与中文，混排。", "中英混排"},
        {"（括号内的引用）完毕。", "开首/收尾括号"},
    };

    for (const Sample& s : samples) {
        const Split k = run_kinsoku(s.text);
        std::vector<std::string> defWords, defSpaces;
        default_split_text(s.text, defWords, defSpaces);

        std::printf("样例「%s」（%s）\n", s.text, s.why);
        dump("旧(litehtml 默认)", defWords);
        dump("新(避头尾)      ", k.words);

        // 旧行为确实存在违规：至少有一个词元以收尾标点开头（证明探针不是空测）
        bool old_violates = false;
        for (std::size_t i = 1; i < defWords.size(); ++i)
            if (render::is_closing_punct(first_cp(defWords[i]))) { old_violates = true; break; }
        if (old_violates) std::printf("  → 旧行为：存在「行首收尾标点」的候选断点（违规）\n");

        // 新行为：收尾标点不落词元首（第一个词元除外，句首标点无处可贴）
        for (std::size_t i = 1; i < k.words.size(); ++i) {
            CHECK(!render::is_closing_punct(first_cp(k.words[i])));
        }
        // 新行为：开首标点不落词元尾
        for (const auto& w : k.words) {
            CHECK(!render::is_opening_punct(last_cp(w)));
        }
    }

    // 具体断言：数字串与连续标点不被拆
    {
        const Split k = run_kinsoku("共1000字，用了10000次。");
        CHECK(index_of(k.words, "1000") >= 0);
        CHECK(index_of(k.words, "10000") >= 0);
        CHECK(index_of(k.words, "字，") >= 0);        // 逗号贴在前字上
        CHECK(index_of(k.words, "次。") >= 0);
    }
    {
        const Split k = run_kinsoku("等等……我想想！？");
        CHECK(index_of(k.words, "等……") >= 0);       // 连续收尾标点整串粘前
    }
    {
        const Split k = run_kinsoku("他说：「中文排版」很重要。");
        // 收尾标点贴前（：跟「说」走），开首标点贴后（「跟「中」走），收尾括号贴前（」跟「版」走）
        CHECK(index_of(k.words, "说：") >= 0);
        CHECK(index_of(k.words, "「中") >= 0);
        CHECK(index_of(k.words, "版」") >= 0);
    }
    // 顺序不变量：回调按原文顺序交出词元与空白，拼回去必须与原文逐字节相同。
    // litehtml 按回调顺序 append 子节点；先把词元攒齐再统一交出，会把所有空白排到
    // 所有词元之前，行首空白被折叠后整段文字粘连逐词（golden 01_basic 的
    // 「Secondparagraphforlinewrapping」就是这条缺陷）。旧用例只查词元内容，查不出。
    for (const Sample& s : samples) {
        std::string rebuilt;
        run_kinsoku(s.text, &rebuilt);
        if (rebuilt != s.text) {
            std::printf("FAIL 顺序/覆盖: 原文[%s] 拼回[%s]|", s.text, rebuilt.c_str());
            ++g_fail;
        }
    }
    {
        std::string rebuilt;
        run_kinsoku("Second paragraph for line wrapping verification.", &rebuilt);
        CHECK(rebuilt == "Second paragraph for line wrapping verification.");
    }

    // 反向用例：整段以收尾标点开头时不得丢字（唯一允许词元首是收尾标点的情形）
    {
        const Split k = run_kinsoku("，开头就是标点。");
        CHECK(!k.words.empty());
        CHECK(first_cp(k.words.front()) == 0xFF0C || first_cp(k.words.front()) == U',');
    }

    // 小假名（JLREQ 3.8/3.9）：小假名不得落行首，「きゃ」不得在中间断开。
    {
        CHECK(render::is_small_kana(0x3083));    // ゃ
        CHECK(render::is_small_kana(0x30C3));    // ッ
        CHECK(render::is_small_kana(0xFF6F));    // ｯ
        CHECK(!render::is_small_kana(0x304D));   // き（普通假名）
        const Split k = run_kinsoku("きゃくしゃ");
        CHECK(index_of(k.words, "きゃ") >= 0);
        CHECK(index_of(k.words, "く") >= 0);
        CHECK(index_of(k.words, "しゃ") >= 0);
        for (std::size_t i = 1; i < k.words.size(); ++i)
            CHECK(!render::is_small_kana(first_cp(k.words[i])));
    }

    // 软连字符 U+00AD：形成合法断点，自身不落字（不进词元）。
    {
        const Split k = run_kinsoku("Donau\xC2\xAD" "dampf");
        CHECK(k.words.size() == 2);
        CHECK(index_of(k.words, "Donau") >= 0);
        CHECK(index_of(k.words, "dampf") >= 0);
        std::string rebuilt;
        run_kinsoku("Donau\xC2\xAD" "dampf", &rebuilt);
        CHECK(rebuilt == "Donaudampf");
    }

    std::printf(g_fail ? "kinsoku_split: %d FAIL\n" : "kinsoku_split: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
