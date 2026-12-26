#ifndef PDF_DISPLAY_LIST_H
#define PDF_DISPLAY_LIST_H

// PDFDisplayList.h —— 内容流解释的产物（页面坐标 pt，y 向上）。
//
// 文本层与渲染共用同一份 DisplayList（方案 §5.1/§7.1）：
//   * PDFTextRun / PDFDisplayGlyph —— 文本抽取（M3）与字形渲染（M4）；
//   * PDFPathCommand —— 路径/填充/描边/裁剪（M4 渲染）；
//   * PDFImageDraw —— 图像 XObject（M4 解码后绘制）。

#include <cstdint>
#include <string>
#include <vector>

#include "PDFObject.h"

namespace pdfdoc {

struct PDFColor {
  float r = 0, g = 0, b = 0;
};

struct PDFDisplayGlyph {
  uint32_t code = 0;          // 原始字符码
  uint32_t unicode = 0xFFFD;  // 字符码→Unicode（ToUnicode / 回退）
  uint16_t gid = 0;           // 字形索引（M4）
  float x = 0, y = 0;         // 字形原点（页面坐标 pt，y 向上）
  float adv = 0;              // 沿书写方向的步进（页面坐标 pt）
  float size = 0;             // 字号（pt）
  float dir_x = 1, dir_y = 0; // 书写方向单位向量（页面坐标）
};

struct PDFTextRun {
  int font_id = 0;              // 字体对象号
  float size = 12.f;            // Tfs
  float trm[6] = {1, 0, 0, 1, 0, 0};   // 文字渲染矩阵（字形空间→页面）
  PDFColor fill_color;
  PDFColor stroke_color;
  uint8_t render_mode = 0;
  float alpha = 1.f;            // ExtGState /ca（非描边 alpha）
  bool vertical = false;
  std::vector<PDFDisplayGlyph> glyphs;
};

struct PDFPathCommand {
  std::vector<uint8_t> verbs;   // 0 m, 1 l, 2 c, 3 h
  std::vector<float> pts;       // x,y 对（与 verbs 对应：c 3 对，h 0 对）
  bool fill = false;
  bool stroke = false;
  bool even_odd = false;
  bool clip = false;
  bool clip_even_odd = false;
  float line_width = 1.f;
  float fill_alpha = 1.f;       // ExtGState /ca
  float stroke_alpha = 1.f;     // ExtGState /CA
  PDFColor fill_color;
  PDFColor stroke_color;
  std::vector<float> dash;      // 虚线数组（页面坐标长度）；空 = 实线
  float dash_phase = 0.f;
  uint8_t line_cap = 0;         // 0 平头 / 1 圆头 / 2 方头
  uint8_t line_join = 0;        // 0 斜接 / 1 圆角 / 2 斜切
  float miter_limit = 10.f;     // 斜接上限（相对半线宽）
};

struct PDFImageDraw {
  int xobject = 0;              // Image XObject 对象号（0 = 内联图像）
  float ctm[6] = {1, 0, 0, 1, 0, 0};
  // 内联图像（BI … ID … EI）：字典与未解码样本直接随绘制项携带
  bool inline_image = false;
  PDFValue inline_dict;
  std::vector<uint8_t> inline_data;
  float alpha = 1.f;            // ExtGState /ca
  PDFColor mask_color;          // /ImageMask 涂色（当前填充色）
};

// 渐变填充（sh）：轴（2）/ 径向（3）。ramp 为 256 级颜色查找表（解释时按 /Function 求得）。
struct PDFShadingDraw {
  int type = 2;
  float ctm[6] = {1, 0, 0, 1, 0, 0};
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // 轴/径向起点终点（渐变空间）
  float r0 = 0, r1 = 0;                  // 径向半径
  bool extend0 = false, extend1 = false;
  float alpha = 1.f;
  std::vector<PDFColor> ramp;
};

enum class PDFDrawKind : uint8_t { Text = 0, Path = 1, Image = 2, Shading = 3, Clip = 4 };

// 裁剪状态快照（Clip 绘制项）：生效的裁剪路径索引（指向 paths）与奇偶规则。
struct PDFClipDraw {
  std::vector<int> paths;
  std::vector<uint8_t> even_odd;
  std::vector<float> widths;  // 0 = 按路径形状裁剪；>0 = 按该线宽（页面单位）的描边区域裁剪
};

struct PDFDrawItem {
  PDFDrawKind kind = PDFDrawKind::Text;
  int index = -1;
};

struct PDFDisplayList {
  double width_pt = 612.0;       // CropBox 宽（未旋转）
  double height_pt = 792.0;
  int rotate = 0;
  std::vector<PDFTextRun> runs;
  std::vector<PDFPathCommand> paths;
  std::vector<PDFImageDraw> images;
  std::vector<PDFShadingDraw> shadings;
  std::vector<PDFClipDraw> clips;
  std::vector<PDFDrawItem> order;
};

}  // namespace pdfdoc

#endif  // PDF_DISPLAY_LIST_H
