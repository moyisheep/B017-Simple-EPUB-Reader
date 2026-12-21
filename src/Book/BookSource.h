#ifndef BOOK_BOOK_SOURCE_H
#define BOOK_BOOK_SOURCE_H

// 书的输入来源：路径 或 内存缓冲。
//
// 为什么需要它：模糊测试/安全回归对同一格式要跑几十上百个畸形样本，落盘再解析既慢
// 又会产生大量临时文件（2026-12-21：两条 parser 用例一轮在 %TEMP% 顶层留 14 604 条）。
// Book 层统一以 Source 入参后，能从缓冲区解析的格式彻底不落盘。
//
// 所有权口径（重要）：Source **按值拥有**缓冲（`std::vector<uint8_t>` 移动进来），
// 不提供 string_view 之类非拥有视图——调用方 `Source::from_memory(std::string(...))`
// 的写法天然安全，不需要"别让临时对象先析构"这种口头纪律。内部用
// `shared_ptr<const vector<uint8_t>>` 存放，便于与解析器内部背衬（RandomAccessFile /
// miniz / pdfium 回调）共享同一份数据，避免二次拷贝与悬空。
//
// 纯标准库 header-only：不新增源文件，不进 core.cmake 源集。

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bookio {

class Source {
public:
    Source() = default;

    // 路径来源（UTF-8，Windows 由 bookutil::os_path/fopen_utf8 做宽窄转换）。
    static Source from_path(std::string utf8_path) {
        Source s;
        s.path_ = std::move(utf8_path);
        return s;
    }

    // 内存来源：字节按值拥有；name_hint 只用于扩展名兜底嗅探（可不带扩展名）。
    static Source from_memory(std::vector<uint8_t> bytes, std::string name_hint = std::string()) {
        Source s;
        s.mem_ = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
        s.hint_ = std::move(name_hint);
        return s;
    }

    static Source from_memory(std::string bytes, std::string name_hint = std::string()) {
        std::vector<uint8_t> v(bytes.begin(), bytes.end());
        return from_memory(std::move(v), std::move(name_hint));
    }

    bool has_path() const { return !path_.empty(); }
    bool has_memory() const { return static_cast<bool>(mem_); }

    const std::string& path() const { return path_; }
    const std::string& name_hint() const { return hint_; }

    // 仅在 has_memory() 成立时有效（空缓冲也是有效来源，所以判 has_memory() 而不是判空）。
    const std::vector<uint8_t>& memory() const { return mem_ ? *mem_ : empty_; }
    const std::uint8_t* data() const { return mem_ ? mem_->data() : nullptr; }
    std::size_t size() const { return mem_ ? mem_->size() : 0u; }

    // 供内部背衬（RandomAccessFile / miniz / pdfium 回调）共享同一份缓冲。
    const std::shared_ptr<const std::vector<uint8_t>>& memory_ref() const { return mem_; }

    // 诊断用：路径来源给出路径，内存来源给出 name_hint，都没有则空。
    std::string display_name() const { return has_path() ? path_ : hint_; }

private:
    std::string path_;
    std::shared_ptr<const std::vector<uint8_t>> mem_;
    std::string hint_;
    static const std::vector<uint8_t> empty_;
};

inline const std::vector<uint8_t> Source::empty_ = {};

}  // namespace bookio

#endif  // BOOK_BOOK_SOURCE_H
