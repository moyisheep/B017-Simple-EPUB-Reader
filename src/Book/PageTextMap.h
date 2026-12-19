#ifndef PAGE_TEXT_MAP_H
#define PAGE_TEXT_MAP_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// ==================== 页文本 + 稀疏锚点映射（纯模型） ====================
//
// 目的：把 pdfium 的「UCS-2 码元序列」变成两样东西，并且让它们能互相精确反查：
//   1) 扁平 UTF-8 文本（行分隔统一为 '\n'）——给 sel::TextRange（章节文本的字节偏移）用
//   2) 源字符索引（pdfium 的 FPDFText_* 口径）——给 FPDFText_CountRects / GetCharBox 用
//
// 为什么需要映射：FPDFText_GetText 在行末插入换行字符（'\r'、可能成 "\r\n"），
// 因此「字节偏移」≠「字符索引」；而 CountRects 只认字符索引，TextRange 只认字节偏移。
//
// 为什么是稀疏表：每个源字符都存一对 (char_index, byte_off) 是 8B/字符（3000 字页 24KB）；
// 只每 kAnchorStep 个源字符 + 每个换行处存一个锚点则是 ~0.75KB/页，反查最多线性走 32 个
// 字符（每个 1–4 字节），亚微秒级。
//
// 口径约定（与 pdfium 对齐，改这里必须同步改 PDFBook 的取文本代码）：
//   * char_index 一律是 **源码元索引**（UCS-2 code unit）。非 BMP 字符（代理对）占 2 个。
//   * "\r\n" 在文本里只保留一个 '\n'：'\r' 占 1 个码元并输出 '\n'，紧随的 '\n' 码元输出 0 字节，
//     但两者都保留自己的锚点，保证 char_index → 字节 仍单调可逆。
//   * 孤立 '\r' 与 '\n' 都输出 '\n'。
//   * U+0000 码元跳过（pdfium 缓冲尾部有 NUL，调用方应已剥离；这里做防御）。

namespace pagetext {

constexpr std::uint32_t kAnchorStep = 32;

struct Anchor {
    std::uint32_t char_index = 0;   // 源码元索引
    std::uint32_t byte_off = 0;     // 对应 flat text 的字节偏移
};

struct PageText {
    std::string text;                 // UTF-8，行分隔统一 '\n'
    std::vector<Anchor> anchors;      // 按 char_index 与 byte_off 同时升序；anchors[0] 恒为 {0,0}
    std::uint32_t char_count = 0;     // 源码元总数（== FPDFText_CountChars）
    std::uint32_t text_bytes = 0;     // == text.size()（缓存预算用）

    bool empty() const { return text_bytes == 0; }
    std::uint32_t bytes_held() const {
        return text_bytes + static_cast<std::uint32_t>(anchors.size() * sizeof(Anchor));
    }
};

// 从源码元序列构建（units 不含尾部 NUL；unit_count 为码元数）。
PageText build_from_utf16(const std::uint16_t* units, std::size_t unit_count);

// 字节偏移 → 源字符索引（越界钳制；落在字符内部时取该字符起点）。
std::uint32_t char_index_at_byte(const PageText& page_text, std::uint32_t byte_off);

// 源字符索引 → 字节偏移（越界钳制；落在行末换行或跳过码元上时取该码元之后的偏移）。
std::uint32_t byte_at_char_index(const PageText& page_text, std::uint32_t char_index);

// 按 [begin, end) 取 UTF-8 子串（复制用；边界非字符起点时含该字符）。
std::string slice_bytes(const PageText& page_text, std::uint32_t begin, std::uint32_t end);

// 文本页来源：真机实现从 FPDF_TEXTPAGE 读码元（渲染线程内），测试用内存假实现。
class IPageTextSource {
public:
    virtual ~IPageTextSource() = default;
    virtual std::uint32_t char_count(int page) const = 0;
    // 把该页码元写入 out（容量 capacity），返回写入的码元数。
    virtual std::uint32_t read_units(int page, std::uint16_t* out, std::uint32_t capacity) const = 0;
};

// 便捷入口：读满一页并构建。页无效/来源为空时返回默认 PageText。
PageText build_page_text(const IPageTextSource& source, int page);

} // namespace pagetext

#endif // PAGE_TEXT_MAP_H
