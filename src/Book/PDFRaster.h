#ifndef PDF_RASTER_H
#define PDF_RASTER_H

// PDFRaster.h —— 扫描线抗锯齿光栅化（M4）：填充（非零/奇偶）、描边（四边形近似）、
// 裁剪（矩形 bbox）、RGBA8 输出。所有坐标均为设备像素（band 局部，y 向下）。
//
// 覆盖算法：每个像素行取 4 条子扫描线，解析求交后按覆盖长度累加；确定、单线程。

#include <cstdint>
#include <vector>

#include "PDFDisplayList.h"

namespace pdfdoc {

struct PDFSubpath {
  std::vector<float> pts;  // x,y 对（设备坐标）
  bool closed = false;
};

std::vector<PDFSubpath> pdf_flatten_path(const PDFPathCommand& pc);

class PDFRaster {
 public:
  PDFRaster(int width, int height);

  void clear(const PDFColor& c = PDFColor{1.f, 1.f, 1.f});

  // 裁剪：设备坐标矩形（被后续绘制逻辑裁剪到交叠区域）。
  void set_clip_box(float x0, float y0, float x1, float y1);
  // 裁剪：任意路径（W/W* n）。光栅化为覆盖率掩码并与已有裁剪取交集；最多保留 4 层。
  void set_clip_path(const std::vector<PDFSubpath>& subpaths, bool even_odd);
  // 裁剪：路径的描边区域（图案描边用）。按平头四边形近似，段数上限 4096。
  void set_clip_stroke(const std::vector<PDFSubpath>& subpaths, float width);
  void clear_clip() {
    has_clip_ = false;
    clip_masks_.clear();
  }
  // 清掉当前裁剪状态（供 Clip 绘制项按快照重建）。
  void reset_clips() {
    has_clip_ = false;
    clip_masks_.clear();
  }

  void fill_subpaths(const std::vector<PDFSubpath>& subpaths, bool even_odd, const PDFColor& color,
                     float alpha = 1.f);
  void stroke_subpaths(const std::vector<PDFSubpath>& subpaths, float width, const PDFColor& color,
                       float alpha = 1.f, const std::vector<float>* dash = nullptr,
                       float dash_phase = 0.f, int cap = 0, int join = 0, float miter = 10.f);
  // 图像合成：按 src 的 alpha（再乘 alpha）SrcOver 混合到 (x,y)。
  void blend_pixel(int x, int y, const uint8_t* src, float alpha);

  const std::vector<uint8_t>& rgba() const { return rgba_; }
  std::vector<uint8_t>& rgba() { return rgba_; }
  int width() const { return w_; }
  int height() const { return h_; }

 private:
  float clip_cover(int x, int y) const;

  void composite(int x, int y, float cov, const PDFColor& c, float alpha);

  int w_ = 0, h_ = 0;
  std::vector<uint8_t> rgba_;
  bool has_clip_ = false;
  std::vector<std::vector<uint8_t>> clip_masks_;
  float clip_x0_ = 0, clip_y0_ = 0, clip_x1_ = 0, clip_y1_ = 0;
};

}  // namespace pdfdoc

#endif  // PDF_RASTER_H
