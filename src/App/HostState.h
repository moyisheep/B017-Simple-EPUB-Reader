#pragma once
// Split from HostInternal.height — BandSlotState, HostState, g_host extern, host_init_active().

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>


#include <litehtml/el_text.h>

#include "HostTypes.h"              // TabState
#include "HostWidgets.h"           // FindHitList, PaletteList, FbsSession, BookStat, StatsData
#include "StatusBarView.h"         // StatusBarView
#include "TocListView.h"           // TocListView
#include "TabStripView.h"          // TabStripView
#include "TabHost.h"               // TabHost
#include "MenuBar.h"               // MenuBar
#include "Splitter.h"              // Splitter
#include "ScrollBar.h"           // ScrollBar
#include "GenerationGate.h"        // uigate::GenerationGate
#include "BookSessionState.h"      // BookSessionState (reference in comments only — but keep for safety)
#include "PaletteCatalog.h"        // palette::Entry

namespace ui_portable {

// 滚动高带缓存槽：一块按设备像素渲染的位图 + 其虚拟文档坐标/渲染上下文。
// 双槽轮换：当前视口带 + 空闲预渲染的前向邻带，连续滚动可先消费两槽再同步补渲染。
struct BandSlotState {
    widgets::Image image;              // RGB24：w × rows
    union { int w = 0; int width; };
    int rows = 0;
    float base = 0.0f;          // 带顶的虚拟文档坐标（三章窗口口径，可为负）
    bool valid = false;
    const void* doc = nullptr;
    int spine = -1;
    float zoom = 0.0f;
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    float dsf = 0.0f;
    std::uint64_t theme = 0;
    int viewHPhys = 0;
    // 烘焙时邻章快照：带像素里的 prev/next 切片由它们决定。邻章身份或高度
    // 变化必须令带失配重烘，否则会把"邻章未就绪时烘出的空白区域"当作
    // 新章内容长期复用（连续滚动整屏空白的根因）。
    const void* prevDoc = nullptr;
    const void* nextDoc = nullptr;
    float prevH = 0.0f;
    float nextH = 0.0f;
};

struct HostState {
    // ---- 方案 A：per-tab 阅读状态池 ----
    // R3：tabStates 是标签状态的唯一真源（无平行数组）；active 指向当前标签。
    // 兼容层：下方 per-tab 字段以「转发引用」暴露——实际存储已迁 TabState，
    // HostState 保留同名访问函数不可行（字段是数据成员），故采用指针代理：
    // 每个 per-tab 字段在 HostState 中是 TabState* 的偏移访问。
    // 为保持 1297 处 g_host.xxx 语法不变，这里用匿名联合+引用成员不可重绑，
    // 最终方案：HostState 不再持有 per-tab 数据成员，改为 active 指针 +
    // 批量脚本把 g_host.<per-tab> 改写为 g_host.active-><per-tab>。
    std::vector<std::unique_ptr<TabState>> tabStates;
    TabState* active = nullptr;
    // 单标签/首页兜底：无标签时 active 指向这里（行为与旧单例等价）。
    TabState defaultTab;

    Splitter* splitter = nullptr;
    TocListView* toc = nullptr;   // 目录栏自绘扁平分级列表（批 6）
    widgets::Widget* canvas = nullptr;
    widgets::Widget* canvasWrap = nullptr;   // 画布 + 原生纵向滚动条横向容器
    ScrollBar* vscroll = nullptr;  // 文档区自绘纵向滚动条（主题 token 绘制，不抢焦点）
    // SIMP-34 取证用：壳层自绘菜单顶栏的指针（壳启动时注册）。只为「滚动期间 chrome
    // 颜色是否逐字节不变」这类判据能抓到真实界面，不参与任何产品逻辑。
    widgets::Widget* uiBar = nullptr;
    // v2 状态栏：宿主根面板底部一行自建（章节主字段 + 右侧排版元信息），不用原生 wxStatusBar。
    StatusBarView* statusRow = nullptr;   // 状态栏 v3 自绘行（进度线 + 分段指标）
    widgets::MenuBar* menubar = nullptr;   // 原生菜单数据模型（自绘顶栏见 uiBar）

    // A2：目录展开状态按书记忆。tocStateBookPath = 当前目录模型的书路径；
    // 切书/退出时由 flush_toc_state() 收集展开节点写入 g_cfg.toc_state。
    std::string tocStateBookPath;

    // batch25：标签状态唯一真源是 tabStates（见结构体顶部）；tabs 仅是内容页
    // 容器（wxSimplebook，无原生页签），可见标签条由 tabStrip 自绘。
    TabHost* tabs = nullptr;
    TabStripView* tabStrip = nullptr;   // 自绘标签条（多标签时显示）
    bool suppressTabEvent = false;
    // 当前标签下标不再单独维护：读时用 tab_index_of(g_host.active) 反查。
    // CrashFix：open_book 重入抑制位。开书过程中若定时器/模态消息泵再次投递
    // 开书事件，直接跳过，避免嵌套开书导致递归（旧版曾经异常对话框模态泵重入
    // 标签登记/排版路径，层层叠加耗尽栈）。
    bool openBookBusy = false;
    // 在途开书请求的路径：关闭该标签时据此作废代际，否则回投会把已关闭的标签
    // 重新登记成"幽灵标签"。
    std::string openPendingPath;
    // SIMP-72：启动即有目标（argv/拖放/恢复标签会话/续读最近一本）时的「打开中骨架」态。
    // true 期间无 book 的 render_current_chapter 不进入 homeActive（因此不调
    // home::load_data），doc_h=0；首帧由 on_paint 画 window_bg + 一行正在打开。
    // 开书落地 / 失败 / 回主页 / 目标落空时清除。
    bool startupOpening = false;
    std::string startupOpeningTitle;   // 骨架行里的书名（空 = 未知目标，仅「正在打开…」）
    // B-P1-1：异步开书代际令牌。每次 open_book 递增；后台解析完成回投 UI 时，
    // 仅当代际仍匹配才应用结果（快速连续开书 last-wins、开书中关窗作废）。
    uigate::GenerationGate openGeneration;
    // C：标签激活单调序号（只增），供保活池 LRU 驱逐判定最久未激活者。
    std::uint64_t tabActiveSeq = 0;

    // ---- per-tab 数据已迁 TabState（见结构体顶部 tabStates/active/defaultTab）----
    // 以下共享帧缓冲/应用级字段保留 HostState。

    // ---- P2：跨帧复用的离屏位图缓冲（on_paint 不再每帧分配 w*h*3 字节） ----
    widgets::Image paintImage;
    int paintW = 0;
    int paintH = 0;
    // P2-1：host 侧 RGBA→RGB 转换帧去重（消费后端只增的 pixel_sync_count）。
    bool paintHaveSrc = false;
    std::uint64_t paintLastSync = 0;
    std::size_t paintLastSize = 0;
    const void* paintLastTarget = nullptr;   // 计数归属的后端目标对象（换目标必重转）
    std::uint64_t paintConvertCount = 0;   // 诊断：实际执行 host 转换的帧数

    // ---- 滚动高带缓存：一次按设备像素渲染约 4 屏高的位图，带内滚动帧仅做行拷贝 ----
    // 大章场景绘制（litehtml 文本栅格/图片）约 40–60ms/帧，是滚动卡顿的主因；
    // 带内命中时单帧 ≈ 2 次 memcpy + 落屏。章界走虚拟三章窗口（prev/cur/next），
    // 背景图、单页居中偏移等场景不启用。
    BandSlotState bands[2];
    int bandRenderSlot = 0;     // 下次整带渲染优先覆盖的槽（双槽轮换）

    // 空闲预渲染：滚动停稳 180ms 且位置未变时，用空闲槽渲染紧邻的前向邻带。
    widgets::Timer* scrollPrefetchTimer = nullptr;
    widgets::Timer* frameRateTimer = nullptr;
    bool     frameRateEnabled = false;
    uint64_t frameRateLastPaint = 0;
    int64_t  frameRateLastUs = 0;
    float    frameRateValue = -1.0f;
    // 帧率窗口统计（仅统计有重绘的窗口，避免空闲窗口拉低最小/均值）
    int      frameRateSamples = 0;
    double   frameRateSum = 0.0;
    float    frameRateAvg = -1.0f;
    float    frameRateMax = -1.0f;
    float    frameRateMin = -1.0f;
    // 单帧绘制耗时（on_paint 全路径 RAII 计时，毫秒）
    float    renderMsLast = -1.0f;
    float    renderMsAvg = -1.0f;
    float    renderMsMax = -1.0f;
    float    renderMsMin = -1.0f;
    double   renderMsSum = 0.0;
    uint64_t renderMsFrames = 0;
    // 开书四段耗时（SR_TRACE=open 诊断；-1 = 本次会话尚未测到）。
    // 口径见 docs/perf/open-timing.md：解包 / 解析 / 排版 / 首帧，加总 = total。
    float    openUnpackMs = -1.0f;
    float    openParseMs = -1.0f;
    float    openLayoutMs = -1.0f;
    float    openFrameMs = -1.0f;
    float    openTotalMs = -1.0f;
    float prefetchScrollY = 0.0f;
    int prefetchSpine = -1;
    const void* prefetchDoc = nullptr;
    int lastBandDir = 1;        // 最近滚动方向（+1 向下 / -1 向上）

    // ---- B5/B6：查找条（#2 框架 + #3 命中列表自绘） ----
    widgets::Widget*    findBar = nullptr;
    draw::TextSink* findText = nullptr;       // 1px 输入承接器（显示与光标由浮层自绘）
    FindHitList* findHits = nullptr;
    std::wstring    findCountText;            // 自绘计数文案（右缘字段内）
    widgets::Timer*    findFocusTimer = nullptr;  // 失焦延迟收起浮层
    bool findKeepOpen = false;  // 测试钩子置位：采帧期间禁用失焦自动收起

    // ---- A1-2：命令面板浮层（Ctrl+K；复用查找浮层主题 token 与失焦收起口径） ----
    widgets::Widget*      palettePanel = nullptr;
    draw::TextSink*   paletteText = nullptr;
    PaletteList*  paletteList = nullptr;
    widgets::Timer*      paletteFocusTimer = nullptr;
    std::vector<palette::Entry> paletteRows;
    bool          paletteKeepOpen = false;
    std::function<void(const palette::Entry&)> paletteExecutor;

    // ---- A1-1/B-P1-2：全书搜索（worker 线程分片扫描；会话自持私有 Book+Searcher，
    //      原子进度节流回投 UI；cancel 时 join 后释放，关书/关窗安全终止） ----
    std::shared_ptr<FbsSession> fbsSession;
    widgets::Timer*    fbsTimer = nullptr;   // 保留字段：扫描线程化后不再启动，destroy/cancel 仍 Stop 兜底
    std::wstring    fbsProgressText;      // 自绘进度/汇总文案（空 = 不显示进度行）
    bool        fbsCancelVisible = false;  // 自绘"取消"胶囊显隐
    std::vector<fbs::Hit> fbsHits;
    bool fbsModeFull = false;
    bool fbsAutoJump = false;       // 测试钩子：扫描完成后自动选中首条命中并跳转

    // ---- B5：tooltip 弹层（#11；#39-4 文档悬停：文本摘要 / 图片缩略双形态） ----
    widgets::Widget* tooltip = nullptr;
    widgets::Widget* tooltipLabel = nullptr;
    widgets::Widget* tooltipBitmap = nullptr;
    widgets::Timer* tooltipTimer = nullptr;
    widgets::Timer* toastTimer = nullptr;   // 画布底部提示带的过期检查（200 ms 一跳）
    std::string tooltipPending;
    widgets::Image  tooltipImage;
    bool     tooltipIsImage = false;
    litehtml::element::ptr lastHoverEl;
    widgets::Point tooltipPos;

    // ---- B5：图片窗（#10） ----
    widgets::Widget*      imgPrev = nullptr;
    widgets::Widget*      imgNext = nullptr;
    widgets::Widget*  imgZoomLabel = nullptr;

    // ---- N3：自定义背景图解码缓存（路径变更时重建；空 = 无图，沿用纯色清屏） ----
    std::string  bgCachePath;
    int          bgCacheW = 0;
    int          bgCacheH = 0;
    std::vector<std::uint8_t> bgCacheRgba;

    // ---- B5：定时器（重排防抖 / 记录 tick / drain 落盘 / 测试钩子轮询） ----
    widgets::Timer* relayoutTimer = nullptr;
    widgets::Timer* recordTimer = nullptr;
    widgets::Timer* flushTimer = nullptr;
    widgets::Timer* hookTimer = nullptr;

    // ---- R1/R4：tick 计时与前台活跃判定 ----
    int64_t lastTickUs = 0;
    bool appActive = true;
    int64_t inactiveSinceUs = 0;

    // ---- B5：状态位（per-tab 部分已迁 TabState；themeChanged 为应用级） ----
    std::function<void()> themeChanged;   // N1：主题变更 → 壳层同步 wx 外观

    // ---- E1 阅读体验功能批：F8 自动滚屏定时器（应用级）；其余 per-book 态已迁 TabState ----
    widgets::Timer* autoScrollTimer = nullptr;

    // ---- B 平滑滚动：滚轮累积目标偏移，16ms 节拍按指数趋近（τ≈70ms）逼近；
    //      帧内走轻量滚动（跳过 recorder/sync_nav），落定时统一提交一次。
    //      文档/章/缩放切换或外部滚动改写 scroll_y 即取消动画。
    widgets::Timer* scrollAnimTimer = nullptr;
    struct SmoothScrollState {
        bool        active = false;
        float       target = 0.0f;     // 目标 scroll_y（锚点章内文档 px；非连续流模式）
        float       expected = 0.0f;   // 上帧写回的 scroll_y（检测外部滚动介入）
        // 连续流：动画跑在全局坐标 G 上（G = prefix(锚点) + scroll_y）。跨章只换锚点、
        // 不换坐标系，所以章界既不重置目标也不打断动画——这是「像无限滚动」的关键。
        bool        global = false;    // 本段动画是否跑在全局坐标上（模式切换即重启）
        double      targetG = 0.0;     // 目标全局坐标（文档 px）
        double      expectedG = 0.0;   // 上帧写回的全局坐标（检测外部滚动介入）
        float       zoom = 1.0f;
        int         spine = 0;
        const void* doc = nullptr;
        double      lastMs = 0.0;
        float       accum = 0.0f;      // 帧步进取整的亚像素余量（跨帧结转，保持平均速度）
    } smoothScroll;

    // ---- SIMP-83：开书中的挂起跳转锚点（与 pendingAnchor 同一条开书链路）----
    // open_book 是异步的（worker 解析 → CallAfter apply）。统计页点章行、目录点条目这类
    // 「顺带开书」的入口在 open_book 返回时书还没就绪，nav_go_anchor 落不下去；而
    // apply_open_book 随后会按记录库恢复「上次位置」，把目标盖掉。目标先挂在这里，
    // 由 apply_open_book 在恢复完成之后应用一次（后于恢复 ⇒ 目标优先）。
    struct PendingNavJump {
        bool        valid = false;
        int         spine = -1;
        double      local = 0.0;       // 章内文档 px（章首 = 0）
        std::string path;              // 申请时的在途开书路径：只对这本书生效
    } pendingNavJump;
};

extern HostState g_host;

// SIMP-83 反臂开关（只用于取证）：SR_NAVJUMP_OLD=1 关掉「开书挂起跳转」，
// 行为回到修前。同一二进制两臂，默认关（正式行为不变）。
inline bool navjump_old() {
    static const bool old = [] {
        const char* v = std::getenv("SR_NAVJUMP_OLD");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    return old;
}

// SIMP-83 时序打点：同一个单调钟的毫秒读数，只用于把「挂起 / 恢复 / 应用」三条
// 打点排成先后（SR_TRACE=open 时才落盘）。
inline double nav_trace_ms() {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---- 方案 A 兼容层初始化：active 兜底指向 defaultTab（单标签/首页路径等价旧单例）----
// 在 HostState.cpp 定义处调用；标签切换时由 TabsController 重指 active。
inline void host_init_active() {
    if (!g_host.active) g_host.active = &g_host.defaultTab;
}

} // namespace ui_portable
