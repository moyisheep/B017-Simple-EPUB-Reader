// ImageViewer.h — 正文插图查看器（Slice A：覆盖查看 + 三档缩放 + 平移）
//
// 语义说明（判据都建立在这三条上）：
//   * 合成帧按**物理像素**分配（覆盖层客户区 DIP × 内容缩放比），
//     缩放比 scale = 物理 px / 源图 px；Actual 档 scale = 1.0，
//     即源图 1 像素 = 屏幕 1 物理像素（blit_scaled 走 Nearest、dst 为整数矩形）。
//   * 三档：Fit = min(1, min(view/img))（小图不放大）、Actual = 1.0、Double = 2.0；
//     换档以「视图中心（或指针）对应的源图像素」为锚，切换后那一点不动。
//   * 平移钳制：某一轴上图不大于视口时该轴固定居中（不抖）；否则
//     off ∈ [view − img, 0]，任何时刻不露空白。
//   * 手势（SIMP-38 裁定）：单击**不关闭**；拖动平移；双击在 Fit ⇄ Actual(100%) 之间
//     以指针为锚切换；Esc 是唯一的关闭手势（全屏覆盖层没有「图外」可点）。
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace imgview {

enum class Mode { Fit = 0, Actual = 1, Double = 2 };

// 打开查看器：rgba 必须是 w*h*4 straight-alpha 像素，函数接管所有权（移动语义）。
// parent 为覆盖层的父窗口（画布的父面板），矩形为覆盖层相对 parent 的客户区位置与尺寸。
// on_close 在查看器真正关闭后调用（宿主用它把焦点交还正文）。
bool open(std::vector<std::uint8_t> rgba, int w, int h, void* parent,
          int x, int y, int cw, int ch, std::function<void()> on_close = {});

void close();
bool visible();

void set_mode(Mode m);                                  // 以视图中心为锚换档
void set_mode_at(Mode m, int client_x, int client_y);   // 以指针为锚换档
void pan_by(int dx_dip, int dy_dip);                    // 拖动/方向键平移（客户区 DIP）
bool handle_key(int keycode);                           // Esc/+-/方向键；返回是否吃掉该键

// ---- 取证（测试钩子；无查看器时返回 false / 0）----
struct State {
    bool open = false;
    int mode = -1;
    double scale = 0.0;             // 物理 px / 源 px
    double dpr = 0.0;
    int view_w = 0, view_h = 0;     // 合成帧（物理 px）
    int client_w = 0, client_h = 0; // 覆盖层客户区（DIP）
    int img_w = 0, img_h = 0;
    int dst_x = 0, dst_y = 0, dst_w = 0, dst_h = 0;
    double src_x = 0.0, src_y = 0.0;
};
bool state(State& out);
bool save_png(const std::string& utf8_path);   // 合成帧（与屏幕同一帧）
bool has_focus();
// 从正文图片缓存取像素并打开（src 或 "base|src" 键；点击路径与测试钩子共用）。
bool open_from_cache(const std::string& src_key_or_src, std::function<void()> on_close = {});
// 覆盖层客户区尺寸（DIP），供测试把指针坐标换算进来。
int client_w();
int client_h();

}  // namespace imgview
