#pragma once
// ============================================================================
// SIMP-30 §2 —— 阅读位置的 Book 层模型（纯模型：只依赖标准库，可在 CTest 直编）。
//
// 位置的权威口径 = 书 hash + 结构版本 + 章内字符偏移 + 上下文指纹。
//
// 为什么要带结构版本：spine 编号是"分块口径"的产物（TXT 曾是 128KB 定长块，
// 现在是章节对齐块；HTML/Markdown 从小块改 256KB 块）。口径一变，旧的 spine
// 编号与章内偏移就整体错位，而旧记录里没有任何字段能说明"这是老口径"——于是
// 改一次分块，读者进度就漂一次，且不可自愈。带版本后，恢复方能识别"这位置
// 是按另一套分块记的"，并用上下文指纹在新结构里重新找回来。
//
// 恢复规则（resolve）：
//   1) 结构版本相同 → 原地恢复，只做越界钳制（快路径，不改观感）；
//   2) 结构版本不同 → 先用进度比例定位"附近章节"，再用上下文指纹在那一片里
//      找回同一段文本（命中即同一位置，误差 0；验收要求 ≤1 段）；
//   3) 找不到 → 落到期望章节的章首，并在 note 里写明原因，由调用方落日志留痕。
//
// 版本口径：structureVersion = 0 表示"旧记录，无版本信息"（本模型落地前的全部
// 记录）。0 不参与"版本不同"判定——旧记录交给宿主既有的三级降级（指纹→比例→
// 像素），保证升级本模型不改变任何现有用户的位置恢复观感。
// ============================================================================
#include <cstdint>
#include <string>

namespace bookpos {

struct Position {
    uint64_t bookHash = 0;          // 书内容 hash（同一本书才可比；0 = 未知）
    uint32_t structureVersion = 0;  // 记录时的分块/章节识别口径版本（0 = 旧记录）
    int spine = 0;                  // 记录时的章节序号
    int spineCount = 0;             // 记录时的章节总数（定"附近"的尺度；0 = 未知）
    int64_t chapterOffset = -1;     // 章内纯文本字符偏移（<0 = 未记录）
    float ratio = -1.0f;            // 章内比例 0..1（旁证；<0 = 无）
    std::string context;            // 上下文指纹：定位点附近的纯文本窗口（可空）
};

// 章节纯文本来源：Book 层适配器与单元测试夹具实现同一接口。
class IChapterText {
public:
    virtual ~IChapterText() = default;
    virtual int chapter_count() const = 0;
    virtual std::string chapter_plain(int spine) const = 0;
};

struct Limits {
    int window = 4;         // 首轮搜索范围：期望章节 ±window
    int maxWindow = 32;     // 两轮不成后放大到的上限
    size_t minContext = 8;  // 上下文短于此不参与找回（太短必然误命中）
};

struct Resolved {
    int spine = 0;
    int64_t chapterOffset = 0;   // 章内纯文本字符偏移（调用方可折算成比例）
    bool migrated = false;       // 是否走了跨结构版本迁移
    bool located = true;         // 迁移后是否真的找回（false = 落到章首）
    std::string note;            // 留痕文本：失败原因；成功时为空
};

// previous.context 为空 / 过短 / 未命中时不会瞎猜，一律落章首并给 note。
Resolved resolve(const Position& previous, const IChapterText& text,
                 uint32_t currentVersion, const Limits& limits = {});

} // namespace bookpos
