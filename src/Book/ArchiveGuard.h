#pragma once
// ---------------------------------------------------------------------------
// 归档条目安全闸（SIMP-18 S3）。
//
// 两层防线，彼此独立：
//   1) 名字闸（本文件）——条目名/引用里出现 `..` 路径段、绝对路径、盘符、UNC、
//      控制字符时，**在打开阶段**就不许进页表/清单。容器现在全部在内存里读
//      （miniz extract_to_heap），所以穿越暂时落不到磁盘；但名字一旦被接受，
//      它就会出现在页表/资源解析里，任何一次「顺手落盘」都会变成真越界。闸设
//      在入口，代价是零。
//   2) 资源闸（OnDemand.h 的 ArchiveExtractGate + 各容器单条目上限）——解压前
//      按中央目录声明尺寸预检，跨条目累计字节与压缩比兜底，防 zip 炸弹。
//
// 最近一次拒绝原因记在进程级槽里，供日志与测试取证；`SR_ARCHIVE_GUARD_OFF=1`
// 可以整体关掉名字闸和尺寸闸——它只服务于「把防护拿掉必须变红」的反向自证，
// 生产路径不设它。
// ---------------------------------------------------------------------------
#include "TextUtil.h"

#include <atomic>
#include <cstdlib>
#include <string>

namespace bookutil {

enum class ArchiveReject {
    None = 0,
    UnsafeName,       // `..` 段 / 绝对路径 / 盘符 / UNC / 控制字符
    OversizedEntry,   // 单条目声明解压尺寸超上限
    RatioBomb,        // 累计解压字节或累计压缩比超上限（zip 炸弹）
};

// P3-d（审阅第 1 轮）：热路径上不再每次 getenv——函数内 static 只取一次。
inline bool archive_guard_off()
{
    static const bool off = [] {
        const char* v = std::getenv("SR_ARCHIVE_GUARD_OFF");
        return v && *v && std::string(v) != "0";
    }();
    return off;
}

inline std::atomic<int>& archive_reject_slot()
{
    static std::atomic<int> slot{0};
    return slot;
}

inline void note_archive_reject(ArchiveReject why)
{
    archive_reject_slot().store(static_cast<int>(why));
}

inline ArchiveReject last_archive_reject()
{
    return static_cast<ArchiveReject>(archive_reject_slot().load());
}

inline void reset_archive_reject_for_test()
{
    archive_reject_slot().store(0);
}

// 单条目名字是否越界。按路径段判定（`a..b.png` 这类正常文件名不许误伤）。
// 判定前先做一次百分号解码，编码形态（%2e%2e%2f）不能绕过。
inline bool is_unsafe_archive_entry(const std::string& raw)
{
    if (raw.empty()) return true;
    const std::string name = url_decode(raw);
    if (name.empty()) return true;
    if (name[0] == '/' || name[0] == '\\') return true;                 // 绝对路径 / UNC
    if (name.size() >= 2 && name[1] == ':') return true;                // 盘符
    for (char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) return true;                         // 控制字符 / NUL
    }
    // 逐段查 `..`：`../../x`、`a/../../b`、`a\..\b` 都算越界。
    size_t i = 0;
    while (i <= name.size()) {
        size_t j = i;
        while (j < name.size() && name[j] != '/' && name[j] != '\\') ++j;
        if (j - i == 2 && name[i] == '.' && name[i + 1] == '.') return true;
        i = j + 1;
    }
    return false;
}

// 容器打开阶段统一走这一支：返回 true 表示「拒绝」，并把原因记进槽里。
inline bool archive_entry_blocked(const std::string& name)
{
    if (archive_guard_off()) return false;
    if (!is_unsafe_archive_entry(name)) return false;
    note_archive_reject(ArchiveReject::UnsafeName);
    return true;
}

// 声明尺寸 / 累计闸门拒绝时登记原因（名字闸与资源闸分开记，便于定位）。
inline void note_oversized_entry() { note_archive_reject(ArchiveReject::OversizedEntry); }
inline void note_ratio_bomb()      { note_archive_reject(ArchiveReject::RatioBomb); }

} // namespace bookutil
