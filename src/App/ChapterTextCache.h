// B4：进程级共享章节纯文本缓存（全书搜索复用）。
// key = Book 实例身份 + spine 下标；进程级字节预算 + LRU，多书并存按最近使用淘汰。
// 条目持 weak_ptr<Book>：Book 释放后条目自动视为未命中（杜绝地址复用串数据）。
#pragma once

#include <memory>
#include <string>

class Book;

namespace ui_portable {

std::shared_ptr<const std::string> chapter_text_cache_get(Book* book, int spine);
void chapter_text_cache_put(const std::shared_ptr<Book>& book, int spine,
                            std::shared_ptr<const std::string> text);

} // namespace ui_portable
