// FullBookSearch.cpp —— 全书搜索中性引擎实现（纯标准库，双平台同源）。

#include "FullBookSearch.h"

#include <algorithm>
#include <cctype>
#include <chrono>

namespace fbs {
namespace {

// ASCII 大小写折叠（与章节内查找 Tools::to_lower 同口径；非 ASCII 字节原样保留）。
std::string fold_lower(const std::string& s)
{
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// 大小写不敏感子串查找：q 已为折叠后的查询；直接在 plain 原串上逐字符
// 比对（非 ASCII 字节原样保留），避免为每章整章做一次小写拷贝。
std::size_t ci_find(const std::string& plain, const std::string& q, std::size_t start,
                    std::vector<std::size_t>& lps)
{
    if (q.empty() || start > plain.size()) return std::string::npos;
    const std::size_t n = plain.size(), m = q.size();
    if (m > n - start) return std::string::npos;

    // KMP：q 已折叠为小写，仅在扫描 plain 时逐字节 tolower，保持大小写不敏感
    // 语义；O(n+m) 替代朴素 O(n·m)，返回首个 >= start 的匹配下标。
    // P4-o：lps 由调用方持有并传入，避免每次命中重建 O(m) 向量。
    std::size_t j = 0;
    for (std::size_t i = start; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(
            std::tolower(static_cast<unsigned char>(plain[i])));
        while (j && c != static_cast<unsigned char>(q[j])) j = lps[j - 1];
        if (c == static_cast<unsigned char>(q[j])) ++j;
        if (j == m) return i + 1 - m;
    }
    return std::string::npos;
}

} // namespace

Searcher::Searcher(const IChapterSource& source, Limits limits)
    : source_(source), limits_(limits)
{
    total_ = source_.chapter_count();
    if (total_ > limits_.max_chapters) total_ = limits_.max_chapters;
}

void Searcher::start(const std::string& query)
{
    query_lower_ = fold_lower(query);
    cursor_ = 0;
    scanned_ = 0;
    cancelled_ = false;
    finished_ = false;
    hits_.clear();
    total_ = source_.chapter_count();
    if (total_ > limits_.max_chapters) total_ = limits_.max_chapters;
    if (query_lower_.empty()) finished_ = true;  // 空查询：无命中，直接完成
}

void Searcher::cancel()
{
    cancelled_ = true;
    finished_ = true;
}

bool Searcher::done() const
{
    return finished_ || cancelled_ || cursor_ >= total_ || query_lower_.empty();
}

bool Searcher::step(int budget_ms)
{
    if (done()) return false;

    const auto t0 = std::chrono::steady_clock::now();
    const auto budget = std::chrono::milliseconds(budget_ms > 0 ? budget_ms : 12);

    while (cursor_ < total_ && !cancelled_) {
        // 预算耗尽：让出事件循环，下一片段定时器再次步进。
        if (std::chrono::steady_clock::now() - t0 >= budget) break;

        const int idx = cursor_++;
        ++scanned_;

        std::string plain;
        std::string title;
        try {
            plain = source_.chapter_plain(idx);
            title = source_.chapter_title(idx);
        } catch (...) {
            continue;  // 单章取文异常：跳过该章，不中断全书扫描
        }
        if (plain.size() > limits_.max_chapter_bytes)
            plain.resize(limits_.max_chapter_bytes);
        if (plain.empty()) continue;

        const std::string& q = query_lower_;
        if (q.empty()) break;

        // P4-o：lps 只建一次，跨命中复用
        std::vector<std::size_t> lps(q.size(), 0);
        for (std::size_t i = 1, len = 0; i < q.size(); ) {
            if (q[i] == q[len]) lps[i++] = ++len;
            else if (len) len = lps[len - 1];
            else lps[i++] = 0;
        }

        std::vector<Hit> chapterHits;
        std::size_t pos = 0;
        while ((pos = ci_find(plain, q, pos, lps)) != std::string::npos) {
            if (static_cast<int>(chapterHits.size()) >= limits_.max_hits_per_chapter) break;
            if (hits_.size() + chapterHits.size() >= limits_.max_hits_total) break;

            Hit h;
            h.spine = idx;
            h.chapter = title.empty() ? ("Chapter " + std::to_string(idx + 1)) : title;
            h.chapter_offset = pos;

            const std::size_t begin = pos >= static_cast<std::size_t>(limits_.context_before)
                                          ? pos - limits_.context_before : 0;
            const std::size_t ctxLen = std::min(q.size() + static_cast<std::size_t>(limits_.context_before)
                                                    + static_cast<std::size_t>(limits_.context_after),
                                                plain.size() - begin);
            h.context = plain.substr(begin, ctxLen);
            h.hit_off = pos - begin;
            const std::size_t offC = std::min(h.hit_off, h.context.size());
            h.hit_len = std::min(q.size(), h.context.size() - offC);
            chapterHits.push_back(std::move(h));
            pos += q.size();
        }

        const int chapCount = static_cast<int>(chapterHits.size());
        const bool truncated = chapterHits.size() >= static_cast<std::size_t>(limits_.max_hits_per_chapter)
                            || hits_.size() + chapterHits.size() >= limits_.max_hits_total;   // P4-n
        for (auto& h : chapterHits) {
            h.chapter_hits = chapCount;
            h.chapter_truncated = truncated;
            hits_.push_back(std::move(h));
        }
    }

    if (cursor_ >= total_) finished_ = true;
    return !done();
}

int Searcher::hit_chapters() const
{
    int n = 0;
    int prev = -2;
    for (const auto& h : hits_) {
        if (h.spine != prev) { ++n; prev = h.spine; }
    }
    return n;
}

} // namespace fbs
