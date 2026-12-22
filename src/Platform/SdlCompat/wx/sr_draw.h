// SdlCompat 绘制层：wxDC 家族 / wxGraphicsContext / 图像编码 / 字体度量。
#pragma once
#ifndef SR_SDLCOMPAT_DRAW_H
#define SR_SDLCOMPAT_DRAW_H

#include "sr_base.h"
#include "sr_window.h"
#include "../SdlCompatSoft.h"

enum {
    wxODDEVEN_RULE = 1,
    wxWINDING_RULE = 2,
};

// ---------------------------------------------------------------------------
// wxGraphicsPath / wxGraphicsContext
// ---------------------------------------------------------------------------
class wxGraphicsPath {
public:
    struct Data;
    std::shared_ptr<Data> d_;
    wxGraphicsPath();
    void MoveToPoint(double x, double y);
    void AddLineToPoint(double x, double y);
    void CloseSubpath();
};

class wxMemoryDC;
class wxWindowDC;
class wxPrinterDC;

class wxGraphicsContext {
public:
    struct Impl;
    Impl* impl_ = nullptr;
    wxGraphicsContext();
    virtual ~wxGraphicsContext();
    static wxGraphicsContext* Create(const wxMemoryDC& dc);
    static wxGraphicsContext* Create(const wxWindowDC& dc);
    static wxGraphicsContext* Create(const wxPrinterDC& dc);
    void Flush();
    void SetPen(const wxPen& pen);
    void SetBrush(const wxBrush& brush);
    void DrawRectangle(double x, double y, double w, double h);
    void DrawRoundedRectangle(double x, double y, double w, double h, double radius);
    void DrawEllipse(double x, double y, double w, double h);
    void DrawLine(double x1, double y1, double x2, double y2);
    wxGraphicsPath CreatePath();
    void StrokePath(const wxGraphicsPath& path);
    void FillPath(const wxGraphicsPath& path);
};

// ---------------------------------------------------------------------------
// wxDC
// ---------------------------------------------------------------------------
class wxDC {
public:
    struct Data;
    Data* d_ = nullptr;

    wxDC();
    virtual ~wxDC();

    void SetPen(const wxPen& pen);
    void SetBrush(const wxBrush& brush);
    void SetFont(const wxFont& font);
    void SetTextForeground(const wxColour& c);
    void SetTextBackground(const wxColour& c);
    void SetBackground(const wxBrush& b);
    void SetBackgroundMode(int mode);
    void Clear();
    const wxPen& GetPen() const;
    const wxBrush& GetBrush() const;
    const wxFont& GetFont() const;
    const wxColour& GetTextForeground() const;
    const wxColour& GetTextBackground() const;

    void DrawRectangle(int x, int y, int w, int h);
    void DrawRectangle(const wxRect& r) { DrawRectangle(r.x, r.y, r.width, r.height); }
    void DrawRectangle(const wxPoint& p, const wxSize& s) { DrawRectangle(p.x, p.y, s.x, s.y); }
    void DrawRoundedRectangle(int x, int y, int w, int h, double radius);
    void DrawRoundedRectangle(const wxRect& r, double radius) { DrawRoundedRectangle(r.x, r.y, r.width, r.height, radius); }
    void DrawLine(int x1, int y1, int x2, int y2);
    void DrawLine(const wxPoint& a, const wxPoint& b) { DrawLine(a.x, a.y, b.x, b.y); }
    void DrawCircle(int x, int y, int radius);
    void DrawCircle(const wxPoint& c, int radius) { DrawCircle(c.x, c.y, radius); }
    void DrawEllipse(int x, int y, int w, int h);
    void DrawPolygon(int n, const wxPoint* pts, int fillStyle = wxODDEVEN_RULE);
    void DrawPolygon(size_t n, const wxPoint* pts, int xoffset, int yoffset, int fillStyle = wxODDEVEN_RULE);
    void DrawText(const wxString& text, int x, int y);
    void DrawText(const wxString& text, const wxPoint& p) { DrawText(text, p.x, p.y); }
    // 侧排文字（顺时针 90°）：(x,y) 为文字块左上角，长度向下。
    void DrawTextRot90(const wxString& text, int x, int y);
    void DrawBitmap(const wxBitmap& bmp, int x, int y, bool useMask = false);
    void DrawBitmap(const wxBitmap& bmp, const wxPoint& p) { DrawBitmap(bmp, p.x, p.y, false); }

    void SetClippingRegion(int x, int y, int w, int h);
    void SetClippingRegion(const wxRect& r) { SetClippingRegion(r.x, r.y, r.width, r.height); }
    void SetClippingRegion(const wxPoint& p, const wxSize& s) { SetClippingRegion(p.x, p.y, s.x, s.y); }
    void DestroyClippingRegion();

    wxSize GetTextExtent(const wxString& text) const;
    void GetTextExtent(const wxString& text, int* w, int* h) const;
    int GetCharHeight() const;
    int GetCharWidth() const;

    bool Blit(int xdest, int ydest, int w, int h, wxDC* source, int xsrc, int ysrc);
    bool Blit(const wxPoint& destPos, const wxSize& size, wxDC* source, const wxPoint& srcPos) {
        return Blit(destPos.x, destPos.y, size.x, size.y, source, srcPos.x, srcPos.y);
    }
};

class wxWindowDC : public wxDC {
public:
    explicit wxWindowDC(wxWindow* window);
protected:
    wxWindowDC() {}
};

class wxClientDC : public wxWindowDC {
public:
    explicit wxClientDC(wxWindow* window) : wxWindowDC(window) {}
};

class wxPaintDC : public wxWindowDC {
public:
    explicit wxPaintDC(wxWindow* window) : wxWindowDC(window) {}
};

class wxMemoryDC : public wxDC {
public:
    wxMemoryDC();
    explicit wxMemoryDC(wxBitmap& bmp);
    ~wxMemoryDC() override;
    void SelectObject(wxBitmap& bmp);
    void SelectObject(wxBitmap* bmp) { if (bmp) SelectObject(*bmp); }
    // 兼容层扩展（非 wx API）：位图按「DIP × scale」设备像素分配后，让后续绘制按
    // scale 放大落到这张位图上。离屏导出/取证在 ui_scale ≠ 100% 下必须调用它，
    // 否则位图是设备像素、绘制却是 DIP 1:1，导出图只有左上 1/scale 有内容。
    void SetContentScale(double scale);
protected:
    explicit wxMemoryDC(wxWindow* window);
    wxWindow* m_auto_window = nullptr;
};

class wxAutoBufferedPaintDC : public wxMemoryDC {
public:
    explicit wxAutoBufferedPaintDC(wxWindow* window);
    ~wxAutoBufferedPaintDC() override;
};

class wxScreenDC : public wxDC {
public:
    wxScreenDC();
    ~wxScreenDC() override;
};

class wxPrinterDC : public wxDC {
public:
    wxPrinterDC();
    ~wxPrinterDC() override;
};

// ---------------------------------------------------------------------------
// 系统设置
// ---------------------------------------------------------------------------
class wxSystemSettings {
public:
    static wxFont GetFont(int index);
    static int GetMetric(int index);
};
enum {
    wxSYS_DEFAULT_GUI_FONT_ = 0,
};

// 内部：绘制上下文（由 SdlCompatWindow.cpp 维护）
struct SrPaintCtx {
    SrSoftCanvas* canvas = nullptr;
    double scale = 1.0;
    int originX = 0;
    int originY = 0;
    wxWindow* window = nullptr; // 正在绘制的窗口（wxPaintDC 绑定判定）
};
namespace plat {
    SrPaintCtx* current_paint_ctx();
    wxDC* current_paint_dc();
} // namespace plat

#endif // SR_SDLCOMPAT_DRAW_H
