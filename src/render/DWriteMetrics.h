// ============================================================
// DWriteMetrics.h —— render::IMetrics 的 DirectWrite 实现（M-1）
//
// 自 SimpleContainer 搬移的度量子系统（行为零变化，docs/render-split-plan.md
// 步骤 3 / docs/cross-platform-plan.md 步骤 2）：
//   - create_font / delete_font / text_width / pt_to_px /
//     get_default_font_size / get_default_font_name（litehtml 度量回调本体）
//   - 私有字体集合：FileCollectionLoader + m_privateFonts/m_privateFontFiles/
//     m_defaultFontFiles（InitDefaultFont/add_private_font_file/build_font_collection）
//   - 度量缓存：m_layoutCache（getLayout，D10 描述键）+ m_textWidthCache
//     （D9 稳定键）+ m_fontDesc（句柄→size/family 登记）
//   - D2/D9/D10 修复随迁保持（miss 回退填满 fm / 缓存键去句柄裸值）
// batch7 的 D4（split_text 覆写）仍属 litehtml 分词契约，留在 SimpleContainer。
//
// SimpleContainer 持有 std::unique_ptr<render::IMetrics>（构造时创建），
// litehtml 度量回调变纯转发；draw_text/BuildFontList 等 M-2 前仍需 DWrite
// 类型的路径经 get_layout()/private_collection() 过渡访问（见各方法注释）。
// ============================================================
#pragma once

#include "RenderInterfaces.h"   // render::IMetrics（litehtml include 链同 SimpleContainer.h）

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#define NOMINMAX
#include <Windows.h>
#include <wrl/client.h>
#include <dwrite_3.h>

// FontKey（EPUB @font-face 别名索引的键）来自 Book 层——DWriteMetrics 是
// Windows 专属实现，允许依赖 Book 头；接口 IMetrics 本身保持无 Book 依赖。
#include "EPUBBook.h"

namespace render {

// 文件集合加载器：把一组 IDWriteFontFile 打包成自定义字体集合
// （原 SimpleContainer.h 顶部定义，随度量子系统整体迁入）
class FileCollectionLoader : public IDWriteFontCollectionLoader
{
    LONG ref_ = 1;
public:
    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontCollectionLoader))
        {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        ULONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }

    // IDWriteFontCollectionLoader
    IFACEMETHODIMP CreateEnumeratorFromKey(
        IDWriteFactory* factory,
        void const* key, UINT32 keySize,
        IDWriteFontFileEnumerator** ppEnumerator) override
    {
        *ppEnumerator = new FileEnumerator(
            factory,
            reinterpret_cast<IDWriteFontFile* const*>(key),
            keySize / sizeof(IDWriteFontFile*));
        return *ppEnumerator ? S_OK : E_OUTOFMEMORY;
    }

private:
    class FileEnumerator : public IDWriteFontFileEnumerator
    {
        IDWriteFactory* fac_;
        std::vector<Microsoft::WRL::ComPtr<IDWriteFontFile>> files_;
        UINT32 idx_ = 0;
        LONG ref_ = 1;
    public:
        FileEnumerator(IDWriteFactory* f, IDWriteFontFile* const* files, UINT32 n)
            : fac_(f), files_(files, files + n) {
        }

        IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
        {
            if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileEnumerator))
            {
                *ppv = this; AddRef(); return S_OK;
            }
            *ppv = nullptr; return E_NOINTERFACE;
        }
        IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
        IFACEMETHODIMP_(ULONG) Release() override
        {
            ULONG r = InterlockedDecrement(&ref_);
            if (r == 0) delete this;
            return r;
        }

        IFACEMETHODIMP MoveNext(BOOL* hasCurrent) override
        {
            *hasCurrent = idx_ < files_.size();
            return S_OK;
        }
        IFACEMETHODIMP GetCurrentFontFile(IDWriteFontFile** file) override
        {
            *file = idx_ < files_.size() ? files_[idx_++].Get() : nullptr;
            if (*file) (*file)->AddRef();
            return S_OK;
        }
    };
};

// ------------------------------------------------------------
// DWriteMetrics —— 度量实现（SimpleContainer 度量回调的唯一后端）
// ------------------------------------------------------------
class DWriteMetrics final : public IMetrics
{
public:
    DWriteMetrics();
    ~DWriteMetrics() override;

    // DWrite 工厂创建是否成功（SimpleContainer 构造按此决定是否早退，
    // 与原容器 DWriteCreateFactory 失败路径一致）
    bool ok() const { return m_dwrite != nullptr; }

    // ---- render::IMetrics（litehtml 度量回调本体，自 SimpleContainer 搬移）----
    litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                   litehtml::font_metrics* fm) override;
    void delete_font(litehtml::uint_ptr hFont) override;
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override;
    litehtml::pixel_t pt_to_px(float pt) const override;
    litehtml::pixel_t get_default_font_size() const override;
    const char* get_default_font_name() const override;
    bool add_private_font_memory(const std::uint8_t* data, std::size_t size) override;
    bool add_private_font_file(const wchar_t* path) override;
    bool build_font_collection() override;
    void reset_font_cache() override;

    // ---- 容器过渡期访问（M-2 绘制回调/字体列表迁出后可收窄）----

    // B2/B3：layout 缓存条目 = 布局 + 对应宽文本（调用方免二次 a2w/normalize_quotes）。
    // 缓存持有 layout 的引用（创建时引用计数 1），调用方在帧内瞬时使用不再 AddRef。
    // draw_text 与 text_width 共享同一缓存（D10 描述键，跨字体零污染）。
    struct LayoutEntry {
        IDWriteTextLayout* layout = nullptr;
        std::wstring wtxt;
    };
    const LayoutEntry* get_layout(const std::string& txt, litehtml::uint_ptr hFont);

    // layout + 文本宽度缓存失效（原 SimpleContainer::clear_font_cache 内联体）
    void clear_font_cache();

    // 换书清理：私有字体文件 + 度量缓存 + 句柄→描述登记
    //（原 SimpleContainer::clear() 中的度量相关行）
    void clear_book_state();

    // 字体家族别名（EPUB @font-face；原 SimpleContainer::get_font_alias）。
    // 别名索引由容器 build_font_index 填充后经 set_font_alias_index 注入
    //（m_fontBin 是容器成员：MainWindow/wx_shell 直接访问，不随度量迁出）。
    std::vector<std::string> get_font_alias(std::string fontName);
    void set_font_alias_index(
        const std::unordered_map<FontKey, std::vector<std::string>>* bin)
    { m_fontBin = bin; }

    // 系统阅读字体文件装载 + 集合重建（原 SimpleContainer::InitDefaultFont）
    void init_default_fonts();

    // 私有集合枚举（BuildFontList 构建字体列表 UI 用；过渡期暴露）
    IDWriteFontCollection* private_collection() const { return m_privateFonts.Get(); }

private:
    // 家族列表拆分（逗号分隔 + 别名展开；原 SimpleContainer::split_font_list）
    std::vector<std::string> split_font_list(const std::string& src);
    // 花引号归一（原 SimpleContainer::normalize_quotes，getLayout 专用）
    static std::wstring normalize_quotes(const std::wstring& src);

    Microsoft::WRL::ComPtr<IDWriteFactory3>    m_dwrite;
    Microsoft::WRL::ComPtr<IDWriteTextAnalyzer> m_analyzer;   // 与原容器一致（创建未使用）
    // add_private_font_memory 用的系统内置内存字体加载器（IDWriteFactory5，懒创建）
    Microsoft::WRL::ComPtr<IDWriteInMemoryFontFileLoader> m_memFontLoader;

    Microsoft::WRL::ComPtr<IDWriteFontCollection> m_privateFonts;
    Microsoft::WRL::ComPtr<FileCollectionLoader> m_loader;
    std::vector<Microsoft::WRL::ComPtr<IDWriteFontFile>> m_defaultFontFiles; // 系统阅读字体文件
    std::vector<Microsoft::WRL::ComPtr<IDWriteFontFile>> m_privateFontFiles; // 书内/用户字体文件

    std::unordered_map<std::string, LayoutEntry> m_layoutCache;
    std::unordered_map<std::string, float> m_textWidthCache;
    // D9：create_font 成功路径登记 句柄→(字号, 字族)，text_width/getLayout 用它
    // 构造稳定缓存键，替代句柄裸值（地址复用跨字体串宽）；delete_font 时注销
    std::unordered_map<litehtml::uint_ptr, std::pair<int, std::string>> m_fontDesc;

    // 容器注入的书内字体别名索引（生命周期 ≥ 本对象；可为 null）
    const std::unordered_map<FontKey, std::vector<std::string>>* m_fontBin = nullptr;
};

// 工厂：SimpleContainer 构造时创建（IMetrics 唯一 Windows 实现）
std::unique_ptr<IMetrics> create_dwrite_metrics();

} // namespace render
