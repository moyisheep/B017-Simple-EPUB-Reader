#ifndef BOOK_FACTORY_H
#define BOOK_FACTORY_H

#include "Book.h"
#include <cstddef>
#include <memory>
#include <string>

// 按扩展名（大小写不敏感）创建对应的 Book 实现。
// 统一入口：MainWindow 只与工厂交互，新增格式时仅扩展此处。
class BookFactory {
public:
    // 不支持/不存在该格式时返回 nullptr；路径为 UTF-8 窄串（见 Book.h load 注释）
    static std::shared_ptr<Book> create(const std::string& path);

    // 按 name_hint 的扩展名/魔数创建实现（**内存来源**）：全程不碰磁盘。
    // 用于模糊测试/安全回归——同一份样本不必落盘就能走真实的解析链路。
    // 只覆盖已支持内存来源的格式：TXT/MD/HTML/EPUB/CBZ/MOBI/CHM/PDF；
    // CBR（RAR 解码器吃连续缓冲）与 DjVu（归 SIMP-13）返回 nullptr，
    // 调用方必须回退到文件来源，不得静默丢掉覆盖。
    static std::shared_ptr<Book> create_memory(const std::string& name_hint,
                                               const std::uint8_t* data,
                                               std::size_t size);

    // 打开对话框过滤器是否应包含该文件
    static bool is_supported(const std::string& path);
};

#endif // BOOK_FACTORY_H
