#include "PdfBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "../Platform/CachePolicy.h"
#include "TextUtil.h"
#include "OnDemand.h"
#include "../Platform/Platform.h"
#include "../Platform/DynamicLib.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// ==================== 设计概览 ====================
//
// 1) pdfium 运行期动态加载：LoadLibraryExW(绝对全路径, LOAD_LIBRARY_SEARCH_*) +
//    GetProcAddress 解析全部 FPDF_* 函数指针，本文件自行 typedef，不引入 pdfium
//    头文件/导入库，链接期对 pdfium 零依赖。DLL 仅从 exe 同级目录或 exe 同级
//    third_party\pdfium\ 加载；不使用裸 DLL 名与相对 CWD 路径（DLL 劫持面）。
//    库初始化（FPDF_InitLibraryWithConfig）进程级一次，pdfium 不随 Book 释放
//    （其他 Book 实例可能仍在使用，FreeLibrary/DestroyLibrary 均不调用）。
//
// 2) 文档打开：真流式按需读（backing store 为 RandomAccessFile 句柄，不把整册
//    读入内存）。首选 FPDF_LoadCustomDocument（直接挂 FPDF_FILEACCESS 回调），
//    导出缺失时回退 fpdf_dataavail 通道（FPDFAvail_Create/IsDocAvail/GetDocument）；
//    IsDataAvail 恒真（本地盘文件完整可用），m_GetBlock 按 pdfium 请求偏移 seek/read。
//    最旧 DLL 两者都缺失时才回退 FPDF_LoadMemDocument（整册读入，仅降级路径）。
//
// 3) 页面服务（对齐 CBZBook 约定）：
//      spine = "#p1..#pN"
//      get_string("#pN")  → 单页 HTML（<img src="#img=N"> 适宽）
//      get_binary("#img=N")  → 第 N 页渲染 PNG（FPDF_RenderPageBitmap → BGRA
//                              → 内置 PNG 编码，LRU 缓存）
//      get_binary("#text=N") → 第 N 页 UTF-8 文本字节
//
// 4) 书签目录：FPDFBookmark_GetFirstChild/GetNextSibling 先序递归，
//    level = 嵌套深度；get_toc() 返回层级结构，package.toc 折叠为
//    OCFNavPoint 平铺序列（OCFNavPoint 无层级字段，顺序保留）。
//
// 5) 页文本：FPDFText_CountChars/GetText 取 UCS-2 → UTF-8，供上层搜索/划选
//    （Book 基类无文本方法，get_page_text 为 PDFBook 扩展接口）。
//
// 调试开关：设置环境变量 PDF_DEBUG=1 后，函数解析清单与加载/渲染过程
// 输出到 stderr 与平台调试通道（plat::debug_output）。

namespace {

// ---------- 调试开关（环境变量 PDF_DEBUG=1） ----------
bool pdf_dbg_on() {
    static const bool on = [] {
        const char* v = std::getenv("PDF_DEBUG");   // 与原 GetEnvironmentVariableA 等价（buf[0]!='0' 语义保留）
        return v && v[0] != '\0' && v[0] != '0' && std::strlen(v) < 8;
    }();
    return on;
}

void pdf_dbg(const char* fmt, ...) {
    if (!pdf_dbg_on()) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[pdfium] %s\n", buf);
    plat::debug_output(buf);
}

// ---------- 上限常量（对齐 CBZ/DjVu 的既有约定） ----------
// 整文件大小上限已按按需加载口径取消（原 PDF_MAX_FILE=2GB）：任意大小 PDF 均可
// 打开；pdfium 页面惰性渲染（get_string("#pN")/get_binary("#img=N")），页数上限保留。
constexpr int     PDF_MAX_PAGES        = 20000;                     // 页数上限
constexpr size_t  PDF_MAX_TOC          = 16384;                     // 书签条目上限
constexpr int     PDF_MAX_TOC_DEPTH    = 64;                        // 书签嵌套深度上限
constexpr double  PDF_RENDER_SCALE     = 2.0;                       // 默认渲染倍率（72dpi → 144dpi）
constexpr int     PDF_RENDER_MAX_DIM   = 1600;                      // 输出 PNG 最大边长（同 DjVu）
constexpr double  PDF_RENDER_MAX_PIXELS = 40.0e6;                   // 单页像素上限
constexpr size_t  PDF_IMG_CACHE_COUNT  = 12;                        // 页面 PNG 缓存条目上限

// 页面点尺寸 → 输出像素尺寸。**唯一口径**：page_rgba（解码）与 image_size_hint
// （布局取固有尺寸）都调这里。口径与旧 PNG 路径逐项一致（target=0 时 min(2x 原生, 1600)
// + 40MP 闸门），所以「去掉 PNG 往返」不改变显示分辨率。
void compute_page_dims(double page_w, double page_h, int target, int& width, int& height)
{
    width = 0;
    height = 0;
    const double native_long = std::max(page_w, page_h);
    if (native_long <= 0.0) return;
    const double wanted = target > 0
        ? std::min(static_cast<double>(target), static_cast<double>(PDF_RENDER_MAX_DIM))
        : std::min(static_cast<double>(PDF_RENDER_MAX_DIM), native_long * PDF_RENDER_SCALE);
    double sw = page_w * (wanted / native_long);
    double sh = page_h * (wanted / native_long);
    if (sw * sh > PDF_RENDER_MAX_PIXELS) {
        const double s = std::sqrt(PDF_RENDER_MAX_PIXELS / (sw * sh));
        sw *= s;
        sh *= s;
    }
    width = std::max(1, static_cast<int>(std::lround(sw)));
    height = std::max(1, static_cast<int>(std::lround(sh)));
}

// FPDF_RenderPageBitmap 渲染标志：渲染注释/链接边框（fpdfview.h FPDF_ANNOT）
constexpr int PDF_RENDER_FLAGS = 0x01;
// Q1：在 PDF_RENDER_FLAGS 基础上加 FPDF_REVERSE_BYTE_ORDER(0x10)，让 pdfium 直写
// RGBA 字节序（实测：不加该标志时 BGRx 位图读成 RGBA 会把红蓝互换）。
constexpr int PDF_RENDER_FLAGS_RGBA = PDF_RENDER_FLAGS | 0x10;

// fpdf_dataavail.h 的返回值常量（本文件不包含 pdfium 头，自行声明）
constexpr int PDF_DATA_ERROR = 0;
constexpr int PDF_DATA_NOTAVAIL = 1;
constexpr int PDF_DATA_AVAIL = 2;

// ==================== pdfium API 动态加载 ====================
//
// 句柄一律 void*，与公共头中的不透明指针一一对应；
// 全部函数指针在本文件自行 typedef，不引入 pdfium 头文件/导入库。

typedef void* FPDF_DOCUMENT;
typedef void* FPDF_PAGE;
typedef void* FPDF_TEXTPAGE;
typedef void* FPDF_BITMAP;
typedef void* FPDF_BOOKMARK;
typedef void* FPDF_ACTION;
typedef void* FPDF_DEST;
typedef void* FPDF_AVAIL;
typedef int   FPDF_BOOL;
typedef unsigned long FPDF_DWORD;   // 颜色 / 错误码

// FPDF_LIBRARY_CONFIG 的 version=2 前缀布局（见 fpdfview.h FPDF_LIBRARY_CONFIG_）：
// pdfium 按 version 只读前缀字段，后续字段不访问。
// FPDF_RenderPageBitmapWithMatrix 的几何结构（fpdfview.h FS_MATRIX / FS_RECTF 同布局）：
// 页坐标 y 向上、原点左下；设备位图 y 向下、原点左上 ⇒ FS_MATRIX 的 d 必须为负。
struct PDF_MATRIX {
    float a = 1.0f;
    float b = 0.0f;
    float c = 0.0f;
    float d = 1.0f;
    float e = 0.0f;
    float f = 0.0f;
};
struct PDF_RECTF {   // 设备坐标矩形：左、上、右、下（y 向下）
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
};

struct FPDF_LIB_CONFIG {
    int version;                    // = 2
    const char** m_pUserFontPaths;  // nullptr = 默认字体路径
    void* m_pIsolate;               // nullptr = pdfium 自建 isolate
    unsigned int m_v8EmbedderSlot;
};

// ---- fpdfview ----
typedef void (*FPDF_InitLibraryWithConfig_t)(const FPDF_LIB_CONFIG*);
typedef void (*FPDF_DestroyLibrary_t)(void);
typedef FPDF_DOCUMENT (*FPDF_LoadMemDocument_t)(const void* data, size_t size, const char* password);
typedef void (*FPDF_CloseDocument_t)(FPDF_DOCUMENT);
typedef int (*FPDF_GetPageCount_t)(FPDF_DOCUMENT);
typedef FPDF_PAGE (*FPDF_LoadPage_t)(FPDF_DOCUMENT, int);
typedef void (*FPDF_ClosePage_t)(FPDF_PAGE);
typedef double (*FPDF_GetPageWidth_t)(FPDF_PAGE);
typedef double (*FPDF_GetPageHeight_t)(FPDF_PAGE);
typedef void (*FPDF_RenderPageBitmap_t)(FPDF_BITMAP, FPDF_PAGE, int, int, int, int, int, int);
typedef void (*FPDF_RenderPageBitmapWithMatrix_t)(FPDF_BITMAP, FPDF_PAGE, const PDF_MATRIX*, const PDF_RECTF*, int);
typedef unsigned long (*FPDF_GetLastError_t)(void);
typedef FPDF_BOOL (*FPDF_GetFileVersion_t)(FPDF_DOCUMENT, int*);
typedef unsigned long (*FPDF_GetMetaText_t)(FPDF_DOCUMENT, const char*, void*, unsigned long);

// ---- fpdf_bitmap（BGRA 位图）----
typedef FPDF_BITMAP (*FPDFBitmap_Create_t)(int width, int height, int alpha);
typedef FPDF_BITMAP (*FPDFBitmap_CreateEx_t)(int width, int height, int format, void* first_scan, int stride);
typedef FPDF_BOOL (*FPDFBitmap_FillRect_t)(FPDF_BITMAP, int, int, int, int, FPDF_DWORD);
typedef void* (*FPDFBitmap_GetBuffer_t)(FPDF_BITMAP);
typedef int (*FPDFBitmap_GetStride_t)(FPDF_BITMAP);
typedef void (*FPDFBitmap_Destroy_t)(FPDF_BITMAP);

// ---- fpdf_doc（书签目录/目标）----
typedef FPDF_BOOKMARK (*FPDFBookmark_GetFirstChild_t)(FPDF_DOCUMENT, FPDF_BOOKMARK);
typedef FPDF_BOOKMARK (*FPDFBookmark_GetNextSibling_t)(FPDF_DOCUMENT, FPDF_BOOKMARK);
typedef unsigned long (*FPDFBookmark_GetTitle_t)(FPDF_BOOKMARK, void* buffer, unsigned long buflen);
typedef FPDF_DEST (*FPDFBookmark_GetDest_t)(FPDF_DOCUMENT, FPDF_BOOKMARK);
typedef FPDF_ACTION (*FPDFBookmark_GetAction_t)(FPDF_BOOKMARK);
typedef FPDF_DEST (*FPDFAction_GetDest_t)(FPDF_DOCUMENT, FPDF_ACTION);
typedef int (*FPDFDest_GetDestPageIndex_t)(FPDF_DOCUMENT, FPDF_DEST);

// ---- fpdf_text（页文本）----
typedef FPDF_TEXTPAGE (*FPDFText_LoadPage_t)(FPDF_PAGE);
typedef void (*FPDFText_ClosePage_t)(FPDF_TEXTPAGE);
typedef int (*FPDFText_CountChars_t)(FPDF_TEXTPAGE);
typedef int (*FPDFText_GetText_t)(FPDF_TEXTPAGE, int start_index, int count, unsigned short* result);

// ---- fpdf_dataavail（fpdfview.h FPDF_FILEACCESS / fpdf_dataavail.h FX_FILEAVAIL）----
// 布局与 pdfium 公共头中的结构完全一致（本文件不包含头文件，自行声明）。
struct PDF_FILEACCESS {
    unsigned long m_FileLen;    // 文件长度（字节）
    int (*m_GetBlock)(void* param, unsigned long position,
                      unsigned char* pBuf, unsigned long size);
    void* m_Param;              // 回传给 m_GetBlock 的首参
};
struct PDF_FILEAVAIL {
    int version;                // 必须 = 1
    FPDF_BOOL (*IsDataAvail)(PDF_FILEAVAIL* pThis, size_t offset, size_t size);
};

typedef FPDF_AVAIL (*FPDFAvail_Create_t)(PDF_FILEAVAIL* file_avail, PDF_FILEACCESS* file);
typedef void (*FPDFAvail_Destroy_t)(FPDF_AVAIL avail);
typedef int (*FPDFAvail_IsDocAvail_t)(FPDF_AVAIL avail, void* hints);  // hints 可为 nullptr
typedef FPDF_DOCUMENT (*FPDFAvail_GetDocument_t)(FPDF_AVAIL avail, const char* password);
typedef FPDF_DOCUMENT (*FPDF_LoadCustomDocument_t)(PDF_FILEACCESS* file, const char* password);

// 函数集合（进程级单例，见 pdfium_api()）
struct PdfiumApi {
    plat::DynamicLib dll;          // 运行期动态库句柄（平台分支收敛于 plat::DynamicLib）
    std::string err;               // 加载失败原因（UTF-8）
    bool ok = false;               // 必需组全部就绪

    // fpdfview
    FPDF_InitLibraryWithConfig_t InitLibraryWithConfig = nullptr;
    FPDF_DestroyLibrary_t        DestroyLibrary = nullptr;   // 解析备用，从不调用
    FPDF_LoadMemDocument_t       LoadMemDocument = nullptr;
    FPDF_LoadCustomDocument_t    LoadCustomDocument = nullptr;
    FPDF_CloseDocument_t         CloseDocument = nullptr;
    FPDF_GetPageCount_t          GetPageCount = nullptr;
    FPDF_LoadPage_t              LoadPage = nullptr;
    FPDF_ClosePage_t             ClosePage = nullptr;
    FPDF_GetPageWidth_t          GetPageWidth = nullptr;
    FPDF_GetPageHeight_t         GetPageHeight = nullptr;
    FPDF_RenderPageBitmap_t      RenderPageBitmap = nullptr;
    FPDF_RenderPageBitmapWithMatrix_t RenderPageBitmapWithMatrix = nullptr;
    FPDF_GetLastError_t          GetLastError = nullptr;
    FPDF_GetFileVersion_t        GetFileVersion = nullptr;   // 可选：缺失则降级
    FPDF_GetMetaText_t           GetMetaText = nullptr;      // 可选：缺失则降级
    // fpdf_bitmap
    FPDFBitmap_Create_t          Bitmap_Create = nullptr;
    FPDFBitmap_CreateEx_t        Bitmap_CreateEx = nullptr;
    FPDFBitmap_FillRect_t        Bitmap_FillRect = nullptr;
    FPDFBitmap_GetBuffer_t       Bitmap_GetBuffer = nullptr;
    FPDFBitmap_GetStride_t       Bitmap_GetStride = nullptr;
    FPDFBitmap_Destroy_t         Bitmap_Destroy = nullptr;
    // fpdf_doc
    FPDFBookmark_GetFirstChild_t  Bookmark_GetFirstChild = nullptr;
    FPDFBookmark_GetNextSibling_t Bookmark_GetNextSibling = nullptr;
    FPDFBookmark_GetTitle_t       Bookmark_GetTitle = nullptr;
    FPDFBookmark_GetDest_t        Bookmark_GetDest = nullptr;
    FPDFBookmark_GetAction_t      Bookmark_GetAction = nullptr; // 可选回退
    FPDFAction_GetDest_t          Action_GetDest = nullptr;     // 可选回退
    FPDFDest_GetDestPageIndex_t   Dest_GetDestPageIndex = nullptr;
    // fpdf_text
    FPDFText_LoadPage_t          Text_LoadPage = nullptr;
    FPDFText_ClosePage_t         Text_ClosePage = nullptr;
    FPDFText_CountChars_t        Text_CountChars = nullptr;
    FPDFText_GetText_t           Text_GetText = nullptr;
    // fpdf_dataavail
    FPDFAvail_Create_t           Avail_Create = nullptr;
    FPDFAvail_Destroy_t          Avail_Destroy = nullptr;
    FPDFAvail_IsDocAvail_t       Avail_IsDocAvail = nullptr;
    FPDFAvail_GetDocument_t      Avail_GetDocument = nullptr;

    // 能力组（缺失时功能降级，不影响 load 成败）
    bool has_meta = false;         // 文档元数据（Title/Author）
    bool has_version = false;      // PDF 文件版本
    bool has_toc = false;          // 书签目录主路径
    bool has_toc_fallback = false; // 书签目标页 GetAction→GetDest 回退
    bool has_text = false;         // 页文本提取
    bool has_dataavail = false;    // dataavail 打开通道
    bool has_custom = false;       // FPDF_LoadCustomDocument 直挂回调通道
    bool has_matrix_render = false; // Q1：WithMatrix + Bitmap_CreateEx（1:1 精确目标尺寸/分带）
};

// 加载 DLL 并解析全部函数指针（仅在 call_once 内执行一次）
void load_pdfium(PdfiumApi& api) {
    // 安全加载：只从「exe 所在目录」及其 third_party/pdfium 子目录按绝对全路径加载
    // （平台分支与搜索标志收敛于 plat::DynamicLib::open_pdfium）；不用裸库名或相对
    // CWD 路径，避免同名库劫持。
    if (!api.dll.open_pdfium(plat::exe_dir())) {
        api.err = "未找到 pdfium 库（third_party/pdfium/）";
        pdf_dbg("%s (%s)", api.err.c_str(), api.dll.last_error().c_str());
        return;
    }

    // 2) 解析函数指针（PDF_DEBUG=1 时逐个打印清单）
    auto proc = [&api](const char* name) -> void* {
        void* p = api.dll.symbol(name);
        pdf_dbg("%-32s %s", name, p ? "resolved" : "MISSING");
        return p;
    };

    api.InitLibraryWithConfig = (FPDF_InitLibraryWithConfig_t)proc("FPDF_InitLibraryWithConfig");
    api.DestroyLibrary        = (FPDF_DestroyLibrary_t)proc("FPDF_DestroyLibrary");
    api.LoadMemDocument       = (FPDF_LoadMemDocument_t)proc("FPDF_LoadMemDocument");
    api.LoadCustomDocument   = (FPDF_LoadCustomDocument_t)proc("FPDF_LoadCustomDocument");
    api.CloseDocument         = (FPDF_CloseDocument_t)proc("FPDF_CloseDocument");
    api.GetPageCount          = (FPDF_GetPageCount_t)proc("FPDF_GetPageCount");
    api.LoadPage              = (FPDF_LoadPage_t)proc("FPDF_LoadPage");
    api.ClosePage             = (FPDF_ClosePage_t)proc("FPDF_ClosePage");
    api.GetPageWidth          = (FPDF_GetPageWidth_t)proc("FPDF_GetPageWidth");
    api.GetPageHeight         = (FPDF_GetPageHeight_t)proc("FPDF_GetPageHeight");
    api.RenderPageBitmap      = (FPDF_RenderPageBitmap_t)proc("FPDF_RenderPageBitmap");
    api.RenderPageBitmapWithMatrix =
        (FPDF_RenderPageBitmapWithMatrix_t)proc("FPDF_RenderPageBitmapWithMatrix");
    api.GetLastError          = (FPDF_GetLastError_t)proc("FPDF_GetLastError");
    api.GetFileVersion        = (FPDF_GetFileVersion_t)proc("FPDF_GetFileVersion");
    api.GetMetaText           = (FPDF_GetMetaText_t)proc("FPDF_GetMetaText");
    api.Bitmap_Create         = (FPDFBitmap_Create_t)proc("FPDFBitmap_Create");
    api.Bitmap_CreateEx       = (FPDFBitmap_CreateEx_t)proc("FPDFBitmap_CreateEx");
    api.Bitmap_FillRect       = (FPDFBitmap_FillRect_t)proc("FPDFBitmap_FillRect");
    api.Bitmap_GetBuffer      = (FPDFBitmap_GetBuffer_t)proc("FPDFBitmap_GetBuffer");
    api.Bitmap_GetStride      = (FPDFBitmap_GetStride_t)proc("FPDFBitmap_GetStride");
    api.Bitmap_Destroy        = (FPDFBitmap_Destroy_t)proc("FPDFBitmap_Destroy");
    api.Bookmark_GetFirstChild  = (FPDFBookmark_GetFirstChild_t)proc("FPDFBookmark_GetFirstChild");
    api.Bookmark_GetNextSibling = (FPDFBookmark_GetNextSibling_t)proc("FPDFBookmark_GetNextSibling");
    api.Bookmark_GetTitle       = (FPDFBookmark_GetTitle_t)proc("FPDFBookmark_GetTitle");
    api.Bookmark_GetDest        = (FPDFBookmark_GetDest_t)proc("FPDFBookmark_GetDest");
    api.Bookmark_GetAction      = (FPDFBookmark_GetAction_t)proc("FPDFBookmark_GetAction");
    api.Action_GetDest          = (FPDFAction_GetDest_t)proc("FPDFAction_GetDest");
    api.Dest_GetDestPageIndex   = (FPDFDest_GetDestPageIndex_t)proc("FPDFDest_GetDestPageIndex");
    api.Text_LoadPage     = (FPDFText_LoadPage_t)proc("FPDFText_LoadPage");
    api.Text_ClosePage    = (FPDFText_ClosePage_t)proc("FPDFText_ClosePage");
    api.Text_CountChars   = (FPDFText_CountChars_t)proc("FPDFText_CountChars");
    api.Text_GetText      = (FPDFText_GetText_t)proc("FPDFText_GetText");
    api.Avail_Create      = (FPDFAvail_Create_t)proc("FPDFAvail_Create");
    api.Avail_Destroy     = (FPDFAvail_Destroy_t)proc("FPDFAvail_Destroy");
    api.Avail_IsDocAvail  = (FPDFAvail_IsDocAvail_t)proc("FPDFAvail_IsDocAvail");
    api.Avail_GetDocument = (FPDFAvail_GetDocument_t)proc("FPDFAvail_GetDocument");

    // 3) 必需组检查：初始化/打开/页数/页面/渲染/位图缺一不可
    const char* missing = nullptr;
    if (!api.InitLibraryWithConfig)  missing = "FPDF_InitLibraryWithConfig";
    else if (!api.LoadMemDocument)   missing = "FPDF_LoadMemDocument";
    else if (!api.CloseDocument)     missing = "FPDF_CloseDocument";
    else if (!api.GetPageCount)      missing = "FPDF_GetPageCount";
    else if (!api.LoadPage)          missing = "FPDF_LoadPage";
    else if (!api.ClosePage)         missing = "FPDF_ClosePage";
    else if (!api.GetPageWidth)      missing = "FPDF_GetPageWidth";
    else if (!api.GetPageHeight)     missing = "FPDF_GetPageHeight";
    else if (!api.RenderPageBitmap)  missing = "FPDF_RenderPageBitmap";
    else if (!api.GetLastError)      missing = "FPDF_GetLastError";
    else if (!api.Bitmap_Create)     missing = "FPDFBitmap_Create";
    else if (!api.Bitmap_FillRect)   missing = "FPDFBitmap_FillRect";
    else if (!api.Bitmap_GetBuffer)  missing = "FPDFBitmap_GetBuffer";
    else if (!api.Bitmap_GetStride)  missing = "FPDFBitmap_GetStride";
    else if (!api.Bitmap_Destroy)    missing = "FPDFBitmap_Destroy";
    if (missing) {
        api.err = std::string("pdfium.dll 缺少必需导出函数：") + missing;
        pdf_dbg("%s", api.err.c_str());
        return;
    }

    // 4) 能力组（缺失时降级：无目录/无文本/无元数据，仍可加载渲染）
    api.has_meta = api.GetMetaText != nullptr;
    api.has_version = api.GetFileVersion != nullptr;
    api.has_toc = api.Bookmark_GetFirstChild && api.Bookmark_GetNextSibling &&
                  api.Bookmark_GetTitle && api.Bookmark_GetDest &&
                  api.Dest_GetDestPageIndex;
    api.has_toc_fallback = api.Bookmark_GetAction && api.Action_GetDest;
    api.has_text = api.Text_LoadPage && api.Text_ClosePage &&
                   api.Text_CountChars && api.Text_GetText;
    api.has_dataavail = api.Avail_Create && api.Avail_Destroy &&
                        api.Avail_IsDocAvail && api.Avail_GetDocument;
    api.has_custom = api.LoadCustomDocument != nullptr;
    api.has_matrix_render = api.RenderPageBitmapWithMatrix != nullptr && api.Bitmap_CreateEx != nullptr;

    // 5) 库初始化（进程级一次；对应库销毁 FPDF_DestroyLibrary 永不调用）
    FPDF_LIB_CONFIG cfg{};
    cfg.version = 2;                 // 无自定义字体路径，pdfium 自建 isolate
    api.InitLibraryWithConfig(&cfg);
    api.ok = true;
    pdf_dbg("pdfium init ok (config v2)  toc=%d text=%d meta=%d version=%d dataavail=%d",
            api.has_toc ? 1 : 0, api.has_text ? 1 : 0, api.has_meta ? 1 : 0,
            api.has_version ? 1 : 0, api.has_dataavail ? 1 : 0);
}

// 进程级单例：只加载一次、只初始化一次
const PdfiumApi& pdfium_api() {
    static PdfiumApi api;
    static std::once_flag flag;
    std::call_once(flag, [] { load_pdfium(api); });
    return api;
}

// FPDF_GetLastError 错误码含义（fpdfview.h FPDF_ERR_*）
const char* pdf_err_text(unsigned long e) {
    switch (e) {
    case 0: return "成功";
    case 1: return "未知错误";
    case 2: return "文件错误（无法读取）";
    case 3: return "格式错误（不是合法 PDF）";
    case 4: return "口令错误（加密文档）";
    case 5: return "安全策略不支持";
    case 6: return "页错误";
    default: return "未知错误码";
    }
}

// ---------- 文件句柄流式回调 ----------

// m_GetBlock：按 pdfium 请求的偏移从句柄按需 seek/read（背衬为磁盘文件，不常驻整册）。
int raf_get_block(void* param, unsigned long position, unsigned char* pBuf, unsigned long size) {
    const bookutil::RandomAccessFile* raf =
        static_cast<const bookutil::RandomAccessFile*>(param);
    if (!raf || !pBuf) return 0;
    return raf->read_at(static_cast<uint64_t>(position), pBuf, static_cast<size_t>(size)) ? 1 : 0;
}

// IsDataAvail：本地盘文件完整可读，任意区段恒可用。
FPDF_BOOL raf_data_avail(PDF_FILEAVAIL* /*pThis*/, size_t /*offset*/, size_t /*size*/) {
    return 1;
}

// ---------- UTF-16LE → UTF-8 ----------
// GetMetaText / FPDFBookmark_GetTitle / FPDFText_GetText 返回的都是 UTF-16LE。
// 码元拆装收敛在 plat::utf16_bytes_to_utf8，Book 侧不接触平台宽字符类型。
std::string utf16le_to_utf8(const void* buf, size_t bytes) {
    if (!buf || bytes < 2) return {};
    const auto* p = static_cast<const unsigned char*>(buf);
    size_t units = bytes / 2;
    while (units > 0 && p[(units - 1) * 2] == 0 && p[(units - 1) * 2 + 1] == 0) --units;
    if (units == 0) return {};
    return plat::utf16_bytes_to_utf8(p, units * 2, false);
}

// ---------- 内置 PNG 编码器 ----------
//
// BGRA 像素 → PNG（RGBA/8bit/无隔行）。压缩层使用 zlib 的 stored（无压缩）
// deflate 块：结果合法且实现极小，不引入 zlib 等第三方代码；页面位图内容
// 复杂，stored 块仅损失文件体积（约 4B/像素），后续可换外接编码方案。

struct PngCrcTable {
    uint32_t v[256];
    constexpr PngCrcTable() : v{} {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            v[i] = c;
        }
    }
};
constexpr PngCrcTable kPngCrc{};

uint32_t png_crc32(const uint8_t* d, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i)
        c = kPngCrc.v[(c ^ d[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

uint32_t png_adler32(const uint8_t* d, size_t n) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; ++i) {
        a = (a + d[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void png_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void be32_at(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

// 一个 PNG chunk：长度 + 类型 + 数据 + CRC32
void png_chunk(std::vector<uint8_t>& out, const char* type, const uint8_t* data, size_t n) {
    png_be32(out, static_cast<uint32_t>(n));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    if (data && n) out.insert(out.end(), data, data + n);
    png_be32(out, png_crc32(out.data() + start, n + 4));
}

// BGRA（w*h*4）→ PNG 字节
bool png_encode(int w, int h, const uint8_t* bgra, std::vector<uint8_t>& out) {
    if (w <= 0 || h <= 0 || !bgra) return false;
    const size_t row = static_cast<size_t>(w) * 4;
    const size_t raw = row * static_cast<size_t>(h) + static_cast<size_t>(h); // 每行 1 字节过滤头（0 = None）

    // 扫描线：BGRA → RGBA，行首过滤字节 0
    std::vector<uint8_t> raw_data(raw);
    uint8_t* dst = raw_data.data();
    for (int y = 0; y < h; ++y) {
        *dst++ = 0;
        const uint8_t* src = bgra + row * static_cast<size_t>(y);
        for (int x = 0; x < w; ++x) {
            dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0]; dst[3] = src[3];
            dst += 4; src += 4;
        }
    }

    out.clear();
    out.reserve(raw + (raw / 65535 + 2) * 5 + 64);
    const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    out.insert(out.end(), sig, sig + 8);

    // IHDR：宽、高、位深 8、色型 6（RGBA）、压缩 0、过滤 0、隔行 0
    uint8_t ihdr[13] = {};
    be32_at(ihdr, static_cast<uint32_t>(w));
    be32_at(ihdr + 4, static_cast<uint32_t>(h));
    ihdr[8] = 8; ihdr[9] = 6;
    png_chunk(out, "IHDR", ihdr, 13);

    // zlib 流：头（0x78 0x01）+ stored deflate 块（每块 ≤ 65535B）+ adler32
    std::vector<uint8_t> z;
    z.reserve(raw + (raw / 65535 + 2) * 5 + 8);
    z.push_back(0x78); z.push_back(0x01);
    size_t pos = 0;
    if (raw == 0) {   // 空数据：单个 final 空 stored 块
        const uint8_t empty[] = { 0x01, 0x00, 0x00, 0xFF, 0xFF };
        z.insert(z.end(), empty, empty + 5);
    }
    while (pos < raw) {
        const size_t len = std::min<size_t>(65535, raw - pos);
        const bool last = (pos + len == raw);
        z.push_back(last ? 0x01 : 0x00);
        z.push_back(static_cast<uint8_t>(len & 0xFF));
        z.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        z.push_back(static_cast<uint8_t>(~len & 0xFF));
        z.push_back(static_cast<uint8_t>((~len >> 8) & 0xFF));
        z.insert(z.end(), raw_data.data() + pos, raw_data.data() + pos + len);
        pos += len;
    }
    png_be32(z, png_adler32(raw_data.data(), raw));

    png_chunk(out, "IDAT", z.data(), z.size());
    png_chunk(out, "IEND", nullptr, 0);
    return true;
}

// ---------- 书签目录递归展开 ----------

// 书签标题（UTF-16LE → UTF-8）
std::string bookmark_title_utf8(const PdfiumApi& api, FPDF_BOOKMARK bm) {
    if (!bm) return {};
    const unsigned long need = api.Bookmark_GetTitle(bm, nullptr, 0);
    if (need == 0) return {};
    std::vector<uint8_t> buf(need);
    const unsigned long got = api.Bookmark_GetTitle(bm, buf.data(), need);
    return utf16le_to_utf8(buf.data(), got ? got : need);
}

// 文档元数据（GetMetaText 双次调用模式：先取长度，再取缓冲；UTF-16LE 含 NUL）
std::string meta_text_utf8_checked(const PdfiumApi& api, FPDF_DOCUMENT doc, const char* tag) {
    const unsigned long need = api.GetMetaText(doc, tag, nullptr, 0);
    if (need < 2 || need > 65536) return {};   // 空/异常长度一律视为无元数据
    std::vector<uint8_t> buf(need);
    const unsigned long got = api.GetMetaText(doc, tag, buf.data(), need);
    return utf16le_to_utf8(buf.data(), got ? got : need);
}

// 先序递归：child → 逐兄弟；层级 = 嵌套深度；条目数/深度设上限防病态文件。
// B3：直接产出 OCFNavPoint（order=深度），不再保留 PdfTocItem 副本。
void walk_bookmarks(const PdfiumApi& api, FPDF_DOCUMENT doc, FPDF_BOOKMARK node,
                    int level, std::vector<OCFNavPoint>& out) {
    while (node) {
        if (out.size() >= PDF_MAX_TOC || level > PDF_MAX_TOC_DEPTH) return;
        int page = -1;
        FPDF_DEST dest = api.Bookmark_GetDest(doc, node);
        if (!dest && api.has_toc_fallback) {
            const FPDF_ACTION act = api.Bookmark_GetAction(node);
            if (act) dest = api.Action_GetDest(doc, act);
        }
        if (dest) {
            page = api.Dest_GetDestPageIndex(doc, dest);
            if (page < 0) page = -1;
        }
        OCFNavPoint item;
        item.label = bookmark_title_utf8(api, node);
        // href 指向目标页（无有效目标时落到第 1 页，与 CBZ 的 toc 兜底一致）
        item.href = (page >= 0)
            ? ("#p" + std::to_string(page + 1)) : "#p1";
        item.order = level;
        out.push_back(std::move(item));

        const FPDF_BOOKMARK child = api.Bookmark_GetFirstChild(doc, node);
        if (child) walk_bookmarks(api, doc, child, level + 1, out);
        node = api.Bookmark_GetNextSibling(doc, node);
    }
}

} // anonymous namespace

// ==================== Impl ====================

struct PDFBook::Impl {
    std::string book_path;
    std::string current_dir;
    std::string title;
    std::string author;
    std::string last_error;
    LoadErrorKind error_kind = LoadErrorKind::None;   // B6：类别（UI 文案分派）
    int file_version = 0;

    bookutil::RandomAccessFile file;   // 磁盘句柄背衬（按需 seek/read，不常驻整册）
    // 最旧 DLL 无回调通道时的降级背衬：仅 mem 通道使用，随 doc 存活，close_doc 释放。
    std::vector<uint8_t> mem_doc_keepalive;
    // 内存来源走 LoadMemDocument 时持有调用方缓冲（不拷贝），随 doc 存活。
    std::shared_ptr<const std::vector<uint8_t>> mem_src;
    FPDF_DOCUMENT doc = nullptr;
    FPDF_AVAIL avail = nullptr;       // dataavail 通道（与 doc 同生命周期）
    PDF_FILEACCESS file_access{};     // 回调结构须随 doc 存活（parser 随时读块）
    PDF_FILEAVAIL file_avail{};
    int page_count = 0;

    std::vector<OCFRef> spine;
    OCFPackage package;
    int bookmark_count = 0;   // 真实书签条数（package.toc 含无书签兜底项）
    int bookmark_depth = 0;   // 最大书签嵌套深度
    bool has_metadata = false;   // 文档内确有 Title/Author 元数据（不含文件名回退）
    bool has_text_layer = false; // 实际能提取到非空白文本（不是引擎能力）

    // 页面 PNG 缓存（字节预算 + LRU，上限随全局内存预算缩放）
    mem::BoundedLruCache<int, std::shared_ptr<std::vector<uint8_t>>> img_cache{
        "pdf-image", mem::policy::kPdfImage, PDF_IMG_CACHE_COUNT};
    // 页文本缓存（原实现超限整体清空，把刚用过的页也一起丢了；改真 LRU）
    mem::BoundedLruCache<int, std::string> text_cache{
        "pdf-text", mem::policy::kPdfText, 1024};

    // 并发契约（同 EPUBBook::m_zipMtx）：pdfium 文档句柄与两类 LRU 缓存可变，
    // UI/worker 并发访问同一实例时全程持锁；load 复用 clear()，故用递归锁。
    mutable std::recursive_mutex mtx;
    // load() 成功置位；clear() 复位（未 load 实例 format_info 返回空）。
    bool loaded = false;

    void set_error(const std::string& e, LoadErrorKind kind = LoadErrorKind::None) {
        last_error = e;
        error_kind = kind;
        pdf_dbg("load error: %s", e.c_str());
    }

    // 关闭文档（先 doc 后 avail/keepalive，回调结构最后失效）
    void close_doc() {
        const PdfiumApi& api = pdfium_api();
        if (doc && api.ok) api.CloseDocument(doc);
        doc = nullptr;
        if (avail && api.ok && api.Avail_Destroy) api.Avail_Destroy(avail);
        avail = nullptr;
        // mem 降级通道不复制缓冲：doc 关闭后再释放 keepalive。
        mem_doc_keepalive.clear();
        mem_doc_keepalive.shrink_to_fit();
        mem_src.reset();
        file.close();
    }

    // 渲染第 page0 页（0 基）为 BGRA 位图（不缓存，供 PNG 编码/诊断）
    bool render_bgra(int page0, int& w, int& h, std::vector<uint8_t>& out, std::string& err) {
        w = h = 0;
        const PdfiumApi& api = pdfium_api();
        if (!api.ok || !doc) { err = "文档未加载"; return false; }
        if (page0 < 0 || page0 >= page_count) { err = "页码越界"; return false; }

        FPDF_PAGE page = api.LoadPage(doc, page0);
        if (!page) {
            const unsigned long e = api.GetLastError();
            err = "FPDF_LoadPage 失败（页 " + std::to_string(page0 + 1) +
                  "，err=" + std::to_string(e) + "：" + pdf_err_text(e) + "）";
            return false;
        }
        bool ok = false;
        do {
            const double pw = api.GetPageWidth(page);   // pt（1/72 inch）
            const double ph = api.GetPageHeight(page);
            if (pw <= 0 || ph <= 0) { err = "页面尺寸异常"; break; }

            // 渲染尺寸：默认 2 倍率，超 1600 边长或 40MP 像素时等比收缩
            double sw = pw * PDF_RENDER_SCALE;
            double sh = ph * PDF_RENDER_SCALE;
            if (sw > PDF_RENDER_MAX_DIM || sh > PDF_RENDER_MAX_DIM) {
                const double s = PDF_RENDER_MAX_DIM / (sw > sh ? sw : sh);
                sw *= s; sh *= s;
            }
            if (sw * sh > PDF_RENDER_MAX_PIXELS) {
                const double s = std::sqrt(PDF_RENDER_MAX_PIXELS / (sw * sh));
                sw *= s; sh *= s;
            }
            const int rw = std::max(1, static_cast<int>(std::lround(sw)));
            const int rh = std::max(1, static_cast<int>(std::lround(sh)));

            FPDF_BITMAP bm = api.Bitmap_Create(rw, rh, 0);
            if (!bm) { err = "FPDFBitmap_Create 失败"; break; }
            api.Bitmap_FillRect(bm, 0, 0, rw, rh, 0xFFFFFFFFu);   // 白底（PDF 页可能透明）
            api.RenderPageBitmap(bm, page, 0, 0, rw, rh, 0, PDF_RENDER_FLAGS);

            const int stride = api.Bitmap_GetStride(bm);
            void* buf = api.Bitmap_GetBuffer(bm);
            if (!buf || stride < rw * 4) {
                err = "FPDFBitmap 缓冲异常";
                api.Bitmap_Destroy(bm);
                break;
            }
            out.resize(static_cast<size_t>(rw) * rh * 4);
            for (int y = 0; y < rh; ++y)
                memcpy(out.data() + static_cast<size_t>(y) * rw * 4,
                       static_cast<const uint8_t*>(buf) + static_cast<size_t>(y) * stride,
                       static_cast<size_t>(rw) * 4);
            api.Bitmap_Destroy(bm);
            w = rw;
            h = rh;
            ok = true;
        } while (false);
        api.ClosePage(page);
        return ok;
    }

    // 像素面直出（SIMP-14）：与 get_binary("#img=N") 的 PNG 路径**同一条渲染**——
    // Bitmap_Create(非 alpha) + 白底预填 + RenderPageBitmap，只是不做 PNG 编码。
    // 为什么不复用 render_page_to(Direct)：那条路径从全透明起渲，第 4 字节是填充位、不是
    // alpha，按 alpha 合成会把文字抗锯齿洗成纯白（实测墨迹 14987→386 px）；而改它的清屏色
    // 又会打破「分带渲染 == 整页渲染」的逐字节等价（test_pdf_render_match 会红）。两条约束
    // 同时在，所以像素面走这条独立路径，render_page_to 与旧 PNG 路径都保持原样。
    bool render_page_rgba_white(int page0, int width, int height, std::vector<uint8_t>& out) {
        const PdfiumApi& api = pdfium_api();
        out.clear();
        if (!api.ok || !doc || width <= 0 || height <= 0) return false;
        if (page0 < 0 || page0 >= page_count) return false;
        FPDF_PAGE page = api.LoadPage(doc, page0);
        if (!page) return false;
        FPDF_BITMAP bm = api.Bitmap_Create(width, height, 0);
        if (!bm) {
            api.ClosePage(page);
            return false;
        }
        api.Bitmap_FillRect(bm, 0, 0, width, height, 0xFFFFFFFFu);
        // 必须带 FPDF_REVERSE_BYTE_ORDER：BGRx 位图不经它直拷，读成 RGBA 就是红蓝互换
        // （2026-12-23 实测：50% 红遮罩夹具读出 (127,127,255)，应为 (255,127,127)）。
        api.RenderPageBitmap(bm, page, 0, 0, width, height, 0, PDF_RENDER_FLAGS_RGBA);
        const int stride = api.Bitmap_GetStride(bm);
        void* buf = api.Bitmap_GetBuffer(bm);
        bool ok = false;
        if (buf && stride >= width * 4) {
            out.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
            for (int y = 0; y < height; ++y)
                std::memcpy(out.data() + static_cast<size_t>(y) * width * 4,
                            static_cast<const uint8_t*>(buf) + static_cast<size_t>(y) * stride,
                            static_cast<size_t>(width) * 4);
            for (std::size_t i = 3; i < out.size(); i += 4) out[i] = 255u;
            ok = true;
        }
        api.Bitmap_Destroy(bm);
        api.ClosePage(page);
        return ok;
    }

    // Q1：把第 page0 页渲染进调用方缓冲（RGBA8 straight，stride = width*4）。
    // 整页：band_top = 0, band_height = height；分带：只渲染 [band_top, band_top+band_height)。
    bool render_page_to(int page0, int width, int height, int band_top, int band_height,
                        PDFBook::RenderPath path, std::vector<uint8_t>& out) {
        const PdfiumApi& api = pdfium_api();
        out.clear();
        if (!api.ok || !doc) return false;
        if (width <= 0 || height <= 0 || band_height <= 0) return false;
        if (band_top < 0 || band_top + band_height > height) return false;
        if (page0 < 0 || page0 >= page_count) return false;

        FPDF_PAGE page = api.LoadPage(doc, page0);
        if (!page) return false;

        // 从白底开始：FPDF_BITMAP 的格式 3（BGRx）第 4 字节是**填充位、不是 alpha**，
        // 按 alpha 做「透明起渲 → 白底合成」会把文字的抗锯齿像素洗成纯白（SIMP-14 Q1
        // 实测：只有 X 恰为 255 的实心块存活）。改为白底预填，pdfium 直接把 AA 像素
        // 混到既有底色上，与旧 PNG 路径（Bitmap_Create + 白底填充）同一条混色路径。
        out.assign(static_cast<size_t>(width) * static_cast<size_t>(band_height) * 4, 0u);

        // BGRx + FPDF_REVERSE_BYTE_ORDER：pdfium 直写我们的 RGBA 缓冲，零拷贝。
        FPDF_BITMAP bm = api.Bitmap_CreateEx(width, band_height, 3 /*FPDFBitmap_BGRx*/,
                                             out.data(), width * 4);
        if (!bm) {
            api.ClosePage(page);
            out.clear();
            return false;
        }

        const bool use_matrix = (path == PDFBook::RenderPath::Matrix) && api.has_matrix_render;
        if (use_matrix) {
            const double page_w = api.GetPageWidth(page);
            const double page_h = api.GetPageHeight(page);
            if (page_w <= 0.0 || page_h <= 0.0) {
                api.Bitmap_Destroy(bm);
                api.ClosePage(page);
                out.clear();
                return false;
            }
            const float sx = static_cast<float>(width / page_w);
            const float sy = static_cast<float>(height / page_h);
            // 实测结论（SIMP-14 Q1）：WithMatrix 的目标设备空间与页空间同向（y 向上、
            // 原点左下），**不要**翻转；翻转会整页上下颠倒。带的底边在 y-up 空间的
            // 坐标 = height - band_top - band_height。
            const float ty = static_cast<float>(height - band_top - band_height);
            PDF_MATRIX matrix;
            matrix.a = sx;
            matrix.b = 0.0f;
            matrix.c = 0.0f;
            matrix.d = sy;
            matrix.e = 0.0f;
            matrix.f = ty;
            // clipping 用的是**位图坐标**（左上原点、y 向下），与 matrix 的 y-up 设备空间
            // 不同一套口径 —— 实测：把 clip 写成 y 向上会让分带少画半幅。
            PDF_RECTF clip;
            clip.left = 0.0f;
            clip.top = static_cast<float>(band_top);
            clip.right = static_cast<float>(width);
            clip.bottom = static_cast<float>(band_top + band_height);
            api.RenderPageBitmapWithMatrix(bm, page, &matrix, &clip, PDF_RENDER_FLAGS_RGBA);
        } else {
            // 整数偏移：把整页画的第 band_top 行对齐到位图第 0 行。
            api.RenderPageBitmap(bm, page, 0, -band_top, width, height, 0, PDF_RENDER_FLAGS_RGBA);
        }

        api.Bitmap_Destroy(bm);
        api.ClosePage(page);

        // 合成到白底：r = r*a + 255*(1-a)，输出不透明 RGBA8。
        const std::size_t pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(band_height);
        for (std::size_t i = 0; i < pixels; ++i) {
            std::uint8_t* px = out.data() + i * 4;
            const unsigned alpha = px[3];
            if (alpha == 255) continue;
            const unsigned inverse = 255u - alpha;
            px[0] = static_cast<std::uint8_t>((px[0] * alpha + 255u * inverse) / 255u);
            px[1] = static_cast<std::uint8_t>((px[1] * alpha + 255u * inverse) / 255u);
            px[2] = static_cast<std::uint8_t>((px[2] * alpha + 255u * inverse) / 255u);
            px[3] = 255u;
        }
        return true;
    }

    // 第 page0 页文本（0 基，UTF-8，带缓存）
    std::string page_text(int page0) {
        const PdfiumApi& api = pdfium_api();
        if (!api.ok || !doc || !api.has_text) return {};
        std::string cached;
        if (text_cache.get(page0, cached)) return cached;

        std::string out;
        FPDF_PAGE page = api.LoadPage(doc, page0);
        if (!page) return {};
        FPDF_TEXTPAGE tp = api.Text_LoadPage(page);
        if (tp) {
            const int n = api.Text_CountChars(tp);
            if (n > 0) {
                std::vector<unsigned short> buf(static_cast<size_t>(n) + 1);
                const int got = api.Text_GetText(tp, 0, n, buf.data());
                if (got > 1) {   // 返回值含结尾 NUL
                    const int units = got - 1;
                    out = plat::utf16_bytes_to_utf8(
                        reinterpret_cast<const unsigned char*>(buf.data()),
                        static_cast<size_t>(units) * 2, false);
                }
            }
            api.Text_ClosePage(tp);
        }
        api.ClosePage(page);

        text_cache.put(page0, out, out.size());
        return out;
    }

    // 实际文本层探测：逐页尝试提取，首个含非空白字符的页即命中。
    // 只用引擎能力（api.has_text）会把扫描件也标成有文本层。
    bool detect_text_layer() {
        const PdfiumApi& api = pdfium_api();
        if (!api.ok || !doc || !api.has_text) return false;
        for (int i = 0; i < page_count; ++i) {
            FPDF_PAGE page = api.LoadPage(doc, i);
            if (!page) continue;
            bool found = false;
            FPDF_TEXTPAGE tp = api.Text_LoadPage(page);
            if (tp) {
                const int n = api.Text_CountChars(tp);
                if (n > 0) {
                    std::vector<unsigned short> buf(static_cast<size_t>(n) + 1);
                    const int got = api.Text_GetText(tp, 0, n, buf.data());
                    if (got > 1) {
                        const std::string text = plat::utf16_bytes_to_utf8(
                            reinterpret_cast<const unsigned char*>(buf.data()),
                            static_cast<size_t>(got - 1) * 2, false);
                        for (unsigned char c : text) {
                            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                                found = true;
                                break;
                            }
                        }
                    }
                }
                api.Text_ClosePage(tp);
            }
            api.ClosePage(page);
            if (found) return true;
        }
        return false;
    }
};

// ==================== 加载 ====================

PDFBook::PDFBook() : impl(std::make_unique<Impl>()) {}
PDFBook::~PDFBook() { clear(); }

bool PDFBook::load(const bookio::Source& source) {
    if (!source.has_path() && !source.has_memory()) {
        impl->set_error("PDF 需要文件路径或内存来源", LoadErrorKind::UnsupportedInMemory);
        return false;
    }
    const bool from_memory = source.has_memory();
    // 内存来源没有真实路径：name_hint 仅供标题/路径展示。
    const std::string path = from_memory
        ? (source.name_hint().empty() ? std::string("memory.pdf") : source.name_hint())
        : source.path();
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    clear();
    const PdfiumApi& api = pdfium_api();
    if (!api.ok) { impl->set_error(api.err, LoadErrorKind::Io); return false; }
    if (path.empty()) { impl->set_error("路径为空"); return false; }
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存（错误文案同域）

    // 内存来源：直接 LoadMemDocument，缓冲归 Impl::mem_src 持有到 close_doc。
    if (from_memory) {
        const auto& mem = source.memory_ref();
        if (!mem || mem->empty()) {
            impl->set_error("内存来源为空，不是有效的 PDF", LoadErrorKind::Corrupt);
            return false;
        }
        if (!api.LoadMemDocument) {
            impl->set_error("PDF 引擎缺少内存加载入口（FPDF_LoadMemDocument）", LoadErrorKind::Io);
            return false;
        }
        impl->mem_src = mem;
        impl->doc = api.LoadMemDocument(impl->mem_src->data(), impl->mem_src->size(), nullptr);
        if (impl->doc) {
            openstage::mark_unpacked();
        } else {
            const unsigned long e = api.GetLastError();
            const LoadErrorKind kind =
                (e == 4 || e == 5) ? LoadErrorKind::Encrypted
              : (e == 2)           ? LoadErrorKind::NotFound
                                   : LoadErrorKind::Corrupt;
            impl->set_error("FPDF 打开内存 PDF 失败（err=" + std::to_string(e) +
                            "：" + pdf_err_text(e) + "）：" + path8, kind);
            impl->close_doc();
            return false;
        }
    } else {
    // 打开文件句柄：背衬为磁盘文件，pdfium 经回调按需 seek/read，不整册入内存。
    if (!impl->file.open(path8)) {
        impl->set_error("无法打开文件：" + path8, LoadErrorKind::NotFound);
        return false;
    }
    if (impl->file.size() == 0) {
        impl->set_error("文件为空或不可读：" + path8, LoadErrorKind::Corrupt);
        impl->close_doc();
        return false;
    }
    // 整文件大小上限已取消（按需加载口径）；回调结构须随 doc 存活（parser 随时读块）。
    impl->file_access.m_FileLen = static_cast<unsigned long>(impl->file.size());
    impl->file_access.m_GetBlock = &raf_get_block;
    impl->file_access.m_Param = &impl->file;
    impl->file_avail.version = 1;
    impl->file_avail.IsDataAvail = &raf_data_avail;

    // 通道一：FPDF_LoadCustomDocument 直挂 FPDF_FILEACCESS（真流式）。
    bool loaded = false;
    if (api.has_custom) {
        impl->doc = api.LoadCustomDocument(&impl->file_access, nullptr);
        loaded = impl->doc != nullptr;
    }
    // 通道二：fpdf_dataavail 包装（线性化/非线性化统一处理，区段恒可用）。
    if (!loaded && api.has_dataavail) {
        impl->avail = api.Avail_Create(&impl->file_avail, &impl->file_access);
        if (impl->avail) {
            // hints = nullptr：仅检查当前可用性（本地文件恒可用 → PDF_DATA_AVAIL）
            const int st = api.Avail_IsDocAvail(impl->avail, nullptr);
            if (st != PDF_DATA_ERROR && st != PDF_DATA_NOTAVAIL)
                impl->doc = api.Avail_GetDocument(impl->avail, nullptr);
            loaded = impl->doc != nullptr;
        }
    }
    // 通道三（仅最旧 DLL 无回调通道时的降级路径）：整册读入内存常驻；
    // mem 通道不复制缓冲，keepalive 须随 doc 存活，close_doc 时释放。
    if (!loaded && api.LoadMemDocument) {
        impl->mem_doc_keepalive = impl->file.read_vec(0, impl->file.size());
        if (!impl->mem_doc_keepalive.empty()) {
            impl->doc = api.LoadMemDocument(impl->mem_doc_keepalive.data(),
                                            impl->mem_doc_keepalive.size(), nullptr);
            loaded = impl->doc != nullptr;
        }
    }
    if (!loaded) {
        const unsigned long e = api.GetLastError();
        const LoadErrorKind kind =
            (e == 4 || e == 5) ? LoadErrorKind::Encrypted      // PASSWORD / SECURITY
          : (e == 2)           ? LoadErrorKind::NotFound       // FILE
                               : LoadErrorKind::Corrupt;       // FORMAT/UNKNOWN/其它
        impl->set_error("FPDF 打开文档失败（err=" + std::to_string(e) +
                        "：" + pdf_err_text(e) + "）：" + path8, kind);
        impl->close_doc();
        return false;
    }
    }   // else：文件通道

    // 页数
    impl->page_count = api.GetPageCount(impl->doc);
    if (impl->page_count <= 0) {
        impl->set_error("PDF 页数为 0：" + path8, LoadErrorKind::Corrupt);
        impl->close_doc();
        return false;
    }
    if (impl->page_count > PDF_MAX_PAGES) {
        pdf_dbg("page count %d > cap %d, spine truncated",
                impl->page_count, PDF_MAX_PAGES);
        impl->page_count = PDF_MAX_PAGES;
    }

    openstage::mark_unpacked();   // 解包段：pdfium 文档已打开且页数就绪，以下进入书签/元数据解析
    // 文件版本与元数据（可选能力）
    if (api.has_version) {
        int v = 0;
        if (api.GetFileVersion(impl->doc, &v)) impl->file_version = v;
    }
    if (api.has_meta) {
        const std::string t = meta_text_utf8_checked(api, impl->doc, "Title");
        const std::string a = meta_text_utf8_checked(api, impl->doc, "Author");
        if (!t.empty()) impl->title = t;
        if (!a.empty()) impl->author = a;
    }
    impl->has_metadata = !impl->title.empty() || !impl->author.empty();

    // 书签目录（递归展开，层级 = 嵌套深度）
    std::vector<OCFNavPoint> bookmark_toc;
    if (api.has_toc) {
        const FPDF_BOOKMARK first = api.Bookmark_GetFirstChild(impl->doc, nullptr);
        if (first) walk_bookmarks(api, impl->doc, first, 0, bookmark_toc);
    }
    impl->bookmark_count = static_cast<int>(bookmark_toc.size());
    for (const auto& nav : bookmark_toc)
        impl->bookmark_depth = std::max(impl->bookmark_depth, nav.order);

    // 路径与标题回退（文件名去扩展名，与 CBZBook 一致）
    impl->book_path = path8;
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    impl->current_dir = (ps != std::string::npos) ? path8.substr(0, ps + 1) : "./";
    if (ps != std::string::npos) name = name.substr(ps + 1);
    const size_t dot = name.find_last_of('.');
    const std::string stem = (dot != std::string::npos) ? name.substr(0, dot) : name;
    if (impl->title.empty()) impl->title = stem;

    // OCF/spine/toc（对齐 CBZBook：spine = #p1..#pN，目录可跳页）
    OCFPackage& pkg = impl->package;
    pkg.rootfile = path8;
    pkg.opf_dir = impl->current_dir;
    pkg.version = "PDF";
    pkg.meta["dc:title"] = impl->title;
    if (!impl->author.empty()) pkg.meta["dc:creator"] = impl->author;

    OCFItem main_item;
    main_item.id = "pdf_main";
    main_item.href = name;
    main_item.media_type = "application/pdf";
    pkg.manifest.push_back(main_item);

    for (int i = 0; i < impl->page_count; ++i) {
        const std::string id = "p" + std::to_string(i + 1);
        OCFItem it;
        it.id = id;
        it.href = "#" + id;
        it.media_type = "image/png";
        pkg.manifest.push_back(it);

        OCFRef ref;
        ref.idref = id;
        ref.href = "#" + id;
        ref.linear = "yes";
        impl->spine.push_back(ref);
        pkg.spine.push_back(ref);
    }

    // 层级书签直接入 package.toc（order=深度），不再保留格式私有副本。
    for (auto& nav : bookmark_toc) {
        if (nav.label.empty()) {
            const int page = (nav.href.size() > 2)
                ? std::atoi(nav.href.c_str() + 2) : 0;
            nav.label = "第 " + std::to_string(std::max(1, page)) + " 页";
        }
        pkg.toc.push_back(std::move(nav));
    }
    if (pkg.toc.empty()) {   // 无书签：目录仅标题一项（同 CBZ 兜底）
        OCFNavPoint nav;
        nav.label = impl->title;
        nav.href = "#p1";
        nav.order = 0;
        pkg.toc.push_back(nav);
    }
    pkg.toc_path = "#toc";
    booktoc::resolve_targets(pkg.toc, pkg.spine);

    impl->has_text_layer = impl->detect_text_layer();

    pdf_dbg("loaded %s: %d pages, %zu bookmarks, pdf version %d",
            path8.c_str(), impl->page_count, pkg.toc.size(), impl->file_version);
    impl->loaded = true;
    return true;
}

// ==================== 页面服务 ====================

std::vector<uint8_t> PDFBook::get_binary(std::string base_url, std::string url) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    (void)base_url;
    const PdfiumApi& api = pdfium_api();
    if (!api.ok || !impl->doc) return {};

    // "#img=N" → 第 N 页 PNG（LRU 缓存）
    if (url.compare(0, 5, "#img=") == 0) {
        const std::string num = url.substr(5);
        if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
        const long idx1 = std::atol(num.c_str());
        if (idx1 < 1 || idx1 > impl->page_count) return {};
        const int idx = static_cast<int>(idx1 - 1);

        // 缓存命中（get() 内部已提到队首）
        std::shared_ptr<std::vector<uint8_t>> cached;
        if (impl->img_cache.get(idx, cached) && cached) return *cached;

        int w = 0, h = 0;
        std::vector<uint8_t> bgra;
        std::string err;
        if (!impl->render_bgra(idx, w, h, bgra, err)) {
            pdf_dbg("render page %d fail: %s", idx + 1, err.c_str());
            return {};
        }
        std::vector<uint8_t> png;
        if (!png_encode(w, h, bgra.data(), png)) return {};

        // 入缓存（LTU 淘汰由缓存负责；单页超上限时至少保留最新一页）
        impl->img_cache.put(idx, std::make_shared<std::vector<uint8_t>>(png), png.size());
        return png;
    }

    // "#text=N" → 第 N 页 UTF-8 文本字节
    if (url.compare(0, 6, "#text=") == 0) {
        const std::string num = url.substr(6);
        if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
        const long idx1 = std::atol(num.c_str());
        if (idx1 < 1 || idx1 > impl->page_count) return {};
        const std::string text = impl->page_text(static_cast<int>(idx1 - 1));
        return std::vector<uint8_t>(text.begin(), text.end());
    }
    return {};
}

std::string PDFBook::get_string(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    // "#pN" → 单页 HTML（页面 PNG 适宽，同 CBZBook 约定）
    if (path.compare(0, 2, "#p") != 0) return {};
    const std::string num = path.substr(2);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
    const long idx = std::atol(num.c_str());
    if (idx < 1 || idx > impl->page_count) return {};

    std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
        "body{margin:0;}img.comic{max-width:100%;height:auto;display:block;"
        "margin:0 auto;}</style></head><body><img class=\"comic\" src=\"#img=";
    html += std::to_string(idx);
    html += "\" alt=\"page ";
    html += std::to_string(idx);
    html += "\"></body></html>";
    return html;
}

// ==================== 基本信息 ====================

std::string PDFBook::get_book_path() { return impl->book_path; }
std::string PDFBook::get_current_dir() { return impl->current_dir; }
std::string PDFBook::get_title() { return impl->title; }
std::string PDFBook::get_author() { return impl->author; }
std::string PDFBook::get_version() { return "PDF"; }

std::string PDFBook::get_chapter_name_by_id(int spine_id) {
    if (spine_id == 0) return impl->title;
    // spine_id 即 0 基页号：命中书签目标页时返回书签标题（取最后一个声明）。
    // package.toc 已在 load 末尾归一化 spine（#pN → 页下标）。
    std::string best;
    for (const auto& t : impl->package.toc)
        if (t.spine == spine_id) best = t.label;
    return best;
}

BookFormatInfo PDFBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "PDF";
    // pdfium FPDF_GetFileVersion 返回整数编码：17 => 1.7（见 load 期 impl->file_version）。
    if (impl->file_version > 0) {
        info.format_version = "v" + std::to_string(impl->file_version / 10) + "." +
                              std::to_string(impl->file_version % 10);
    }
    const PdfiumApi& api = pdfium_api();
    info.features.push_back(bookfmt::kPaged);
    if (impl->has_text_layer) info.features.push_back(bookfmt::kTextLayer);
    if (impl->bookmark_count > 0) info.features.push_back(bookfmt::kOutline);
    if (impl->bookmark_depth > 0) info.features.push_back(bookfmt::kTocHierarchy);
    if (impl->has_metadata) info.features.push_back(bookfmt::kMetadata);

    info.raw_info["pdf_file_version"] = std::to_string(impl->file_version);
    info.raw_info["page_count"] = std::to_string(impl->page_count);
    info.raw_info["bookmark_count"] = std::to_string(impl->bookmark_count);
    info.raw_info["text_api"] = api.has_text ? "1" : "0";
    info.raw_info["meta_api"] = api.has_meta ? "1" : "0";
    if (!impl->title.empty()) info.raw_info["title"] = impl->title;
    if (!impl->author.empty()) info.raw_info["author"] = impl->author;
    return info;
}

const std::vector<OCFRef>& PDFBook::get_spine() const { return impl->spine; }
const OCFPackage& PDFBook::get_ocf_package() const { return impl->package; }

std::string PDFBook::resolve_path(std::string base_url, std::string href) {
    (void)href;
    return base_url;   // 自包含格式，无外部资源（同 CBZBook）
}

// ==================== PDFBook 扩展接口 ====================

int PDFBook::get_page_count() const { return impl->page_count; }

std::string PDFBook::get_page_text(int page_1based) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (page_1based < 1 || page_1based > impl->page_count) return {};
    return impl->page_text(page_1based - 1);
}

// 全文搜索/字数统计走的统一文本通道：PDF 的 spine 一项 = 一页，
// 页文本就是纯文本，不再走默认的 get_string（那是页面 PNG 的 HTML 壳）。
std::string PDFBook::get_plain_text(int spine) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->loaded || spine < 0 || spine >= impl->page_count) return {};
    return impl->page_text(spine);
}

bool PDFBook::supports_text_search() const {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    return impl->loaded && impl->has_text_layer;
}

bool PDFBook::get_page_bgra(int page_1based, int* width, int* height,
                            std::vector<uint8_t>& out_bgra) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (width) *width = 0;
    if (height) *height = 0;
    if (page_1based < 1 || page_1based > impl->page_count) return false;
    int w = 0, h = 0;
    std::string err;
    if (!impl->render_bgra(page_1based - 1, w, h, out_bgra, err)) {
        pdf_dbg("get_page_bgra(%d) fail: %s", page_1based, err.c_str());
        return false;
    }
    if (width) *width = w;
    if (height) *height = h;
    return true;
}


bool PDFBook::get_page_text_lines(int page_index,
                                  std::vector<sel::PageTextLine>& out) const {
    (void)page_index;
    out.clear();
    return false;
}

// 像素面直出（SIMP-14 的解码侧，口径按本仓已落地的 Book::page_rgba 签名）：
// 绘制不再「渲染成 PNG → stb 解回来」，直接给出 RGBA。target_long_side<=0 时沿用旧
// PNG 路径的尺寸口径，保证切换这条路径不改变显示分辨率。
bool PDFBook::page_rgba(const std::string& url, int target_long_side,
                        std::vector<uint8_t>& rgba, int& w, int& h)
{
    rgba.clear();
    w = 0;
    h = 0;
    int page_1based = 0;
    if (url.compare(0, 5, "#img=") == 0) page_1based = std::atoi(url.c_str() + 5);
    else if (url.compare(0, 2, "#p") == 0) page_1based = std::atoi(url.c_str() + 2);
    if (page_1based < 1) return false;

    const PdfiumApi& api = pdfium_api();
    if (!api.ok) return false;

    int width = 0, height = 0;
    {
        std::lock_guard<std::recursive_mutex> lk(impl->mtx);
        if (!impl->doc || page_1based > impl->page_count) return false;
        FPDF_PAGE page = api.LoadPage(impl->doc, page_1based - 1);
        if (!page) return false;
        const double page_w = api.GetPageWidth(page);
        const double page_h = api.GetPageHeight(page);
        api.ClosePage(page);
        compute_page_dims(page_w, page_h, target_long_side, width, height);
    }
    if (width <= 0 || height <= 0) return false;
    {
        std::lock_guard<std::recursive_mutex> lk(impl->mtx);
        if (!impl->render_page_rgba_white(page_1based - 1, width, height, rgba)) return false;
    }
    w = width;
    h = height;
    return !rgba.empty();
}

// 布局取固有尺寸：与 page_rgba(target=0) 完全同口径，但**不栅格化**。
// 旧行为是布局阶段回落 get_binary("#img=N") ⇒ 渲染整页 + PNG 编码，只为读宽高。
bool PDFBook::image_size_hint(const std::string& url, int& w, int& h) const
{
    w = 0;
    h = 0;
    int page_1based = 0;
    if (url.compare(0, 5, "#img=") == 0) page_1based = std::atoi(url.c_str() + 5);
    else if (url.compare(0, 2, "#p") == 0) page_1based = std::atoi(url.c_str() + 2);
    if (page_1based < 1) return false;

    const PdfiumApi& api = pdfium_api();
    if (!api.ok) return false;
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->doc || page_1based > impl->page_count) return false;
    FPDF_PAGE page = api.LoadPage(impl->doc, page_1based - 1);
    if (!page) return false;
    const double page_w = api.GetPageWidth(page);
    const double page_h = api.GetPageHeight(page);
    api.ClosePage(page);
    compute_page_dims(page_w, page_h, 0, w, h);
    return w > 0 && h > 0;
}

bool PDFBook::render_page_to(int page_1based, int width, int height, int band_top,
                              int band_height, RenderPath path,
                              std::vector<uint8_t>& out_rgba) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    out_rgba.clear();
    if (page_1based < 1 || page_1based > impl->page_count) return false;
    return impl->render_page_to(page_1based - 1, width, height, band_top, band_height, path, out_rgba);
}

bool PDFBook::has_matrix_render() const { return pdfium_api().has_matrix_render; }

const std::string& PDFBook::last_error() const { return impl->last_error; }

std::string PDFBook::get_error() { return impl->last_error; }
LoadErrorKind PDFBook::load_error_kind() const { return impl->error_kind; }

// ==================== 释放 ====================

void PDFBook::clear() {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    impl->loaded = false;
    impl->close_doc();
    impl->book_path.clear();
    impl->current_dir.clear();
    impl->title.clear();
    impl->author.clear();
    impl->last_error.clear();
    impl->error_kind = LoadErrorKind::None;
    impl->file_version = 0;
    impl->page_count = 0;
    impl->spine.clear();
    impl->package = OCFPackage();
    impl->bookmark_count = 0;
    impl->bookmark_depth = 0;
    impl->has_metadata = false;
    impl->has_text_layer = false;
    impl->img_cache.clear();
    impl->text_cache.clear();
}
