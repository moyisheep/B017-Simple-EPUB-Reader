#ifndef PDF_PAGES_H
#define PDF_PAGES_H

// PDFPages.h —— Catalog 与页树：页数、页几何（继承属性）、按页取 /Page 字典（惰性）。
//
// 继承口径（§7.7.3）：MediaBox / CropBox / Rotate / Resources 自祖先 Pages 节点继承，
// 子节点有则覆盖。页树深度上限 64（环与畸形树的兜底）。

#include <memory>
#include <string>

#include "PDFDocument.h"
#include "PDFObject.h"

namespace pdfdoc {

class PDFResolver;

class PDFPages {
 public:
  bool init(PDFResolver& resolver, std::shared_ptr<const PDFValue> catalog, std::string* err);

  int count() const { return count_; }

  // 下标为 0 基页序（先序遍历叶子）。
  PDFPageSize page_size(int index);

  // 页对象字典（含继承前只到本页自己的字段；继承字段可经 page_inherited_* 取）。
  std::shared_ptr<const PDFValue> page_dict(int index);

  // 页的 /Resources（含祖先继承）。返回 nullptr 表示没有。
  std::shared_ptr<const PDFValue> page_resources(int index);

  std::shared_ptr<const PDFValue> catalog() const { return catalog_; }

  // 页对象号 → 页下标（找不到 -1）。用于 Outlines 的 /Dest 解析。
  int index_of_page_object(int objnum);

 private:
  bool find_page(int index, std::shared_ptr<const PDFValue>& page, int& rotate_out);

  PDFResolver* res_ = nullptr;
  std::shared_ptr<const PDFValue> catalog_;
  std::shared_ptr<const PDFValue> root_;
  int count_ = 0;
};

}  // namespace pdfdoc

#endif  // PDF_PAGES_H
