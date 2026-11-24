// ============================================================
// DWriteMetrics.cpp —— render::IMetrics 的 DirectWrite 实现（M-1）
// 实现体自 SimpleContainer.cpp 原样搬移（"搬移不改语义"，行为零变化）：
//   trim_any / normalize_quotes / split_font_list / get_font_alias /
//   InitDefaultFont→init_default_fonts / AddPrivateFont→add_private_font_file /
//   BuildFontCollection→build_font_collection / create_font / delete_font /
//   text_width / getLayout→get_layout / pt_to_px / get_default_font_* ；
//   PrintFontCollectionFontNames（调试辅助）随迁。
// D2/D9/D10 修复与 batch10 句柄复用插桩（SCLOG [FONT]）随迁保持。
// ============================================================
#include "DWriteMetrics.h"

#include "ToolsWin.h"      // a2w / w2a（CP_UTF8；E2 后为平台件头）
#include "AppSettings.h"  // AppSettings 完整定义（g_cfg 字段访问；Constants.h 仅前向声明）
#include "Constants.h"    // g_cfg extern 声明
#include "Timer.h"

#include <algorithm>
#include <cstdio>
#include <iostream>   // PrintFontCollectionFontNames（std::wcout，原经 SimpleContainer.h 引入）

namespace render {

// ---------- batch10 容器侧诊断通道（SCLOG，自 SimpleContainer.cpp 随迁） ----------
// 与 VirtualDoc 的 VDLOG（vd_bat10.log）独立：GUI 子进程 CWD 可能为空，
// 统一落 exe 目录，VD_DEBUG=1 时生效。用于字体句柄复用史（create/delete_font）
// 与 batch10 任务 1 的地址复用回查。
static FILE* sc_dbg_file()
{
    static FILE* f = nullptr;
    static bool init = false;
    if (!init) {
        init = true;
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe);
        const size_t slash = dir.find_last_of(L"/\\");
        if (slash != std::wstring::npos) dir = dir.substr(0, slash + 1);
        _wfopen_s(&f, (dir + L"vd_sc.log").c_str(), L"a");
    }
    return f;
}
static bool sc_dbg_on()
{
    static const bool on = [] {
        char b[8] = {};
        return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
    }();
    return on;
}
#define SCLOG(...) do { if (sc_dbg_on()) { FILE* f_ = sc_dbg_file(); if (f_) { \
    fprintf(f_, __VA_ARGS__); fflush(f_); } } } while (0)

// 自 SimpleContainer.cpp 随迁（原 split_font_list 的 token 清理）
static inline std::string trim_any(const std::string& s,
    const char* ws = " \t\"'")
{
    if (s.empty()) return s;
    size_t first = s.find_first_not_of(ws);
    if (first == std::string::npos) return "";
    size_t last = s.find_last_not_of(ws);
    return s.substr(first, last - first + 1);
}

// ---------- 构造/析构（原 SimpleContainer 构造函数的 DirectWrite 段） ----------
DWriteMetrics::DWriteMetrics()
{
    /* DirectWrite 工厂（原容器注释：4) DirectWrite 工厂） */
    IDWriteFactory3* pRaw = nullptr;
    HRESULT hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory3),
        reinterpret_cast<IUnknown**>(&pRaw));
    m_dwrite.Attach(pRaw);   // 把裸指针交给 ComPtr 管理
    if (FAILED(hr)) {
        OutputDebugStringA("DWriteCreateFactory failed\n");
        return;
    }
    m_dwrite->CreateTextAnalyzer(&m_analyzer);
    m_loader = new FileCollectionLoader();
    m_dwrite->RegisterFontCollectionLoader(m_loader.Get());
}

DWriteMetrics::~DWriteMetrics()
{
    // m_layoutCache 条目持 layout 创建引用（B2），统一 Release
    for (auto& kv : m_layoutCache) {
        if (kv.second.layout) kv.second.layout->Release();
    }
    m_layoutCache.clear();
}

std::unique_ptr<IMetrics> create_dwrite_metrics()
{
    return std::make_unique<DWriteMetrics>();
}

// ---------- M4：pt 按 96 DPI 折算为 CSS px ----------
// （排版单位，不随屏幕 DPI 放大正文；视觉大小统一由窗口 zoom 决定）
litehtml::pixel_t DWriteMetrics::pt_to_px(float pt) const {
    // 乘法 + 位移，比 MulDiv 更快
    Timer t("  pt_to_px");
    return pt * 96.0f / 72.0f;
}

// ---------- 花引号归一（自 SimpleContainer::normalize_quotes 搬移） ----------
std::wstring DWriteMetrics::normalize_quotes(const std::wstring& src)
{
    //Timer timer("      normalize_quotes");
    std::wstring out;
    out.reserve(src.size());
    for (wchar_t ch : src)
    {
        switch (ch)
        {
        case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0xFF07:
            out.push_back(L'\''); break;
        case 0x201C: case 0x201D: case 0x201E: case 0x201F: case 0xFF02:
            out.push_back(L'\"'); break;
        default:
            out.push_back(ch);
        }
    }
    return out;
}

// ---------- B2/B3 layout 缓存（自 SimpleContainer::getLayout 搬移） ----------
// D10（batch10）：缓存键不再含句柄裸值——delete_font Release 后 IDWriteTextFormat
// 地址可被新 create_font 复用，旧 LayoutEntry 会以新字体句柄命中（Layout 跨字体
// 污染 → 折行/度量错乱 → 章节高度非确定性爆炸）。与 D9（text_width 键）同构：
// 键 = create_font 登记的 size/family + 字重/斜体 + text。
const DWriteMetrics::LayoutEntry* DWriteMetrics::get_layout(const std::string& txt,
    litehtml::uint_ptr hFont)
{
    // 1. 先替换花引号
    auto* textFormat = reinterpret_cast<IDWriteTextFormat*>(hFont);
    if (!textFormat) { return nullptr; }
    // B2：原实现每次调用 textFormat->AddRef() 且从不 Release（每次文本运行泄漏一个引用），
    // layout 内部自持 format 引用，此处无需 AddRef
    std::string key;
    if (auto fd = m_fontDesc.find(hFont); fd != m_fontDesc.end())
    {
        // 稳定键：size/family 来自 create_font 登记，weight/style 取自
        // TextFormat 本体（与 D9 text_width 键完全同构）
        key = ":fw=" + std::to_string(fd->second.first)
            + ":fn=" + fd->second.second
            + ":w=" + std::to_string(static_cast<int>(textFormat->GetFontWeight()))
            + ":i=" + std::to_string(static_cast<int>(textFormat->GetFontStyle()))
            + ":text=" + txt;
    }
    else
    {
        // 防御路径：句柄未登记（正常不会发生），退回句柄键保底
        key = ":font=" + std::to_string(hFont) + ":text=" + txt;
    }
    auto it = m_layoutCache.find(key);
    if (it != m_layoutCache.end()) { return &it->second; }

    // B3：宽文本与布局一起入缓存，命中路径不再做 a2w/normalize_quotes
    std::wstring clean = normalize_quotes(a2w(txt));

    IDWriteTextLayout* layout = nullptr;
    HRESULT hr = m_dwrite->CreateTextLayout(clean.c_str(), (UINT32)clean.size(),
        textFormat, 8192.f, 512.f, &layout);
    if (FAILED(hr))
    {
        OutputDebugStringA("[getLayout] failed to create layout");
    }
    if (!layout) return nullptr;

    auto& entry = m_layoutCache[key];
    entry.layout = layout;          // 缓存持有创建引用（计数 1），clear_font_cache 统一 Release
    entry.wtxt = std::move(clean);
    return &entry;
}

// ---------- 字体家族别名 / 拆分（自 SimpleContainer 搬移） ----------
std::vector<std::string>
DWriteMetrics::split_font_list(const std::string& src)
{
    //Timer timer("      split_font_list");
    std::vector<std::string> out;
    std::string token;
    for (size_t i = 0, n = src.size(); i < n; ++i)
    {
        if (src[i] == ',')
        {
            token = trim_any(token);
            if (!token.empty()) {
                auto fonAlias = get_font_alias(token);
                out.insert(out.end(), fonAlias.begin(), fonAlias.end());
                token.clear();
            }
        }
        else
        {
            token += src[i];
        }
    }
    token = trim_any(token);
    if (!token.empty())
    {
        auto fonAlias = get_font_alias(token);
        out.insert(out.end(), fonAlias.begin(), fonAlias.end());
    }
    return out;
}

std::vector<std::string> DWriteMetrics::get_font_alias(std::string fontName)
{
    std::vector<std::string> fontAlias{ fontName };
    if (g_cfg.enableEPUBFonts && m_fontBin)
    {
        for (const auto& kv : *m_fontBin)
            if (kv.first.family == fontName)
            {
                fontAlias.insert(fontAlias.end(), kv.second.begin(), kv.second.end());
                break;
            }
    }
    return fontAlias;
}

// ---------- 私有字体集合（自 SimpleContainer 搬移） ----------
void DWriteMetrics::init_default_fonts()
{
    const std::vector<std::wstring> SystemReadingFontPaths = {
        // 1. 微软雅黑 - 中英文屏幕显示效果俱佳
        L"C:\\Windows\\Fonts\\msyh.ttc",           // 微软雅黑常规
        L"C:\\Windows\\Fonts\\msyhbd.ttc",         // 微软雅黑粗体
        L"C:\\Windows\\Fonts\\msyhl.ttc",          // 微软雅黑细体

        // 2. Segoe UI系列 - Windows系统UI字体，屏幕阅读友好
        L"C:\\Windows\\Fonts\\segoeui.ttf",         // Segoe UI常规
        L"C:\\Windows\\Fonts\\segoeuib.ttf",        // Segoe UI粗体
        L"C:\\Windows\\Fonts\\segoeuii.ttf",        // Segoe UI斜体
        L"C:\\Windows\\Fonts\\segoeuiz.ttf",        // Segoe UI可变字体
        L"C:\\Windows\\Fonts\\seguisym.ttf",        // Segoe UI符号

        // 3. 衬线字体（适合打印和电子书阅读）
        L"C:\\Windows\\Fonts\\times.ttf",           // Times New Roman（经典衬线）
        L"C:\\Windows\\Fonts\\timesbd.ttf",         // Times New Roman粗体
        L"C:\\Windows\\Fonts\\timesbi.ttf",         // Times New Roman粗斜体
        L"C:\\Windows\\Fonts\\timesi.ttf",          // Times New Roman斜体

        L"C:\\Windows\\Fonts\\cambria.ttc",         // Cambria（Office默认衬线）
        L"C:\\Windows\\Fonts\\cambriab.ttf",        // Cambria粗体
        L"C:\\Windows\\Fonts\\cambriai.ttf",        // Cambria斜体
        L"C:\\Windows\\Fonts\\cambriaz.ttf",        // Cambria可变字体


        L"C:\\Windows\\Fonts\\constanb.ttf",        // Constantia粗体
        L"C:\\Windows\\Fonts\\constani.ttf",        // Constantia斜体

        // 4. 无衬线字体（现代屏幕阅读）
        L"C:\\Windows\\Fonts\\arial.ttf",           // Arial（经典无衬线）
        L"C:\\Windows\\Fonts\\arialbd.ttf",         // Arial粗体
        L"C:\\Windows\\Fonts\\arialbi.ttf",         // Arial粗斜体
        L"C:\\Windows\\Fonts\\ariali.ttf",          // Arial斜体

        L"C:\\Windows\\Fonts\\calibri.ttf",         // Calibri（Office默认）
        L"C:\\Windows\\Fonts\\calibrib.ttf",        // Calibri粗体
        L"C:\\Windows\\Fonts\\calibrii.ttf",        // Calibri斜体
        L"C:\\Windows\\Fonts\\calibriz.ttf",        // Calibri可变字体

        L"C:\\Windows\\Fonts\\verdana.ttf",         // Verdana（高可读性）
        L"C:\\Windows\\Fonts\\verdanab.ttf",        // Verdana粗体
        L"C:\\Windows\\Fonts\\verdanai.ttf",        // Verdana斜体
        L"C:\\Windows\\Fonts\\verdanaz.ttf",        // Verdana可变字体

        // 5. 等宽字体（代码和技术文档）
        L"C:\\Windows\\Fonts\\consola.ttf",         // Consolas（编程字体）
        L"C:\\Windows\\Fonts\\consolab.ttf",        // Consolas粗体
        L"C:\\Windows\\Fonts\\consolai.ttf",        // Consolas斜体
        L"C:\\Windows\\Fonts\\consolaz.ttf",        // Consolas可变字体

        L"C:\\Windows\\Fonts\\cour.ttf",            // Courier New（经典等宽）
        L"C:\\Windows\\Fonts\\courbd.ttf",          // Courier New粗体
        L"C:\\Windows\\Fonts\\courbi.ttf",          // Courier New粗斜体
        L"C:\\Windows\\Fonts\\couri.ttf",           // Courier New斜体

        // 6. 现代字体（Windows 10/11新增）

        L"C:\\Windows\\Fonts\\CascadiaCode.ttf",    // Cascadia Code（新编程字体）
        L"C:\\Windows\\Fonts\\CascadiaMono.ttf",    // Cascadia Mono
    };
    for (auto& name : SystemReadingFontPaths)
    {
        Microsoft::WRL::ComPtr<IDWriteFontFile> file;
        if (FAILED(m_dwrite->CreateFontFileReference(name.c_str(), nullptr, &file)))
            continue;
        BOOL isSupported = FALSE;
        DWRITE_FONT_FILE_TYPE fileType = DWRITE_FONT_FILE_TYPE_UNKNOWN;
        DWRITE_FONT_FACE_TYPE faceType = DWRITE_FONT_FACE_TYPE_UNKNOWN;
        UINT32  faceCount = 0;
        if (FAILED(file->Analyze(
            &isSupported,
            &fileType,
            &faceType,
            &faceCount)) || !isSupported || faceCount < 1)
        {
            continue;
        }
        m_defaultFontFiles.push_back(file);

        //std::wstring wtxt = L" 加载系统字体成功：" + name + L"\n";
        //OutputDebugStringW(wtxt.c_str());
    }
    build_font_collection();
}

bool DWriteMetrics::add_private_font_file(const wchar_t* path)
{
    Microsoft::WRL::ComPtr<IDWriteFontFile> file;
    if (FAILED(m_dwrite->CreateFontFileReference(path, nullptr, &file)))
        return false;
    BOOL isSupported = FALSE;
    DWRITE_FONT_FILE_TYPE fileType = DWRITE_FONT_FILE_TYPE_UNKNOWN;
    DWRITE_FONT_FACE_TYPE faceType = DWRITE_FONT_FACE_TYPE_UNKNOWN;
    UINT32  faceCount = 0;
    if (FAILED(file->Analyze(
        &isSupported,
        &fileType,
        &faceType,
        &faceCount)) || !isSupported || faceCount < 1)
    {
        return false;
    }
    // 用系统自带的“文件集合加载器”

    m_privateFontFiles.push_back(file);

    return true;
}

bool DWriteMetrics::add_private_font_memory(const std::uint8_t* data, std::size_t size)
{
    // 书内字体内存加载（IMetrics 契约；与 add_private_font_file 同语义——
    // 只登记字体文件，集合经 build_font_collection 重建，未与 EPUB 通道接线）。
    // 经 IDWriteFactory5::CreateInMemoryFontFileLoader（Win10 1809+）获取系统
    // 内置 InMemoryFontFileLoader；旧系统 QI 失败按"加载失败"返回（该通道
    // 当前无调用方）。loader 生命周期 = 本对象（字体文件引用与其绑定）。
    if (!m_dwrite || !data || size == 0) return false;
    if (size > 0xFFFFFFFFull) return false;
    if (!m_memFontLoader)
    {
        Microsoft::WRL::ComPtr<IDWriteFactory5> f5;
        if (FAILED(m_dwrite.As(&f5)) || !f5) return false;
        if (FAILED(f5->CreateInMemoryFontFileLoader(&m_memFontLoader)) || !m_memFontLoader)
            return false;
        if (FAILED(m_dwrite->RegisterFontFileLoader(m_memFontLoader.Get())))
        {
            m_memFontLoader.Reset();
            return false;
        }
    }
    Microsoft::WRL::ComPtr<IDWriteFontFile> file;
    if (FAILED(m_memFontLoader->CreateInMemoryFontFileReference(
        m_dwrite.Get(), data, static_cast<UINT32>(size), nullptr, &file)))
        return false;
    BOOL isSupported = FALSE;
    DWRITE_FONT_FILE_TYPE fileType = DWRITE_FONT_FILE_TYPE_UNKNOWN;
    DWRITE_FONT_FACE_TYPE faceType = DWRITE_FONT_FACE_TYPE_UNKNOWN;
    UINT32  faceCount = 0;
    if (FAILED(file->Analyze(
        &isSupported,
        &fileType,
        &faceType,
        &faceCount)) || !isSupported || faceCount < 1)
    {
        return false;
    }
    m_privateFontFiles.push_back(file);
    return true;
}

bool DWriteMetrics::build_font_collection()
{
    if (m_privateFontFiles.empty() && m_defaultFontFiles.empty())
        return false;

    // 将字体文件指针数组传递给创建函数
    std::vector<IDWriteFontFile*> rawFiles;
    for (auto& file : m_privateFontFiles)
    {
        rawFiles.push_back(file.Get());
    }
    for (auto& file : m_defaultFontFiles)
    {
        rawFiles.push_back(file.Get());
    }

    // 创建字体集合
    HRESULT hr = m_dwrite->CreateCustomFontCollection(
        m_loader.Get(),  // 使用默认加载器
        rawFiles.data(),
        static_cast<UINT32>(rawFiles.size()),
        &m_privateFonts);

    return SUCCEEDED(hr);
}

// 调试辅助（自 SimpleContainer.cpp 搬移；create_font 内注释引用保留）
void PrintFontCollectionFontNames(IDWriteFontCollection* fontCollection)
{
    if (!fontCollection)
    {
        std::wcout << L"Font collection is null" << std::endl;
        return;
    }

    UINT32 familyCount = fontCollection->GetFontFamilyCount();
    std::wcout << L"Font families in collection: " << familyCount << std::endl << std::endl;

    for (UINT32 familyIndex = 0; familyIndex < familyCount; familyIndex++)
    {
        IDWriteFontFamily* family = nullptr;
        HRESULT hr = fontCollection->GetFontFamily(familyIndex, &family);
        if (FAILED(hr)) continue;

        // Get family name
        IDWriteLocalizedStrings* names = nullptr;
        hr = family->GetFamilyNames(&names);
        if (SUCCEEDED(hr))
        {
            UINT32 nameCount = names->GetCount();
            for (UINT32 nameIndex = 0; nameIndex < nameCount; nameIndex++)
            {
                wchar_t nameBuffer[100];
                UINT32 length = 0;
                names->GetStringLength(nameIndex, &length);
                if (length < 100)
                {
                    names->GetString(nameIndex, nameBuffer, length + 1);
                    std::wcout << L"[" << familyIndex << L"] " << nameBuffer << L" ";
                }
            }
            names->Release();
        }
        else
        {
            std::wcout << L"[" << familyIndex << L"] <Unknown> ";
        }

        // Get font count in this family
        UINT32 fontCount = family->GetFontCount();
        std::wcout << L"(" << fontCount << L" fonts)" << std::endl;

        // Print each font in this family
        for (UINT32 fontIndex = 0; fontIndex < fontCount; fontIndex++)
        {
            IDWriteFont* font = nullptr;
            hr = family->GetFont(fontIndex, &font);
            if (SUCCEEDED(hr))
            {
                // Get weight
                DWRITE_FONT_WEIGHT weight = font->GetWeight();
                const wchar_t* weightName = L"Normal";
                if (weight < 400) weightName = L"Light";
                else if (weight > 400) weightName = L"Bold";
                else if (weight == 400) weightName = L"Normal";
                else if (weight == 700) weightName = L"Bold";

                // Get style
                DWRITE_FONT_STYLE style = font->GetStyle();
                const wchar_t* styleName = L"Normal";
                if (style == DWRITE_FONT_STYLE_NORMAL) styleName = L"Normal";
                else if (style == DWRITE_FONT_STYLE_ITALIC) styleName = L"Italic";
                else if (style == DWRITE_FONT_STYLE_OBLIQUE) styleName = L"Oblique";

                // Get stretch
                DWRITE_FONT_STRETCH stretch = font->GetStretch();
                const wchar_t* stretchName = L"Normal";
                if (stretch == DWRITE_FONT_STRETCH_NORMAL) stretchName = L"Normal";
                else if (stretch < DWRITE_FONT_STRETCH_NORMAL) stretchName = L"Condensed";
                else if (stretch > DWRITE_FONT_STRETCH_NORMAL) stretchName = L"Expanded";

                std::wcout << L"  [" << fontIndex << L"] "
                    << weightName << L" "
                    << styleName << L" "
                    << stretchName
                    << L" (Weight: " << weight
                    << L", Stretch: " << stretch << L")" << std::endl;

                font->Release();
            }
        }

        family->Release();
        std::wcout << std::endl;
    }
}

// ---------- litehtml 度量回调本体（自 SimpleContainer::create_font 搬移） ----------
litehtml::uint_ptr DWriteMetrics::create_font(const litehtml::font_description& descr,
    litehtml::font_metrics* fm)
{
    Timer t("  create_font");
    if (!m_dwrite || !fm) return 0;

    /*----------------------------------------------------------
      1. 把 font-family 字符串拆成单个字体名
    ----------------------------------------------------------*/
    std::vector<std::string> faces;
    if (!descr.family.empty() && !g_cfg.enableCustomFont)
    {
        faces = split_font_list(descr.family);
    }
    else
    {
        faces.push_back(g_cfg.font_name);
    }

    // 默认字体兜底

    faces.push_back(g_cfg.default_font_name);
    //PrintFontCollectionFontNames(m_privateFonts.Get());

    // 2. 从文本格式获取字体

    static const bool s_dbg = [] {
        char b[8] = {};
        return GetEnvironmentVariableA("VD_DEBUG", b, sizeof(b)) > 0;
    }();

    std::wstring familyName = L"";
    UINT32 familyIndex = 0;
    BOOL exists = FALSE;
    for (auto& name : faces)
    {
        //std::wstring wtxt = familyName + L" ";
        //OutputDebugStringW(wtxt.c_str());
        familyName = a2w(name);
        m_privateFonts->FindFamilyName(familyName.c_str(), &familyIndex, &exists);
        if (exists) break;
    }
    //OutputDebugStringW(L"\n");
    if (!exists && s_dbg)
    {
        // 容器审计 D2：家族 miss 不再 return 0+零 metrics，改走下方回退路径
        fprintf(stderr, "[FONT] MISS family='%s' size=%d -> fallback to '%s'\n",
            descr.family.c_str(), (int)descr.size, g_cfg.default_font_name.c_str());
    }

    // 3. 获取字体族和字体（仅在家族命中时）
    Microsoft::WRL::ComPtr<IDWriteFont> font;
    if (exists)
    {
        Microsoft::WRL::ComPtr<IDWriteFontFamily> fontFamilyObj;
        if (SUCCEEDED(m_privateFonts->GetFontFamily(familyIndex, &fontFamilyObj)))
        {
            fontFamilyObj->GetFirstMatchingFont(
                static_cast<DWRITE_FONT_WEIGHT>(descr.weight),
                DWRITE_FONT_STRETCH_NORMAL,
                descr.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                &font);
        }
    }

    // P0-2：检查 HRESULT；失败时回退默认字体格式并记日志，避免把未初始化指针交给 litehtml
    IDWriteTextFormat* textFormat = nullptr;
    if (font)
    {
        HRESULT hrFmt = m_dwrite->CreateTextFormat(
            familyName.c_str(), m_privateFonts.Get(),
            static_cast<DWRITE_FONT_WEIGHT>(descr.weight),
            descr.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            static_cast<float>(descr.size), L"", &textFormat);
        if (FAILED(hrFmt) || !textFormat)
        {
            OutputDebugStringW(L"[create_font] CreateTextFormat failed, fallback to default\n");
        }
    }

    if (!textFormat)
    {
        // D2：家族 miss（或建格式失败）→ 回退 default_font_name 系统集合建 TextFormat。
        // 不能 return 0+不填 fm：litehtml add_font（document.cpp:490-508）不校验返回值，
        // 0 句柄+全零 metrics 会按 descr.hash() 永久缓存 → 文字消失/行塌缩且不可逆。
        // 仅当回退也失败才 return 0。
        familyName = a2w(g_cfg.default_font_name);
        HRESULT hrFmt = m_dwrite->CreateTextFormat(
            familyName.c_str(), nullptr,
            static_cast<DWRITE_FONT_WEIGHT>(descr.weight),
            descr.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            static_cast<float>(descr.size), L"", &textFormat);
        if (FAILED(hrFmt) || !textFormat)
        {
            OutputDebugStringW(L"[create_font] fallback CreateTextFormat failed\n");
            return 0;   // litehtml 约定 0 = 无效字体句柄；仅回退也失败才到这里
        }
        // 回退字体的 DWrite metrics 必须按成功路径算法填满 fm：从系统集合取对应 IDWriteFont
        font.Reset();
        Microsoft::WRL::ComPtr<IDWriteFontCollection> sysColl;
        if (SUCCEEDED(m_dwrite->GetSystemFontCollection(&sysColl, FALSE)))
        {
            UINT32 sysIndex = 0;
            BOOL sysExists = FALSE;
            sysColl->FindFamilyName(familyName.c_str(), &sysIndex, &sysExists);
            if (sysExists)
            {
                Microsoft::WRL::ComPtr<IDWriteFontFamily> sysFam;
                if (SUCCEEDED(sysColl->GetFontFamily(sysIndex, &sysFam)))
                {
                    sysFam->GetFirstMatchingFont(
                        static_cast<DWRITE_FONT_WEIGHT>(descr.weight),
                        DWRITE_FONT_STRETCH_NORMAL,
                        descr.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                        &font);
                }
            }
        }
        if (!font)
        {
            // 拿不到回退字体的 metrics：仍不能把零 metrics 交给 litehtml（D2）
            if (s_dbg)
                fprintf(stderr, "[FONT] FALLBACK '%s' metrics unavailable -> handle=0\n",
                    g_cfg.default_font_name.c_str());
            textFormat->Release();
            return 0;
        }
    }

    DWRITE_FONT_METRICS m{};
    font->GetMetrics(&m);
    const float dip = descr.size / static_cast<float>(m.designUnitsPerEm);

    fm->font_size = descr.size;
    fm->ascent = m.ascent * dip;
    fm->descent = m.descent * dip;
    fm->height = (m.ascent + m.descent + m.lineGap) * dip;
    fm->x_height = m.xHeight * dip;
    fm->draw_spaces = true;
    //fm->draw_spaces = descr.style == litehtml::font_style_italic || descr.decoration_line != litehtml::text_decoration_line_none;
    fm->ch_width = fm->font_size * 3 / 5;
    fm->sub_shift = descr.size / 5;
    fm->super_shift = descr.size / 3;

    // D9：成功路径登记句柄→(size, family)。text_width 改用该稳定信息做缓存键，
    // 替代句柄裸值（Release 后地址复用会把 A 字体的宽度串给 B 字体）。
    litehtml::uint_ptr hFont = reinterpret_cast<litehtml::uint_ptr>(textFormat);
    m_fontDesc[hFont] = { static_cast<int>(descr.size), w2a(familyName) };
    // batch10 任务 1 插桩：句柄复用史。若 D10 稳定键之外的路径仍出现跨字体污染，
    // 可用 (句柄, 描述, 时刻) 回查爆炸帧前的 create/delete 序列
    SCLOG("[FONT] create h=%llu size=%d family='%s' w=%d i=%d tick=%u\n",
        (unsigned long long)hFont, (int)descr.size, descr.family.c_str(),
        (int)descr.weight, (int)descr.style, (unsigned)GetTickCount());
    return hFont;
}

void DWriteMetrics::delete_font(litehtml::uint_ptr h)
{
    Timer t("  delete_font");
    if (!h) return;

    // batch10 任务 1 插桩：句柄注销时刻（与 create 配对，供地址复用回查）
    SCLOG("[FONT] delete h=%llu tick=%u\n", (unsigned long long)h, (unsigned)GetTickCount());
    m_fontDesc.erase(h);   // D9：句柄注销，防地址复用后误配旧字体描述
    auto textFormat = reinterpret_cast<IDWriteTextFormat*>(h);
    if (textFormat) { textFormat->Release(); }
}

litehtml::pixel_t DWriteMetrics::text_width(const char* text,
    litehtml::uint_ptr hFont)
{
    Timer t("  text_width");
    if (!text || !*text || !hFont) return 0;
    auto* textFormat = reinterpret_cast<IDWriteTextFormat*>(hFont);

    // D9：缓存键不再含句柄裸值——句柄 Release 后地址可被复用，跨字体同址串宽导致
    // 非确定性折行。改用 create_font 登记的 size/family 稳定键（family 含逗号/引号
    // 也不影响：键只需稳定唯一）；同族同号不同字重/斜体再按 TextFormat 的
    // GetFontWeight/GetFontStyle 区分，避免 bold/normal 宽度互串。
    std::string key;
    if (auto fd = m_fontDesc.find(hFont); fd != m_fontDesc.end())
    {
        key = ":fw=" + std::to_string(fd->second.first)
            + ":fn=" + fd->second.second
            + ":w=" + std::to_string(static_cast<int>(textFormat->GetFontWeight()))
            + ":i=" + std::to_string(static_cast<int>(textFormat->GetFontStyle()))
            + ":text=" + std::string(text);
    }
    else
    {
        // 防御路径：句柄未登记（正常不会发生），退回句柄键保底
        key = ":font=" + std::to_string(hFont) + ":text=" + std::string(text);
    }
    auto it = m_textWidthCache.find(key);
    if (it != m_textWidthCache.end()) { return it->second; }

    // 1. 创建 TextLayout（与 draw_text 共享 get_layout 缓存）

    const auto* entry = get_layout(text, hFont);
    if (!entry || !entry->layout) { return 0; }
    auto* layout = entry->layout;

    // 3. 取逻辑宽度（已含空白、连字、kerning）
    DWRITE_TEXT_METRICS tm{};
    HRESULT hr = layout->GetMetrics(&tm);
    if (FAILED(hr)) { return 0; }

    // 4. DWrite 度量已是 96 DPI 基准 DIP，与布局坐标（px）同域，不再乘 DPI 因子
    //    （原 *m_dpi_x/96 在 125% 缩放下把宽度放大 1.25 倍，导致折行/行高异常）
    float physical = tm.widthIncludingTrailingWhitespace;
    m_textWidthCache.emplace(key, physical);
    return physical;
}

// ---------- 默认字体（读全局配置 g_cfg；原 SimpleContainer 搬移） ----------
litehtml::pixel_t DWriteMetrics::get_default_font_size() const
{
    Timer t("  get_default_font_size");
    return g_cfg.font_size;
}

const char* DWriteMetrics::get_default_font_name() const
{
    Timer t("  get_default_font_name");
    return g_cfg.default_font_name.c_str();
}

// ---------- 缓存清理（原 SimpleContainer::clear_font_cache 内联体 + clear() 度量行） ----------
void DWriteMetrics::clear_font_cache()
{
    for (auto& kv : m_layoutCache) {
        if (kv.second.layout) kv.second.layout->Release();
    }
    m_layoutCache.clear();
    m_textWidthCache.clear();
}

void DWriteMetrics::reset_font_cache()
{
    // IMetrics 契约：度量缓存失效（不注销仍存活的字体句柄描述）
    clear_font_cache();
}

void DWriteMetrics::clear_book_state()
{
    // 原 SimpleContainer::clear() 的度量相关行（随度量子系统整体迁入）：
    // 私有字体文件随换书失效；系统阅读字体（m_defaultFontFiles）与已建集合保持
    m_privateFontFiles.clear();
    clear_font_cache();
    m_fontDesc.clear();    // D9：句柄→字体描述登记随换书失效
}

} // namespace render
