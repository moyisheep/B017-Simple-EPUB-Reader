#pragma once
// Split from HostInternal.height — ChapterTextIndex, ContStreamDoc, UnitRasterState, TabState.
// Value types shared across host modules.

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../Widgets/Widgets.h"
#include <litehtml/document.h>
#include <litehtml/render_item.h>
#include <litehtml/el_text.h>

#include "../Book/Book.h"                 // Book (shared_ptr member in TabState)
#include "../Core/NavHistory.h"           // SIMP-9：正文链接返回栈（navhist::Stack）
#include "../Render/RenderInterfaces.h"   // render::IMetrics
#include "../Render/SdlBackend.h"         // render::SdlRenderTarget（target 已抽象为 IRenderTarget）
#include "../Core/SelectionModel.h"       // sel::Range, TextRange, Point, Rect, PageTextLine
#include "../Render/VerticalMapping.h"    // vertical::Hit（竖排命中）
#include "NotifyPayload.h"                // notify::LoadFailureInfo（错误页结构化字段）
#include "../Render/ReadingLayout.h"      // reading::AutoScrollController, ReadingViewPrefs
#include "ScrollMetrics.h"                // scrollmetrics::BookMetrics

namespace ui_portable {

class PortableContainer;   // forward

// ---- 字符级文本索引（扁平章节文本 + SoA 几何）----
// 一次 DFS 走 render_item 树收集全部文本项，绘制串按文档序拼成一个扁平串，
// 选区退化为该串上的两个字节偏移（见 sel::TextRange）。生命周期 = litehtml::document
// 对象：zoom 只是 canvas 变换不重排，索引跨 zoom 稳定；改宽度/换章会新建 document。
struct ChapterTextIndex {
    enum Kind : std::uint8_t {
        kText = 0,    // 正常绘制并参与高亮
        kHidden = 1,  // 空白项且 !draws_spaces：占排版宽度、计入复制，但不画不高亮
    };

    const litehtml::document* doc = nullptr;
    std::string                    text;        // 全章绘制串（块边界就地插 '\n'）
    std::vector<std::uint32_t>     item_begin;  // 每项在 text 中的起始字节
    std::vector<std::uint8_t>      item_kind;   // Kind
    std::vector<float>             bx, by, bw, bh;   // SoA 文档坐标盒（命中扫描连续访存）
    std::vector<litehtml::uint_ptr> item_font;
    // 字符边界前缀 advance 表（文字选择重设计 P1）：cum_begin[i]..cum_begin[i+1] 是第 i 项
    // 各字符首字节处的累计 advance（项内坐标，末点 = 项宽）。有表时 item_byte_at 只做
    // float 二分 —— 拖动路径不再构造前缀串、不再调度量。长度 <= 1 的项不建表（两值相等）。
    std::vector<float>         cum;
    std::vector<std::uint32_t> cum_begin;
    // 按 by 分桶的 CSR 索引：命中只需扫 1–2 个桶，不必线性扫全章。
    std::vector<std::uint32_t>     bucket_start;   // size = 桶数 + 1
    std::vector<std::uint32_t>     bucket_items;
    // SIMP-29 D8：版式指纹（reading::layout_key）+ 章序号。只比 doc 指针不够：
    // 设置变化重建文档时新文档常在旧地址重新分配，指针相等会冒充「同一版式」，
    // 表现为「改段距/版心/字号后搜索命中位置偏移、划选高亮错行」。
    std::uint64_t                  layout_key = 0;
    int                            spine = -1;
    float row_base = 0.0f;
    float row_h = 64.0f;   // >= 最大项高，保证命中只需查 [b-1, b] 两个桶
    bool  ready = false;

    std::size_t item_count() const { return item_begin.size(); }
    std::uint32_t item_end(std::size_t i) const
    {
        return i + 1 < item_begin.size() ? item_begin[i + 1]
                                         : static_cast<std::uint32_t>(text.size());
    }
    void clear()
    {
        doc = nullptr;
        text.clear();
        item_begin.clear();
        item_kind.clear();
        bx.clear(); by.clear(); bw.clear(); bh.clear();
        item_font.clear();
        cum.clear();
        cum_begin.clear();
        bucket_start.clear();
        bucket_items.clear();
        layout_key = 0;
        spine = -1;
        row_base = 0.0f;
        row_h = 64.0f;
        ready = false;
    }
};

// ---- 连续流式（ChapterStream）视口窗口文档池 ----
// P1b：视口可跨多章（短章簇），锚点章之外的可视章文档统一放窗口池，
// 池按 spine 索引；未就绪的章向 worker 申请预排版（UI 线程不排版）。
// container 随文档保活：litehtml 文档只持容器的裸指针，容器先析构会让文档悬空。
struct ContStreamDoc {
    // 容器必须先声明：成员按声明逆序销毁，litehtml 文档只持容器裸指针，
    // 若 doc 先于 container 销毁，~document 会访问已释放的容器（退出时 0xC0000005）。
    std::shared_ptr<PortableContainer> container;
    litehtml::document::ptr doc;
    float height = 0.0f;
    int layoutW = 0;
    const void* book = nullptr;
};

// 连续流式窗口半径（章）：锚点两侧各保留/预排版的最大章数。
constexpr int kStreamWindowRadius = 8;

// ---- P2 按单元条带缓存（页族/FXL 连续流式）----
// 单元文档不可变 → 按 (doc, spine, 书, 几何, 主题) 烘一次即可跨晋升复用；
// 呈现只做整数行拷贝，避免每帧重绘整页大图（实测 image_ms ≈ 70ms/帧）。
struct UnitRasterState {
    widgets::Image image;              // RGB24：w_phys × rows
    union { int w = 0; int width; };
    int rows = 0;
    const void* doc = nullptr;
    const void* book = nullptr;
    int spine = -1;
    float unitH = 0.0f;         // 单元文档高（文档 px）
    float zoom = 0.0f;
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    float dsf = 0.0f;
    std::uint64_t theme = 0;
    unsigned long long tick = 0;    // LRU
    bool valid = false;
};
constexpr int kUnitRasterSlots = 3;

// ---- 方案 A（per-tab 宿主实例化）：每标签一份的阅读状态 ----
// 从 HostState 迁出的 per-book 字段：书/文档/容器/渲染目标、位置、各类缓存、
// 连续页带、阅读偏好、查找/选区、进度锚点。共享 UI 壳（wx 控件/标签管理/应用级
// 计时）仍留 HostState。g_host.active 指向当前标签的 TabState；标签切换=换指针。
// 选区变化后的增量重绘范围（文字选择重设计 P1）。语义 = SIMP-22 的 ViewPaintScope：
// band 为**物理像素**、画布客户区坐标的半开区间；sceneDirty=false 表示正文像素与基帧
// 逐像素相同（只有叠加层变了）。任何正文失效都必须把 sceneDirty 置回 true。
struct SelPaintScope {
    bool band = false;
    int  x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool sceneDirty = true;
};

struct TabState {
    // ---- R3：统一书身份（标签唯一真源）----
    // path 为打开时的原始 UTF-8 路径（显示/recorder 用）；identityKey 是
    // book_identity_key(path) 的规范化结果（绝对化+lexically_normal+generic 斜杠+
    // Win 大小写折叠），同书不同写法（大小写/斜杠/相对绝对）得到同一键。
    std::string path;
    std::string title;
    std::string identityKey;
    bool loaded = false;     // 本标签是否已完成 open_book
    bool posKnown = false;   // 本会话已有内存位置快照（优先于 recorder 异步落库）
    // SIMP-9：正文链接返回栈（每标签一份；脚注弹窗预览不压栈，只有真跳转才压）。
    navhist::Stack navHistory;
    // C：最近激活序号（单调递增）。保活池超限时据此选最久未激活的后台标签驱逐。
    std::uint64_t lastActiveSeq = 0;

    std::unique_ptr<render::IMetrics> metrics;
    std::unique_ptr<render::IRenderTarget> target;   // 后端无关（Skia/SDL 经 create_target 选择）
    std::unique_ptr<PortableContainer> container;
    // 连续流式锚点章文档的容器（保活：litehtml 文档只持容器裸指针）。
    // 必须声明在所有文档成员之前，保证它比这些文档后销毁。
    std::shared_ptr<PortableContainer> contDocContainer;
    std::shared_ptr<Book> book;
    // 状态栏刷新路径的 format_info 缓存（见 Book.height BookFormatInfoCache）。
    BookFormatInfoCache formatInfoCache;
    litehtml::document::ptr doc;

    // 章节文档/排版缓存身份键
    const Book* cacheBook = nullptr;
    int cacheSpine = -1;
    std::string cacheHtml;
    std::string cacheUserCss;   // 注入的 user CSS（data/user.css）；变化即需重建文档
    // SIMP-29：排版状态指纹（reading::layout_key）。这里是文档缓存的**唯一**排版判据：
    // 字号/行距/版心/字体族/段距/缩进/对齐/挤压/视图模式全部进同一把键，新增设置项
    // 只要进 ReadingState 的字段表就自动生效，不再需要在这里补比较语句。
    // cacheFontSize..cacheSizeOverride 为历史逐字段镜像，仅作诊断/回显，不参与命中判定。
    uint64_t cacheStateKey = 0;
    int cacheFontSize = -1;
    float cacheLineHeight = -1.0f;
    int cacheDocWidth = -1;
    int cacheLayoutW = -1;
    int cacheWidthMode = -1;
    std::string cacheFontFamily;
    bool cacheFamilyOverride = false;
    int   cacheParaSpacing = -1;
    float cacheIndentEm = -1.0f;
    bool  cacheJustify = false;
    bool  cacheSizeOverride = false;

    // 章节预处理结果缓存
    const Book* preBook = nullptr;
    int preSpine = -1;
    uint64_t preFp = 0;
    bool preCont = false;
    std::string preRaw;
    std::string preHtml;
    std::string prePlain;

    int cur_spine = 0;
    float scroll_y = 0.0f;
    float doc_h = 0.0f;
    float zoom = 1.0f;
    // 用户主动缩放标记：置位后 apply_single_page_fit 不再用 contain 适配覆盖 zoom
    // （扫描书必须能放大）。换书/换标签各自新建 TabState 自然回落到 false，
    // 双击复位（zoom_reset）也会清除它。
    bool zoom_user = false;

    // 全书高度索引与虚拟滚动条
    scrollmetrics::BookMetrics bookMetrics;
    std::vector<uint32_t> bookMetricChars;
    bool bookMetricsReady = false;
    const Book* bookMetricsBook = nullptr;
    // SIMP-29：章高表有效性判据 = reading::layout_key（排版状态指纹）+ 版宽。
    // 逐字段镜像（下面几行）只留作诊断回显，不再参与判定。
    uint64_t bookMetricsStateKey = 0;
    int bookMetricsFontSize = -1;
    float bookMetricsLineHeight = -1.0f;
    int bookMetricsLayoutW = -1;
    std::string bookMetricsFontFamily;
    bool bookMetricsBodyFont = false;
    bool bookMetricsBodyFamily = false;
    bool bookMetricsCont = false;
    std::string bookMetricsLoadedFile;
    float offset_x_doc = 0.0f;
    float offset_y_doc = 0.0f;
    // 版心横向平移（文档 px）：固定宽度放不下时把 offset_x_doc 往负方向推，
    // 范围由 reading_offset_x_doc() 钳到 [-(layout_w - avail_w), 0]；0 = 从 0 点渲染。
    float pan_x_doc = 0.0f;
    // 竖排列轴连续平移（文档 px，负 = 内容左移/看后一列）。与 verticalScrollX 的分工：
    // verticalScrollX 只存**整页步进**的页原点（翻页后仍是整页整数倍），
    // 平移残差放这里；两者之和是真正下发给绘制/命中的列轴偏移。
    float verticalPanX = 0.0f;

    // 查找/选区
    std::vector<size_t> hitOffsets;
    std::string chapterPlain;
    // 竖排阶段 1 边界：当前章含图/表/MathML → 整章回退横排（reading_vertical_active 读它）。
    bool chapterHasGraphics = false;
    int findSel = -1;
    sel::Range  selection;   // 矩形语义：DjVu zone 划选 / spread 槽位反算
    sel::TextRange textSel;  // 字符级：章节扁平文本的字节区间（正文默认路径）
    std::string pendingFragment;
    std::string copiedText;
    bool pendingHit = false;
    size_t pendingHitOffset = 0;
    // 导航单一出口的落点记录：入口折算出的目标锚点（章 + 章内偏移），
    // 只用于验证/诊断（跳转后比对「实际 scroll_y」与「目标 local」）。
    bool   navTargetValid = false;
    int    navTargetSpine = -1;
    double navTargetLocal = 0.0;
    double navTargetLineH = 0.0;   // 目标行的行高（验收判据「误差 ≤1 行高」用）

    // SIMP-97：字号/行距/版宽变化保位置——改前抓视口首字符 (spine, 文本字节偏移)，
    // 重排落地后按 text_offset_y 回到同一字符（reading-view-plan §二.4）。
    bool          reflowAnchorValid = false;
    int           reflowAnchorSpine = -1;
    std::uint32_t reflowAnchorOffset = 0;

    // 左键手势：按下点（客户区）+ 是否已越过拖动阈值。点击与拖动分离后，
    // 单击不再清选区/起选区，链接点击不受影响。
    bool      selArmed = false;
    bool      selDragging = false;
    sel::Point selDownClient{ 0.0f, 0.0f };

    // 字符级文本索引（每 litehtml::document 一份；zoom 不重排，故跨 zoom 稳定）
    ChapterTextIndex textIndex;

    // 拖动选区基帧缓存
    widgets::Image  baseFrame;
    int      baseFrameW = 0;
    int      baseFrameH = 0;
    bool     baseFrameValid = false;
    widgets::Image  displayFrame;
    // displayFrame 每次被改写递增；落屏位图缓存据此判断是否需要重转。
    std::uint64_t displayFrameSeq = 0;
    // 条带滚动帧不再每帧把基帧整幅拷进 displayFrame（3.4MB/帧）；此时置位，
    // 需要镜像内容的消费者（测试截图）先调 sync_display_frame() 补齐。
    bool displayMirrorStale = false;
    const litehtml::document* baseFrameDoc = nullptr;
    int      baseFrameSpine = -1;
    float    baseFrameZoom = 0.0f;
    float    baseFrameScrollY = 0.0f;
    float    baseFrameOffsetX = 0.0f;
    float    baseFrameOffsetY = 0.0f;
    std::uint64_t baseFrameThemeKey = 0;
    // 流式条带复用额外口径：逻辑视口、物理缩放（zoom*dsf）、邻章窗口 epoch、行位移累计残差。
    int      baseFrameLogW = 0;
    int      baseFrameLogH = 0;
    float    baseFrameScale = 0.0f;
    int      baseFrameStreamEpoch = -1;
    // 连续流基帧「可视单元 + 就绪态」签名：邻章回投改变可视内容时条带复用必须失效。
    uint64_t baseFrameFlowKey = 0;
    float    stripShiftCarry = 0.0f;
    widgets::Rect   lastSelRefreshRect;
    SelPaintScope selPaintScope;   // 本帧选区增量重绘范围（refresh_selection_region 写）
    // 取证计数（P1 判据：band 帧占比 / 是否真的走了增量路径）。
    unsigned long long selBandFrames = 0;
    unsigned long long selFullFrames = 0;
    // P2：拖动按帧合并 —— motion 只记最新点，解算在帧边界做；抬起前 force flush 落定终点。
    bool       selPending = false;
    sel::Point selPendingDoc;
    unsigned long long selFlushedFrame = 0;   // 上次解算发生在哪一帧（displayFrameSeq）
    unsigned long long selFlushCount = 0;     // 解算次数（取证：n 个 motion 实际解算了几次）
    // P2：拖到视口外时的边缘自动滚动速度（DIP/帧；0 = 停）。
    float      selScrollSpeed = 0.0f;
    unsigned long long selScrollTicks = 0;
    // band 增量的前置条件：displayFrame 必须已由同几何的一次**整帧**写入填满（否则 band
    // 之外会是更早一帧的像素，实测表现为「band 内正确、band 外残留」）。正文失效即清零，
    // 拖拽快速路径写完整帧后置真。
    bool selBandArmable = false;

    // 选区命中 run 矩形缓存
    std::vector<sel::Rect> selHitRects;
    bool     selHitValid = false;
    // 字符级路径的缓存键（矩形只依赖 begin/end 与几何，滚动不改变文档坐标）。
    bool     selHitTextValid = false;
    bool     selHitVertical = false;   // 高亮矩形来自竖排布局（缓存键要区分两根轴）
    std::uint32_t selHitTextBegin = 0;
    std::uint32_t selHitTextEnd = 0;
    bool     selHitClientSpace = false;
    sel::Point selHitAnchor{ -1.0e9f, -1.0e9f };
    sel::Point selHitFocus { -1.0e9f, -1.0e9f };
    const litehtml::document* selHitDoc = nullptr;
    const litehtml::document* selHitPrevDoc = nullptr;
    const litehtml::document* selHitNextDoc = nullptr;
    float    selHitPrevH = 0.0f;
    float    selHitNextH = 0.0f;
    float    selHitZoom = 0.0f;
    float    selHitScrollY = 0.0f;
    float    selHitOffsetX = 0.0f;
    float    selHitOffsetY = 0.0f;
    float    selHitLayoutW = 0.0f;

    // hover 命中缓存
    litehtml::element::ptr hoverOverCache;
    litehtml::element::ptr hoverTargetFromOver;
    litehtml::element::ptr hoverRiTarget;
    sel::Point hoverRiPoint{ -1.0e9f, -1.0e9f };
    const litehtml::document* hoverRiDoc = nullptr;

    // DjVu zone 行按页缓存
    const Book* zoneBook = nullptr;
    int         zonePage = -1;
    std::vector<sel::PageTextLine> zoneLines;

    // 图片窗多图切换（本章图片表快照）

    // 进度锚点
    bool        pendingAnchor = false;
    float       pendingRatio = -1.0f;
    // 保存时的文档总高（<0 = 旧记录未存）：零级像素路径用它判断「排版没变」，
    // 不用可用高度——可用高度随窗口大小变，会把「窗口变大」误判成排版变化。
    float       pendingDocH = -1.0f;
    std::string pendingSnippet;
    std::string pendingFingerprint;
    int         pendingLastOffset = 0;

    // 状态位
    bool homeActive = false;
    // 自绘提示页整页模式（0 无 / 1 错误页 / 2 空章页，见 NoticePage.height）：与 homeActive 同级，
    // 不建 litehtml 文档；noticeSpine 记该空章页对应的 spine（换章即退出提示页）。
    int noticePage = 0;
    int noticeSpine = -1;
    std::string lastError;
    int lastErrorKind = 0;
    // 结构化失败信息（错误码/阶段/涉及文件/技术细节）；空 = 本次失败未带结构化信息，
    // 错误页按 lastErrorKind 兜底。lastError/lastErrorKind 的语义不变。
    notify::LoadFailureInfo lastFailure;

    // E1 阅读体验（per-book）
    reading::AutoScrollController autoScroll;
    reading::ReadingViewPrefs viewPrefs;
    bool viewPrefsLoaded = false;
    int spreadIndex = 0;
    float verticalScrollX = 0.0f;
    float verticalContentW = 0.0f;
    // 回退跨章请求「落在本章末页（列尾）」：换章后列宽要等下一次竖排绘制才知道，
    // 翻页处算不出上限，因此只置位，由 paint_vertical_reading 在算出上限后一次性消费。
    bool verticalLandEnd = false;
    // 竖排几何缓存：绘制时落库，命中/选区读**同一份**（单一真源）。
    // verticalLayoutValid=false 表示当前没有可用的竖排几何（非竖排模式/尚未绘制）。
    reading::VerticalLayout verticalLayout;
    float verticalMargin = 0.0f;   // 绘制时叠加到字形上的页边距（文档 px）
    bool verticalLayoutValid = false;
    // 竖排选区锚点：TextRange::set 会把 begin/end 规范化成升序，方向会被吃掉，
    // 因此锚点单独存，拖动时以它为起点重新求区间。
    std::uint32_t verticalSelAnchor = 0;
    litehtml::uint_ptr verticalFont = 0;
    int verticalFontSize = -1;
    std::string verticalFontFamily;

    int spreadCachePage[2] = {-1, -1};
    int spreadCacheW[2] = {0, 0};
    int spreadCacheH[2] = {0, 0};
    std::vector<std::uint8_t> spreadCacheRgba[2];
    litehtml::document::ptr fxlDocOther;
    int fxlDocOtherSpine = -1;
    int fxlDocOtherLayoutW = 0;
    const void* fxlDocOtherBook = nullptr;

    // 连续页带相邻章缓存
    litehtml::document::ptr contNextDoc;
    int contNextSpine = -1;
    int contNextLayoutW = 0;
    float contNextHeight = 0.0f;
    const void* contNextBook = nullptr;
    litehtml::document::ptr contPrevDoc;
    int contPrevSpine = -1;
    int contPrevLayoutW = 0;
    float contPrevHeight = 0.0f;
    const void* contPrevBook = nullptr;

    // P1b 连续流式视口窗口：视口相交章文档池（不含锚点章）+ 挂起的全局目标。
    // contStreamEpoch：窗口变更计数（绘制/缓存快照用）。
    // contPendingG：邻章文档未就绪时挂起的目标全局坐标，文档到位后继续推进。
    std::map<int, ContStreamDoc> contStream;
    int contStreamEpoch = 0;
    UnitRasterState unitRasters[kUnitRasterSlots];
    unsigned long long unitRasterTick = 0;
    double contPendingG = -1.0;
    // 高度表未就绪期间累积的滚动量（文档 px）：建表后一次性补上，
    // 否则「开书那一刻的滚动」会被静默丢弃（用户感受是刚打开时滚不动）。
    double contPendingScroll = 0.0;

    // 目录映射（per-book）：批 6 后目录模型统一由 TocListView 持有，
    // 选中回写不再需要 suppressTocEvent（程序化选择不触发 OnActivate）。
};

} // namespace ui_portable
