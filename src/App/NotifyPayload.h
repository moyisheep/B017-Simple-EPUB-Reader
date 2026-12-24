#pragma once

// ============================================================================
// B1 中性回调载荷（跨平台契约面）
//
// 替代旧编码：WPARAM 高 16 位携带 ownerTag、低 16 位 flags；LPARAM 以 float
// 位模式携带 delta。位编码仅保留在 Windows 投递层（Constants.height vd_pack_*），
// 壳/宿主回调在后续批次直接读本结构，不接触平台消息位宽（WPARAM/LPARAM）。
//
// 本头仅依赖标准库，Windows / Linux / macOS 同源可编译。
// ============================================================================

#include <cstdint>
#include <string>

namespace notify {

// 中性事件枚举：与 Windows WM_APP+N 自定义消息族一一对应；投递层负责映射。
enum class Event : std::uint32_t {
    BookParsed      = 1,   // WM_EPUB_PARSED
    LoadError       = 2,   // WM_LOAD_ERROR
    CacheUpdated   = 3,   // WM_EPUB_CACHE_UPDATED
    Anchor          = 4,   // WM_EPUB_ANCHOR
    Tooltip         = 5,   // WM_EPUB_TOOLTIP
    Navigate        = 6,   // WM_EPUB_NAVIGATE
    UserScroll      = 7,   // WM_EPUB_USER_SCROLL
    SbSetSpineCount = 8,   // SBM_SETSPINECOUNT
    SbSetPosition   = 9,   // SBM_SETPOSITION
    Open            = 10,  // WM_EPUB_OPEN
    SearchUpdate    = 11,  // WM_SEARCH_UPDATE
    ScrollbarUpdate = 12,  // WM_SCROLLBAR_UPDATE
};

// CacheUpdated 标志位（对应旧 EPUB_CACHE_F_*）
constexpr std::uint32_t F_RELOAD = 0x1;
constexpr std::uint32_t F_ANCHOR = 0x2;

// 结构化加载失败信息：与 src/Book/LoadFailure.height 同形，但本头必须保持 std-only
// （不依赖 Book 层），故在此镜像一份；Book → 本结构的映射在 OpenController 里做。
// 用途：错误页字段、sr://error/copy 的可复制报告、缺陷诊断。
struct LoadFailureInfo {
    int         kind    = 0;   // Book::LoadErrorKind（0 = None）
    int         stage   = 0;   // bookfail::LoadErrorStage（0 = None）
    std::string code;          // 稳定码，如 ZIP-01 / OPF-01 / DRM-01
    std::string file;          // 书路径或包内路径
    std::string message;       // 解析器原文（= Book::get_error()）
    std::string detail;        // 技术细节（miniz/FPDF 错误号、entry 名等）
};

// 中性回调载荷：generation / flags / anchor_id / delta / ownerTag 全字段中立类型。
// message：错误通道文案（UTF-8），用于 on_book_load_error；其余事件留空。
struct Payload {
    std::uint64_t generation = 0;
    std::uint32_t flags      = 0;
    std::string   anchor_id;
    float         delta      = 0.0f;
    int           ownerTag  = -1;
    std::string   message;
    int           loadErrorKind = 0;   // B6：LoadErrorKind（0=None），LoadError 事件用
    LoadFailureInfo loadFailure;       // 结构化失败信息（LoadError 事件用；其余留空）
};

} // namespace notify
