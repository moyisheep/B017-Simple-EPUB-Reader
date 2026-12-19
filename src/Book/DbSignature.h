// DbSignature.h — SQLite 库「是否变化」判据（WAL 感知）。
//
// 教训（SIMP-18 实测）：WAL 模式下提交只写 <db>-wal，主库文件的 size/mtime
// 在 checkpoint 之前完全不变；只用「主库 size + mtime + 头 32 字节」做缓存签名
// 会让统计最多滞后一个 checkpoint 周期（约 5 分钟）。
// 因此签名必须把 -wal / -shm 的 size+mtime 一起算进来。
//
// 纯标准库 + std::filesystem，不接触 sqlite 句柄，可在任意线程调用。
#pragma once

#include <string>

namespace dbsig {

// 主库 + 附属文件（-wal/-shm）的复合签名；不存在的文件记为 "none"。
// 任一份变化即返回不同字符串。path8 为 UTF-8 窄串。
std::string file_signature(const std::string& path8);

} // namespace dbsig
