// test_book_position —— SIMP-30 §2 位置模型回归（纯模型，无 I/O）。
//
// 锁死的语义：
//   1) 结构版本相同 → 原地恢复，不做全文搜索（反向用例：别处也有同样的片段，
//      但同版本必须按记录的章内偏移走）；
//   2) 结构版本不同 → 用上下文指纹在新分块里找回同一段文本，段落误差 ≤1；
//   3) 找不回 → 落到期望章节章首，并给出非空留痕（note），绝不静默；
//   4) 边界：越界章号/偏移被钳制，空结构不崩且留痕，旧记录（版本 0）不触发迁移。
#include "BookPosition.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what)
{
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  [FAIL] %s\n", what.c_str());
    }
}

class MemoryChapters final : public bookpos::IChapterText {
public:
    explicit MemoryChapters(std::vector<std::string> chapters) : chapters_(std::move(chapters)) {}
    int chapter_count() const override { return static_cast<int>(chapters_.size()); }
    std::string chapter_plain(int spine) const override
    {
        if (spine < 0 || spine >= static_cast<int>(chapters_.size())) return {};
        return chapters_[static_cast<size_t>(spine)];
    }
private:
    std::vector<std::string> chapters_;
};

// 每段内容唯一（段号写在段首），便于构造"片段只在某一段出现"的语料。
std::vector<std::string> make_paragraphs(int count)
{
    std::vector<std::string> paragraphs;
    for (int i = 0; i < count; ++i) {
        std::string p = "第" + std::to_string(i) + "段：";
        int filler = 0;
        while (p.size() < 160) p += "正文内容用于定位验证" + std::to_string(filler++);
        paragraphs.push_back(p);
    }
    return paragraphs;
}

// 一种分块口径：把段落按 group 段一章切开。
std::vector<std::string> chunk(const std::vector<std::string>& paragraphs, int group)
{
    std::vector<std::string> chapters;
    for (size_t i = 0; i < paragraphs.size(); i += static_cast<size_t>(group)) {
        std::string chapter;
        for (size_t k = i; k < paragraphs.size() && k < i + static_cast<size_t>(group); ++k) {
            if (!chapter.empty()) chapter += '\n';
            chapter += paragraphs[k];
        }
        chapters.push_back(std::move(chapter));
    }
    return chapters;
}

// 章内偏移 → 全书段落序号（段 = 换行分隔，与语料构造同口径）。
int paragraph_index(const MemoryChapters& book, int spine, int64_t offset)
{
    int index = 0;
    for (int s = 0; s < spine && s < book.chapter_count(); ++s) {
        const std::string prev = book.chapter_plain(s);
        index += 1 + static_cast<int>(std::count(prev.begin(), prev.end(), '\n'));
    }
    const std::string chapter = book.chapter_plain(spine);
    const int64_t stop = std::min<int64_t>(offset, static_cast<int64_t>(chapter.size()));
    for (int64_t i = 0; i < stop; ++i)
        if (chapter[static_cast<size_t>(i)] == '\n') ++index;
    return index;
}

// 段落序号 → 该段在所属章节里的章内偏移（正向映射，用来造"旧位置"）。
void locate_paragraph(const MemoryChapters& book, int wanted, int& spine, int64_t& offset)
{
    spine = 0;
    offset = 0;
    int seen = 0;
    for (int s = 0; s < book.chapter_count(); ++s) {
        const std::string chapter = book.chapter_plain(s);
        int64_t start = 0;
        int here = 0;
        for (;;) {
            if (seen == wanted) {
                spine = s;
                offset = start;
                return;
            }
            const size_t nl = chapter.find('\n', static_cast<size_t>(start));
            if (nl == std::string::npos) break;
            ++here;
            ++seen;
            start = static_cast<int64_t>(nl) + 1;
        }
        seen += 1;   // 本章最后一段（无尾换行）
    }
}

void case_migrate_within_one_paragraph()
{
    std::printf("[case] 结构版本变化后的位置迁移\n");
    const std::vector<std::string> paragraphs = make_paragraphs(400);
    const MemoryChapters old_book(chunk(paragraphs, 60));    // 旧：60 段/章 → 7 章
    const MemoryChapters new_book(chunk(paragraphs, 17));    // 新：17 段/章 → 24 章
    check(old_book.chapter_count() != new_book.chapter_count(), "两套分块口径确实不同");
    check(paragraphs.size() == 400 && old_book.chapter_count() > 0, "语料非空");

    int located = 0;
    int max_drift = 0;
    int worst_sample = -1;
    int64_t max_char_error = 0;
    const int samples[] = {3, 57, 61, 137, 199, 260, 317, 358, 399, 0, 119, 240};
    for (int sample : samples) {
        int old_spine = 0;
        int64_t old_offset = 0;
        locate_paragraph(old_book, sample, old_spine, old_offset);

        bookpos::Position previous;
        previous.structureVersion = 1;          // 旧口径（定长块）
        previous.spine = old_spine;
        previous.spineCount = old_book.chapter_count();
        previous.chapterOffset = old_offset;
        const std::string old_chapter = old_book.chapter_plain(old_spine);
        previous.ratio = old_chapter.empty()
            ? 0.0f
            : static_cast<float>(old_offset) / static_cast<float>(old_chapter.size());
        previous.context = old_chapter.substr(static_cast<size_t>(old_offset), 40);

        const bookpos::Resolved res =
            bookpos::resolve(previous, new_book, 2u);
        check(res.migrated, "版本不同必须走迁移");
        check(res.located, "指纹命中（第 " + std::to_string(sample) + " 段）");
        if (!res.located) continue;
        ++located;

        const int got = paragraph_index(new_book, res.spine, res.chapterOffset);
        const int drift = std::abs(got - sample);
        if (drift > max_drift) { max_drift = drift; worst_sample = sample; }
        const std::string anchor = new_book.chapter_plain(res.spine).substr(
            static_cast<size_t>(res.chapterOffset), 40);
        const int64_t char_error = static_cast<int64_t>(
            anchor == previous.context ? 0 : 1);
        max_char_error = std::max(max_char_error, char_error);
        if (getenv("SR_POS_VERBOSE"))
            std::printf("  sample=%d old=(%d,%lld) new=(%d,%lld) paragraph=%d drift=%d\n",
                        sample, old_spine, static_cast<long long>(old_offset), res.spine,
                        static_cast<long long>(res.chapterOffset), got, drift);
    }
    std::printf("  迁移命中 %d/%zu，段落误差最大 %d（样本 %d），逐字偏移一致=%s\n",
                located, sizeof(samples) / sizeof(samples[0]), max_drift, worst_sample,
                max_char_error == 0 ? "是" : "否");
    check(located == static_cast<int>(sizeof(samples) / sizeof(samples[0])),
          "全部样本都找回（命中数 > 0，非空断言）");
    check(max_drift <= 1, "恢复位置与真实位置段落误差 ≤1");
    check(max_char_error == 0, "恢复点就是记录点（逐字一致，误差 0）");
}

void case_same_version_takes_offset()
{
    std::printf("[case] 同版本走快路径，不按片段重搜\n");
    // 第 5 段与第 0 段的开头文本完全相同（人为重复），同版本恢复必须按偏移走，
    // 不能被"先找到的那一处"带走。
    std::vector<std::string> paragraphs = make_paragraphs(30);
    paragraphs[5] = paragraphs[0];
    const MemoryChapters book(chunk(paragraphs, 6));
    check(book.chapter_count() > 1, "快路径语料确实多章");

    int spine = 0;
    int64_t offset = 0;
    locate_paragraph(book, 5, spine, offset);

    bookpos::Position previous;
    previous.structureVersion = 3;
    previous.spine = spine;
    previous.spineCount = book.chapter_count();
    previous.chapterOffset = offset;
    previous.context = book.chapter_plain(spine).substr(static_cast<size_t>(offset), 40);

    const bookpos::Resolved res = bookpos::resolve(previous, book, 3u);
    check(!res.migrated, "同版本不迁移");
    check(res.located, "同版本有偏移即可恢复");
    check(res.spine == spine && res.chapterOffset == offset, "同版本按记录的偏移原地恢复");
    check(paragraph_index(book, res.spine, res.chapterOffset) == 5, "落在第 5 段而非重复的第 0 段");
}

void case_anchor_missing_falls_back()
{
    std::printf("[case] 指纹找不到 → 章首 + 留痕\n");
    std::vector<std::string> paragraphs = make_paragraphs(120);
    const MemoryChapters old_book(chunk(paragraphs, 30));
    // 新结构里把被记录那一段的文本整体改写（模拟"改版/重新识别章节后内容变了"）。
    std::vector<std::string> rewritten = paragraphs;
    for (int i = 60; i < 90; ++i) rewritten[static_cast<size_t>(i)] = "改版后的新内容" + std::to_string(i);
    const MemoryChapters new_book(chunk(rewritten, 9));

    int old_spine = 0;
    int64_t old_offset = 0;
    locate_paragraph(old_book, 70, old_spine, old_offset);

    bookpos::Position previous;
    previous.structureVersion = 1;
    previous.spine = old_spine;
    previous.spineCount = old_book.chapter_count();
    previous.chapterOffset = old_offset;
    previous.ratio = 0.5f;
    previous.context = "第70段：这一段在改版后的书里已经不存在了，指纹必然未命中";

    const bookpos::Resolved res = bookpos::resolve(previous, new_book, 2u);
    check(res.migrated, "版本不同仍走迁移");
    check(!res.located, "指纹未命中 → 不谎报定位");
    check(res.chapterOffset == 0, "失败时落章首（偏移 0）");
    check(!res.note.empty(), "失败必须留痕（note 非空）");
    std::printf("  留痕：%s\n", res.note.c_str());
}

void case_old_record_and_edges()
{
    std::printf("[case] 旧记录 / 越界 / 空结构\n");
    const MemoryChapters book(chunk(make_paragraphs(40), 7));

    // 旧记录（版本 0）：不判迁移，按记录的比例换算章内偏移。
    bookpos::Position legacy;
    legacy.structureVersion = 0;
    legacy.spine = 2;
    legacy.chapterOffset = -1;
    legacy.ratio = 0.5f;
    const bookpos::Resolved r1 = bookpos::resolve(legacy, book, 7u);
    check(!r1.migrated, "旧记录不触发迁移（观感不变）");
    const int64_t expect = static_cast<int64_t>(0.5f * static_cast<float>(
        book.chapter_plain(2).size()));
    check(r1.chapterOffset == expect, "旧记录按比例换算章内偏移");

    // 越界：章号超尾、偏移超章长 → 钳制而不是越界读。
    bookpos::Position edge;
    edge.structureVersion = 7;
    edge.spine = 999;
    edge.chapterOffset = 1 << 20;
    const bookpos::Resolved r2 = bookpos::resolve(edge, book, 7u);
    check(r2.spine == book.chapter_count() - 1, "章号钳制到尾章");
    check(r2.chapterOffset == static_cast<int64_t>(book.chapter_plain(r2.spine).size()),
          "偏移钳制到章末");

    // 空结构：不崩，且留痕。
    const MemoryChapters empty{std::vector<std::string>{}};
    const bookpos::Resolved r3 = bookpos::resolve(edge, empty, 7u);
    check(!r3.located && !r3.note.empty(), "空结构不谎报定位且留痕");

    // 上下文过短（不足 minContext）：不瞎猜，落章首留痕。
    bookpos::Position shortctx;
    shortctx.structureVersion = 1;
    shortctx.spine = 1;
    shortctx.spineCount = book.chapter_count();
    shortctx.context = "第3段";
    const bookpos::Resolved r4 = bookpos::resolve(shortctx, book, 2u);
    check(r4.migrated && !r4.located && r4.chapterOffset == 0, "过短上下文落章首");
    check(!r4.note.empty(), "过短上下文留痕");
}

} // namespace

int main()
{
    std::printf("test_book_position（SIMP-30 位置模型）\n");
    case_migrate_within_one_paragraph();
    case_same_version_takes_offset();
    case_anchor_missing_falls_back();
    case_old_record_and_edges();
    std::printf("%s：%d 项断言，%d 失败\n", g_failures == 0 ? "OK" : "FAILED",
                g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
