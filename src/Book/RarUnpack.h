#ifndef RAR_UNPACK_H
#define RAR_UNPACK_H
#include <cstdint>
#include <string>
#include <vector>
namespace rarx {
struct UnpackParams {
    int      unpver;         // 解包算法版本：15/20/29（RAR4）、50（RAR5）；store 时可传 0
    uint8_t  method;         // 压缩方式：RAR4 0x30..0x35；RAR5 0..5；0x30/0 = store
    uint64_t unpacked_size;  // 条目解压后大小
    uint64_t packed_size;    // 条目压缩数据大小
    uint32_t dict_size;      // 字典大小字节值（按容器解析结果传入）
    bool     is_solid;       // 依赖前一条目窗口
};
class RarUnpacker {
public:
    RarUnpacker();
    ~RarUnpacker();
    RarUnpacker(const RarUnpacker&) = delete;
    RarUnpacker& operator=(const RarUnpacker&) = delete;
    bool init(const UnpackParams& p);   // 不支持/加密返回 false 并设置 error()
    bool unpack(const uint8_t* in, size_t in_size, std::vector<uint8_t>& out); // 整条目压缩数据入，解压结果出
    void begin_next_entry();            // solid 链下一条目前调用（保留窗口状态）
    const std::string& error() const;
private:
    struct Impl;                        // 实现细节（pimpl），对外接口与契约完全一致
    Impl* impl_;
};
} // namespace rarx
#endif
