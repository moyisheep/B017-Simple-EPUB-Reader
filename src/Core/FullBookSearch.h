#pragma once
// ============================================================================
// FullBookSearch —— 全书全文搜索中性引擎（跨章分片扫描，双平台同源）。
//
// 设计口径（见 docs/reports/fullbook-search.md §选型）：
//   - 纯标准库 + 章节源抽象接口；不含 wx / 平台特定调用，可在 CTest 中性目标直编。
//   - 扫描由宿主定时器分片驱动（step 时间预算内扫若干章，章边界检查取消位），
//     不在引擎内起线程；Book 句柄并发契约沿用 DebtS2 批既有锁口径。
//   - 大小写不敏感子串匹配（ASCII 折叠，与章节内查找同一口径；CJK 原样比较）。
//   - 大书保护：章节数 / 单章字节 / 总命中 / 单章命中上限，超限截断不崩溃。
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbs {

// 单条命中（跨章结果列表一行）。
struct Hit {
    int         spine = -1;          // 章节下标（跳转定位通道）
    std::string chapter;             // 章名（展示行）
    std::string context;             // 命中行上下文摘录（纯文本 UTF-8）
    std::size_t hit_off = 0;          // 命中段在 context 内字节偏移
    std::size_t hit_len = 0;          // 命中段字节长度
    std::size_t chapter_offset = 0;   // 命中段在本章纯文本内字节偏移（章内定位用）
    int         chapter_hits = 0;     // 本章命中总数（分组计数展示）
    bool        chapter_truncated = false;   // P4-n：达到单章/全书上限，chapter_hits 是截断值而非真实数
};

// 大书保护 / 摘录参数（默认值可被宿主覆盖）。
struct Limits {
    int    max_chapters = 2000;          // 参与扫描的章节数上限
    std::size_t max_chapter_bytes = 8u * 1024u * 1024u;  // 单章纯文本截断上限
    std::size_t max_hits_total = 20000;  // 全书命中总数上限
    int    max_hits_per_chapter = 500;   // 单章命中条数上限
    int    context_before = 12;           // 摘录前文窗口（字节）
    int    context_after = 24;            // 摘录后文窗口（字节，不含命中词）
};

// 章节源抽象：宿主在 Book 层适配（spine 标题 + get_string → 纯文本）；
// 单元测试用内存夹具实现同一接口。
class IChapterSource {
public:
    virtual ~IChapterSource() = default;
    virtual int  chapter_count() const = 0;
    virtual std::string chapter_title(int index) const = 0;
    virtual std::string chapter_plain(int index) const = 0;
};

class Searcher {
public:
    explicit Searcher(const IChapterSource& source, Limits limits = {});

    // 新一轮查询：空查询直接清空结果并置完成。重复 start 复位扫描游标。
    void start(const std::string& query);

    // 分片步进：预算（毫秒）内扫描连续章节；返回 true 表示仍有未扫章节。
    // 取消位在章边界检查；单章取文 / 扫描异常由宿主适配层收敛，引擎内不抛。
    bool step(int budget_ms = 12);

    void cancel();
    bool cancelled() const { return cancelled_; }
    bool done() const;

    int    scanned() const { return scanned_; }
    int    total() const { return total_; }
    std::size_t hit_count() const { return hits_.size(); }
    int    hit_chapters() const;
    const std::vector<Hit>& hits() const { return hits_; }

private:
    const IChapterSource& source_;
    Limits limits_;
    std::string query_lower_;
    int    cursor_ = 0;
    int    total_ = 0;
    int    scanned_ = 0;
    bool   cancelled_ = false;
    bool   finished_ = false;
    std::vector<Hit> hits_;
};

} // namespace fbs
