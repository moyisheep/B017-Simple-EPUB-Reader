// ============================================================
// CachePolicy.h —— 全进程缓存额度政策（单一来源，SIMP-26）
//
// 为什么单独一份：
//   1. 每类缓存的 cap/floor 是**同一个总账的分项**，散在 14 个 .cpp/.h 里改一个忘
//      一个，总量就悄悄漂移，而漂移只在病态输入下才暴露；
//   2. "share 之和能不能超过 1"这个问题必须能一眼回答——它只有把全表摆在一起才
//      成立（见下"超订"一节）；
//   3. 测试要验证"所有缓存同时活着会不会越界"时不能重新抄一遍数字：测试与被测
//      同源，抄错就一起错（CREW「同一度量只能有一个来源」）。
//
// 数值口径（phys=3981MB 的本机，默认额度取物理内存 10% 并夹在 48–256MB）：
//   一张 2000×3000 扫描页解码成 RGBA = 22.9MB。图片类额度必须留得住两页
//   （当前页 + ±1 预取），否则每次翻页都要重解，属于"翻页变慢"的回归。
//   legacy_bytes 是**预算关闭**时的静态上限（改前行为），供改前/改后 A/B。
//
// 全表（cap_share / floor_share；合计 cap 1.52、floor 0.66）：
//   epub-entry   0.16/0.08   shared-chapter 0.10/0.06   chapter-text 0.08/0.05
//   txt-html     0.06/0.02   chm-frame      0.06/0.03   chm-topic    0.06/0.03
//   cbz-page     0.12/0.06   cbr-page       0.12/0.06   pdf-text     0.04/0.01
//   pdf-image    0.08/0.03   djvu-image     0.08/0.03
//   html-image   0.18/0.06   sdl-image      0.18/0.06   portable-img 0.20/0.08
//
// 超订（cap 合计 1.52 > 1）是**故意的**，安全性由两条事实支撑，缺一不可：
//   * 同一时刻不会有 14 类缓存全都吃满：一本书一次只走一条解析路径，同一路径上
//     的图片解码只会激活 html-image / sdl-image / portable-img 之一。
//   * **真正的兜底是跨缓存按字节淘汰**：总量越过额度时，
//     mem::MemoryBudget::note_insert() 从"高于最低保障额"的缓存里挑最久未使用的
//     回收。它之所以一定能收得动，是因为 **floor 合计 0.66 < 1**——即使每类都缩到
//     保障额，总量仍低于额度，不会出现"人人受保护、谁都淘汰不动"的死锁。
//     证据：tests/unit/test_image_oversubscribe.cpp（14 类同时吃满 → 总量 1.52×
//     额度 → 断言回落到额度以内且淘汰发生）。
//
// 单条大于 cap 怎么办（不变量 I4 的去留）：文本类 keep_last=true，保留最近一条
// （重解析很贵，宁可短暂超预算）；**图片类 keep_last=false**，因为调用方持
// shared_ptr，淘汰最后一条只让下次重解、不会拿到空页。因此对图片类来说
// "总量 <= 额度" 是真不变量；改这一段之前实测过 keep_last 全 true 的代价：
// 降级到 64MB 额度 + 22.9MB 扫描页时总量 140MB = **2.19 倍额度**。
// ============================================================
#pragma once

#include "BoundedLruCache.h"

namespace mem {
namespace policy {

// ---- 正文 / 解压类 ----
constexpr CacheBudget kEpubEntry{ 96ull << 20, 0.16, 0.08 };
constexpr CacheBudget kSharedChapter{ 48ull << 20, 0.10, 0.06 };
constexpr CacheBudget kChapterText{ 32ull << 20, 0.08, 0.05 };
constexpr CacheBudget kTxtHtml{ 16ull << 20, 0.06, 0.02 };
constexpr CacheBudget kChmFrame{ 48ull << 20, 0.06, 0.03 };
constexpr CacheBudget kChmTopic{ 48ull << 20, 0.06, 0.03 };
constexpr CacheBudget kCbzPage{ 256ull << 20, 0.12, 0.06 };
constexpr CacheBudget kCbrPage{ 256ull << 20, 0.12, 0.06 };
constexpr CacheBudget kPdfText{ 64ull << 20, 0.04, 0.01 };

// ---- 图片类（五个客户，超订的论证与证据见文件头）----
// keep_last=false：调用方都持 shared_ptr，淘汰最后一条只会让下次重取重解一次，
// 不会拿到空页（逐字节证据见 tests/unit/test_image_redecode.cpp）。设 false 之后
// "总量 <= 额度" 才是真不变量——否则单条大于 cap 时每个缓存被钉住一条，
// 降级到 64MB 额度实测溢出到 2.19 倍（见报告 §6）。
constexpr CacheBudget kPdfImage{ 96ull << 20, 0.08, 0.03, false };
constexpr CacheBudget kDjvuImage{ 256ull << 20, 0.08, 0.03, false };
constexpr CacheBudget kHtmlImage{ 0, 0.18, 0.06, false };        // 改前无上限
constexpr CacheBudget kSdlImage{ 0, 0.18, 0.06, false };         // 改前无上限
constexpr CacheBudget kPortableImage{ 192ull << 20, 0.20, 0.08 };  // 宿主自限，不经 keep_last

// ---- 渲染类（不进总预算，挂自身上界）----
// 字形位图缓存：只报**位图字节**（不混 advance map），keep_last=false（调用方持
// shared_ptr，淘汰后重取重栅格化一次），budgeted=false（不参与跨缓存淘汰）。
// 12MB 的来历：16px 中文单字形位图约 20x20=400B，一屏 1500 字 × 三种字号 × 相邻页
// 预排版约 4500 条 ≈ 1.8MB；96px 下的同一批字 ≈ 65MB，属病态输入（超大字号 + 远跳），
// 上界就是给这种情况兜底用的——超出后按 LRU 淘汰，重取只重栅格化一个字形。
// 客户端名沿用 sdl-glyph（SR_MEM_TRACE 统计行里的名字）。
constexpr CacheBudget kGlyph{ 12ull << 20, 0.0, 0.0, false, false };
// DjVu 分层缓存（S2 第一步）：掩码（JB2 形状/blit、MMR 掩码、FGbz 调色板）按页缓存，
// 背景/前景 RGB 按 (页, 输出尺寸) 缓存。同样挂自身上界、不参与总额度分配：
// 容量只跟"同时能留在缓存里的页数 × 页大小"有关，按额度分份额会随别人调额度漂移，
// 而淘汰的代价只是重解一页（调用方另有一层 RGBA 页缓存顶着）。
constexpr CacheBudget kDjvuLayers{ 128ull << 20, 0.0, 0.0, false, false };

// 合计（供 trace 与测试断言：超订是显式记录下来的，不是漏算）
constexpr double kCapShareSum = kEpubEntry.cap_share + kSharedChapter.cap_share +
                                kChapterText.cap_share + kTxtHtml.cap_share +
                                kChmFrame.cap_share + kChmTopic.cap_share +
                                kCbzPage.cap_share + kCbrPage.cap_share +
                                kPdfText.cap_share + kPdfImage.cap_share +
                                kDjvuImage.cap_share + kHtmlImage.cap_share +
                                kSdlImage.cap_share + kPortableImage.cap_share;
constexpr double kFloorShareSum = kEpubEntry.floor_share + kSharedChapter.floor_share +
                                  kChapterText.floor_share + kTxtHtml.floor_share +
                                  kChmFrame.floor_share + kChmTopic.floor_share +
                                  kCbzPage.floor_share + kCbrPage.floor_share +
                                  kPdfText.floor_share + kPdfImage.floor_share +
                                  kDjvuImage.floor_share + kHtmlImage.floor_share +
                                  kSdlImage.floor_share + kPortableImage.floor_share;

}  // namespace policy
}  // namespace mem
