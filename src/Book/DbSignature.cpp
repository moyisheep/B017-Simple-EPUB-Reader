// DbSignature.cpp — 见头文件说明。
//
// 实现要点：一律用文件句柄取长度（ifstream::seekg 走 fseek/ftell，拿的是句柄
// 里的真实长度），不用 std::filesystem::file_size——后者在 Windows 上读的是
// 目录项缓存，正在被 SQLite 写入的 -wal 可能读到滞后的长度。本层不引平台头。
#include "DbSignature.h"

#include <filesystem>
#include <fstream>
#include <string>

namespace dbsig {
namespace {

namespace fs = std::filesystem;

// 句柄长度；文件不存在返回 -1。
long long handle_size(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return -1;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    return size < 0 ? -1 : static_cast<long long>(size);
}

// 文件头前 n 字节（不足则按实际长度）；读失败返回 "none"。
std::string head_hex(const fs::path& path, std::size_t n)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return "none";
    std::string raw(n, '\0');
    in.read(&raw[0], static_cast<std::streamsize>(n));
    raw.resize(static_cast<std::size_t>(in.gcount()));
    static const char* const kHex = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(kHex[c >> 4]);
        out.push_back(kHex[c & 15]);
    }
    return out;
}

// 单个文件签名：句柄长度 + 头 16 字节（WAL 头含 salt，重置即变）。
std::string file_signature_one(const fs::path& path, std::size_t head_bytes)
{
    const long long size = handle_size(path);
    if (size < 0) return "none";
    return std::to_string(size) + ":" + head_hex(path, head_bytes);
}

} // namespace

std::string file_signature(const std::string& path8)
{
    if (path8.empty()) return "none";
    const fs::path base = fs::u8path(path8);
    // 主库：头 32 字节里偏移 24 起是文件变更计数器（checkpoint 后才变）。
    std::string out = file_signature_one(base, 32);
    // WAL：长度随每次提交增长，头部 salt 在 WAL 重置时变化。
    out += "|";
    out += file_signature_one(fs::u8path(path8 + "-wal"), 16);
    return out;
}

} // namespace dbsig
