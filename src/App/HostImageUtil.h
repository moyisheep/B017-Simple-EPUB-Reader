#pragma once
// ============================================================================
// host_image_util.h —— host 侧 RGBA 像素 → wxImage / RGB 缓冲共用助手（L8 + P2-1/P2-5）。
//
// 背景：悬停缩略图（nav_selection.cpp hover_image_el）与图片窗（dialogs.cpp
// show_image_dialog/decode_at）原先各自跑「全图 SetRGB 一遍 + 有 alpha 再 SetAlpha
// 第二遍」的双遍像素循环，且两处代码重复。本助手收敛为单遍直接写 wxImage 缓冲。
// on_paint 的后端 RGBA→RGB 去交错（P2-1）复用 rgba_to_rgb_into，并配合后端只增的
// pixel_sync_count() 做帧未变跳过。
// ============================================================================
#include <cstddef>
#include <cstdint>

#include <wx/image.h>

namespace host_image {

// P2-5/L8：RGBA8 交错缓冲 → wxImage。单遍同时写 RGB 与 Alpha（直接写底层缓冲，
// 避免逐像素 SetRGB/SetAlpha 的虚调用开销）。返回图像始终带 alpha 通道；全不透明
// 时 alpha=255，缩放/位图渲染与「无 alpha 通道」视觉等价。
// 入参 rgba 长度须 >= w*h*4；w/h<=0 或空指针时返回未初始化图像（调用方按 IsOk 判定）。
wxImage rgba_to_wx_image(const std::uint8_t* rgba, int w, int h);

// P2-1：RGBA8 交错 → 调用方预分配的 RGB8（3 字节/像素）缓冲，紧凑去交错。
// 供 on_paint 复用跨帧 paintImage 缓冲，避免每帧分配与重复索引开销。
void rgba_to_rgb_into(const std::uint8_t* rgba, int w, int h, unsigned char* rgb_dst);

// P2-1：后端像素缓冲相对上一帧是否发生变化（消费后端只增的 pixel_sync_count）。
// 纯函数，便于中性 CTest 断言；prev_size 用于尺寸变化兜底。
// cur_target/prev_target：pixel_sync_count 是「每个后端目标对象各自」的只增计数，
// host 侧的 last 状态必须与目标对象绑定——切换标签/重建目标后新目标的计数可能与
// 旧目标的历史值撞数，漏比目标指针会把“新目标刚画好的帧”误判为“未变化”，
// 呈现上一目标留下的陈旧 paintImage（表现为翻页/开书后正文停留在旧画面）。
bool paint_source_changed(bool have_prev, std::uint64_t prev_sync, std::size_t prev_size,
                          std::uint64_t cur_sync, std::size_t cur_size,
                          const void* prev_target = nullptr, const void* cur_target = nullptr);

} // namespace host_image
