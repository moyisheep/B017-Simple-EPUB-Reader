// T2：RarUnpack 独立单元测试（含 F4 回归）。
// 零第三方依赖（仅 core 静态库内的 rar_unpack.cpp），随 CTest 驱动。
//
// F4 回归：RAR5 copy_string 在首记录/新流起点 wpos<dist 时，旧实现经
// `(wpos+i-dist)&win_mask` 回绕读到窗口高位陈旧数据而未拒绝。修复后距离判定
// 收敛到 rarx::rar5_copy_distance_valid（dist<=wpos），本测试直接覆盖该谓词，
// 并对公共解包器喂畸形字节确认“干净失败、不崩溃”。
#include "../Book/RarUnpack.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
} // namespace

int main() {
    using rarx::rar5_copy_distance_valid;

    // ---- F4：距离合法性谓词 ----
    check(!rar5_copy_distance_valid(0, 0, 1024), "dist=0 rejected");
    check(!rar5_copy_distance_valid(0, 1, 1024), "F4: fresh stream wpos=0 dist=1 rejected (no wrap read)");
    check(!rar5_copy_distance_valid(3, 4, 1024), "F4: wpos<dist rejected (first record)");
    check(!rar5_copy_distance_valid(10, 2000, 1024), "dist>win_size rejected");
    check(!rar5_copy_distance_valid(100, 1025, 1024), "dist just over window rejected");
    check(rar5_copy_distance_valid(10, 10, 1024), "boundary dist==wpos accepted");
    check(rar5_copy_distance_valid(10, 5, 1024), "normal back-reference accepted");
    check(rar5_copy_distance_valid(100, 100, 1024), "dist==wpos after window filled accepted");
    check(rar5_copy_distance_valid(100000, 65536, 65536), "solid chain dist within window accepted");

    // ---- 公共解包器：畸形/截断输入必须干净返回 false，不得崩溃 ----
    {
        rarx::RarUnpacker u;
        rarx::UnpackParams p{};
        p.unpver = 50;
        p.method = 0;                 // store
        p.unpacked_size = 16;
        p.packed_size = 16;
        p.dict_size = 1 << 17;
        p.is_solid = false;
        check(u.init(p), "store params init ok");

        // 长度不符：store 要求 in_size==unpacked_size
        std::vector<uint8_t> bad(8, 0xAA);
        std::vector<uint8_t> out;
        check(!u.unpack(bad.data(), bad.size(), out), "truncated store entry rejected");

        // 未 init 直接 unpack
        rarx::RarUnpacker u2;
        std::vector<uint8_t> out2;
        check(!u2.unpack(nullptr, 0, out2), "unpack before init rejected");
    }

    // ---- 随机畸形压缩流（method=5 压缩，内容为垃圾）：不得崩溃 ----
    {
        rarx::RarUnpacker u;
        rarx::UnpackParams p{};
        p.unpver = 50;
        p.method = 5;
        p.unpacked_size = 4096;
        p.packed_size = 256;
        p.dict_size = 1 << 17;
        p.is_solid = false;
        if (u.init(p)) {
            std::vector<uint8_t> junk(256);
            for (size_t i = 0; i < junk.size(); ++i) junk[i] = static_cast<uint8_t>((i * 37 + 11) & 0xFF);
            std::vector<uint8_t> out;
            // 允许成功（极偶然）或干净失败，关键是不抛异常/不越界。
            (void)u.unpack(junk.data(), junk.size(), out);
            check(true, "garbage RAR5 compressed stream handled without crash");
        } else {
            check(true, "garbage stream init rejected cleanly");
        }
    }

    if (g_fail) { std::printf("test_rar_unpack: %d FAILED\n", g_fail); return 1; }
    std::printf("test_rar_unpack: %d checks passed\n", g_pass);
    return 0;
}
