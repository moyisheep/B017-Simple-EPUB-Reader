#ifndef BOOK_FACTORY_H
#define BOOK_FACTORY_H

#include "Book.h"
#include <memory>
#include <string>

// 按扩展名（大小写不敏感）创建对应的 Book 实现。
// 统一入口：MainWindow 只与工厂交互，新增格式时仅扩展此处。
class BookFactory {
public:
    // 不支持/不存在该格式时返回 nullptr；路径为宽字符（UTF-16），见 Book.h load 注释
    static std::shared_ptr<Book> create(const std::wstring& path);

    // 打开对话框过滤器是否应包含该文件
    static bool is_supported(const std::wstring& path);
};

#endif // BOOK_FACTORY_H
