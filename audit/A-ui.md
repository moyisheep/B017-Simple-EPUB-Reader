# A：UI 宿主与渲染层审查报告

审查日期：2026-11-18（静态审查，未运行、未修改源代码）
范围：SimpleReader/SimpleContainer.cpp(.h)、MainWindow.cpp、ViewWindow.cpp(.h)、main.cpp、ScrollBar.cpp、Tooltip.cpp、ImageView.cpp、FontPanel.cpp、HomePage.cpp、TocPanel.cpp、StatsPanel.cpp、AppBootstrap.cpp、AppSettings.cpp、Tools.cpp、Timer.cpp、MemoryFontLoader.cpp、Lang.cpp、Constants.h。
方法：rg 精确定位 + 逐片段通读全部约 9600 行；第三方库（litehtml/lunasvg/gumbo）只看调用侧。结论分级：确定 = 代码逻辑直接可证；高置信 = 依据充分但未运行验证；推测 = 已标注。
说明：所有行号以当前文件内容为准（rg 实测）；SimpleContainer.cpp 全文 3139 行。任务指定的 .zwork/audit/ 目录受运行时保护不可写，本报告改存于工作区根目录 audit/A-ui.md。

---

## P0 — 崩溃 / 数据损坏

### P0-1 BuildFontList 对 displayName 越界写 1 个 wchar_t（堆损坏）
【位置】SimpleReader/SimpleContainer.cpp:2948-2951
【现象】取 zh-cn 族名时：
```cpp
displayName.resize(len);
names->GetString(idx, displayName.data(), len + 1);
```
【根因】缓冲区只 resize 到 `len`，却把 `len+1`（含 NUL）当作实际大小传给 GetString，写字符串末尾 NUL 时越过 std::string 缓冲 1 个 wchar_t。上方 familyName 分支（resize(len+1)）是对的，displayName 分支抄漏。中文本地化名存在且非空时必触发；Release 下是静默堆破坏，可能延迟在无关位置崩溃。
【修复建议】`displayName.resize(len + 1)` 后再 GetString，最后 `pop_back()` 或 resize(len)；或仿照同文件 utf8_to_wide 的做法先查长度再写入。

### P0-2 create_font 失败时返回未初始化指针
【位置】SimpleReader/SimpleContainer.cpp:2576-2584
【现象】
```cpp
IDWriteTextFormat* textFormat;
m_dwrite->CreateTextFormat(..., &textFormat);   // HRESULT 未检查
```
【根因】CreateTextFormat 失败（字体集合被卸载、参数异常等）时 textFormat 保持未初始化，函数仍 `return reinterpret_cast<litehtml::uint_ptr>(textFormat)`，litehtml 将垃圾值当字体句柄保存，后续 text_width/draw_text 解引用即崩溃/UB。同类问题：构造函数中 D3D11CreateDevice / CreateSwapChainForHwnd / CreateDeviceContext 全部不检查 HRESULT（SimpleContainer.cpp:2826-2870），任一失败后对象继续被使用，present() 里 `m_swapChain->Present` 直接空指针崩溃。
【修复建议】检查 HRESULT，失败返回 0（litehtml 约定 0=无效）并让调用方回退默认字体；构造函数失败时置 failed 标志并在 present/输入系列入口早退。

### P0-3 悬浮预览的提示框在多媒体定时器线程上直接操作 litehtml/D2D
【位置】SimpleReader/AppBootstrap.cpp:479-499（delayed_show_tooltip 的 timeSetEvent 回调）→ 342-380（show_tooltip）
【现象】回调 lambda 在 mm 定时器线程执行：
```cpp
g_bootstrap->show_tooltip(std::move(t->html), std::move(t->width));   // 定时器线程
```
show_tooltip 内部执行 `g_cTooltip->m_doc = litehtml::document::createFromString(...)`（整个 HTML 解析+排版）与 `g_cTooltip->resize(width, height)`（SwapChain ResizeBuffers、D2D 重建目标位图）。
【根因】① D2D factory 以 D2D1_FACTORY_TYPE_SINGLE_THREADED 创建（SimpleContainer.cpp:2805），定时器线程调用 D2D/DXGI 与 UI 线程 WM_PAINT 的 present() 并发，无任何锁 → 未定义行为/崩溃；② `g_cTooltip->m_doc` 与 TooltipProc WM_PAINT（Tooltip.cpp:21-38）读 m_doc 无同步 → 悬垂/撕裂；③ TooltipPayload 用裸 new/delete，若 timeSetEvent 失败则泄漏（返回 0 时 payload 无人释放）。
【修复建议】回调里只 `PostMessage(g_hTooltip, WM_APP+n, payload)`，把 createFromString/resize 移回 UI 线程执行；payload 归属消息接收方释放。

### P0-4 show_tooltip / show_imageview 未判空新文档即解引用
【位置】SimpleReader/AppBootstrap.cpp:316-320（show_imageview）、358-361（show_tooltip）
【现象】
```cpp
g_cImage->m_doc = litehtml::document::createFromString(...);
int width = g_cfg.tooltip_width;
g_cImage->m_doc->render(width);     // 无判空
```
【根因】createFromString 解析失败返回 nullptr（畸形 HTML/内存不足），立即 `->render()` 空指针崩溃。点击图片预览（g_cfg.enableClickPreview 默认开）即走此路径。
【修复建议】判空后回退隐藏窗口并输出日志。

---

## P1 — 功能错误 / 资源泄漏

### P1-1 Lang::pick_language 控制流断裂：INI 中文偏好失效，系统语言检测成死代码
【位置】SimpleReader/Lang.cpp:103-127
【现象】
```cpp
if (n > 0 && n < sizeof(env))
if (g_pref_lang == "zh-CN") return std::wstring(L"zh-CN");   // 仅在环境变量存在时才检查
if (g_pref_lang == "en-US") return std::wstring(L"en-US");
{   // 这个裸块永远执行并 return，后面 GetSystemDefaultUILanguage 永远不可达
    const bool zh = (n >= 2) && ...;
    return zh ? ... : std::wstring(L"en-US");
}
```
【根因】第一个 if 的函数体只有第二条 if；两个 INI 判断与裸块之间的关系写错。后果（确定）：没有 SIMPLEADER_LANG 环境变量时，`g_pref_lang=="zh-CN"`（菜单里选了中文、写入 INI、重启后 set_preferred 设置，main.cpp:107-109）被跳过，裸块按空环境变量判 zh=false → **返回 en-US，中文界面重启后变英文**；`GetSystemDefaultUILanguage()` 的系统语言回退为死代码。
【修复建议】重组为：先查 g_pref_lang，再查环境变量，最后查系统 UI 语言；每级 return 明确。

### P1-2 getLayout / draw_text / text_width 引用计数失衡：IDWriteTextFormat 永不释放，layout 引用计数虚增
【位置】SimpleReader/SimpleContainer.cpp:1338-1343（getLayout AddRef 后所有路径都不 Release）、1421（draw_text 中 `layout->AddRef()` 无配对 Release）、2634（text_width 同样）
【现象】getLayout 入口对 hFont（IDWriteTextFormat*）AddRef，缓存命中/未命中/失败三条路径都不 Release；draw_text 与 text_width 又对返回的 layout 裸指针 AddRef 且无 Release。
【根因】AddRef/Release 不配对。后果：① 每个 create_font 出的 format 因累积外部引用，delete_font（2608-2614）Release 一次永远到不了 0 → 字体对象泄漏；② layout 引用计数随帧数线性增长（ULONG 溢出后行为未定义）。因为返回的是缓存裸指针，这个 AddRef 本来就多余——可直接删掉。
【修复建议】删除 getLayout 入口的 textFormat->AddRef()（缓存本身不拥有 format）；draw_text/text_width 不再对缓存 layout AddRef，或改用 ComPtr 局部持有并配对 Release。

### P1-3 clear()/clear_font_cache() 直接 clear 裸指针 map，泄漏全部 IDWriteTextLayout
【位置】SimpleReader/SimpleContainer.cpp:3109-3112（clear）、SimpleContainer.h:263（clear_font_cache 内联）
【现象】
```cpp
m_layoutCache.clear();   // map<string, IDWriteTextLayout*>，未逐项 Release
```
【根因】m_layoutCache 保存 CreateTextLayout 产生的裸指针（初始引用归 map 所有），clear 只丢指针不 Release → 每次触发点（改字号 ID_FONT_BIGGER/SMALLER/RESET、切字体、开关 EPUB 字体、WM_EPUB_OPEN 换书、析构——调用点见 MainWindow.cpp:781/878/884/890、FontPanel.cpp:34/63）泄漏整章全部文本布局对象，长时间阅读反复调字号内存持续上涨。
【修复建议】clear 前循环 `for (auto& kv : m_layoutCache) kv.second->Release();`。

### P1-4 getBitmap 缓存写入用错 API：emplace 恒失败，位图每帧重建+全图重新上传 GPU
【位置】SimpleReader/SimpleContainer.cpp:1535-1581
【现象】
```cpp
ComPtr<ID2D1Bitmap> bmp = m_d2dBmpCache[url];   // operator[] 已确保 key 存在
if (!bmp) {
    ...
    rt->CreateBitmap(..., &bmp);
    if (!bmp) return nullptr;
    m_d2dBmpCache.emplace(url, bmp);   // key 已存在 → emplace 是 no-op
}
```
【根因】operator[] 先插入 null 条目，随后 emplace 因 key 已存在静默失败，新位图永远进不了缓存；下一次 draw_image 再次 CreateBitmap（每帧一次全像素上传）。图片越多、帧率越高浪费越大。m_img_cache 侧 1573 行 `m_img_cache.emplace(url, frame)` 同样是无效调用（幸而 frame 是引用赋值，已生效）。
【修复建议】改为 `m_d2dBmpCache[url] = bmp;` 或 `insert_or_assign`。

### P1-5 FontDlgProc WM_CTLCOLORSTATIC 每消息泄漏一个 GDI 画刷
【位置】SimpleReader/FontPanel.cpp:45-62
【现象】
```cpp
HBRUSH hBrush = CreateSolidBrush(RGB(255, 255, 255));
return (INT_PTR)hBrush; // 注意: Windows会自动删除这个画刷   ← 注释错误
```
【根因】WM_CTLCOLOR* 返回的画刷由应用负责保活与释放，系统不会自动删除；对话框每条消息（重绘、hover、鼠标移动都会触发 WM_CTLCOLORSTATIC）都新建且从不保存/删除 → GDI 句柄持续泄漏，进程 GDI 上限（默认 10000）耗尽后整个进程绘图失效。同文件 WM_ERASEBKGND 分支（32-42）创建后立即 DeleteObject，是对的。
【修复建议】static HBRUSH 创建一次复用（或用 GetStockObject(WHITE_BRUSH)）。

### P1-6 Tick 定时器线程与 UI 线程无锁共享 ReadingRecorder / g_book / g_vd（std::string、vector 非原子）
【位置】SimpleReader/Tools.cpp:319-371（Tick，mm 定时器回调线程）；竞争方 MainWindow.cpp:406/456（g_recorder->flush()）、MainWindow.cpp:318-385（后台解析线程写 Book）
【现象】Tick 回调在独立线程里执行 `g_recorder->m_book_record.title = g_book->get_title()`（std::string 深拷贝赋值）、`m_time_frag.push_back(...)`、读 `g_vd->m_blocks`/`get_scroll_position()`，同时 UI 线程在 WM_EPUB_PARSED 里 flush()/openBook()、换书时后台线程重写 Book 内部结构。
【根因】Tick 的守卫 `m_book_record.id >= 0` 在换书场景下沿用上一本书的 id → 放行；此后对 g_book（新对象，正在被后台线程 load）调用 get_title()/get_chapter_name_by_id()、对 g_recorder 的 string/vector 与 UI 线程并发读写，全部无锁 → 数据竞争，典型表现为换书瞬间偶发崩溃。OnFlush（Tools.cpp:306-315）同样在定时器线程调 flush()，与 UI 的 flush 并发。
【修复建议】Tick 回调改为 PostMessage 到主窗口由 UI 线程汇总；或给 ReadingRecorder 的 record/time_frag 加 mutex，并在 g_parse_task 未完成时禁止 Tick 写 book 元数据。

### P1-7 UpdateCache 节流采用“丢弃”而非“合并/延迟”
【位置】SimpleReader/Tools.cpp:121-145
【现象】
```cpp
if (g_updateTimer) { return; }   // 定时器未到期 → 本次排版请求直接丢弃
g_updateTimer = timeSetEvent(g_cfg.update_interval_ms, 0, OnUpdateTimer, 0, TIME_ONESHOT);
```
【根因】OnUpdateTimer（386 行）只把标志清零，不补执行被丢弃的更新。滚轮滚动后紧跟字号/字体变更（或反之，间隔 < update_interval_ms）时，后者触发的 relayout/居中计算被静默吞掉，页面保持旧排版直到下一次无关的 UpdateCache。
【修复建议】改为“脏标志 + 到期统一执行”，或在定时器回调里重新执行被跳过的 update_doc/居中计算。

### P1-8 高 DPI 下排版/命中/滚动单位不一致（高置信推测：逻辑可证、未运行验证）
【位置】SimpleReader/main.cpp:276-278（PER_MONITOR_AWARE_V2）、SimpleContainer.cpp:1283-1286（GetDesktopDpi）、2647（`physical = tm.widthIncludingTrailingWhitespace * m_dpi_x / 96.0f`）、868-880（get_viewport 高度用物理像素）、ViewWindow.cpp:159/203/218（`pt.x / m_zoom_factor`，未除 dpi/96）
【根因】进程是 Per-Monitor V2，GetClientRect 返回物理像素；设备上下文被 SetDpi(m_dpi_x)（2881）后，所有绘制坐标按 dpi/96 放大到物理像素。于是：text_width 把 96-DIP 度量乘 dpi/96 当作“排版单位”，而排版单位随后又被 SetDpi 再放大一次；鼠标坐标只除 zoom 不除 dpi/96；get_viewport 高度直接给物理像素。96 DPI（100% 缩放）下三处口径恰好重合掩盖了问题；144 DPI（150%）下文本步进、点击命中、滚动距离互不匹配。
【修复建议】统一选定一种单位（建议：litehtml 排版单位=96-DIP）：text_width 直接返回 tm 宽度；鼠标物理坐标换算 `pt * 96 / dpi / zoom`；get_viewport 高度同乘 96/dpi。用 150% 显示器实测后收口。

### P1-9 选区/纯文本按“当前可见内容”每帧重建：滚动后选区错位、Ctrl+F 只搜可见区
【位置】SimpleReader/SimpleContainer.cpp:295-299（present 开头清空）、1372-1400+1399（record_char_boxes 重建 m_lines/m_plainText）、ViewWindow.cpp:309-360（普通滚动不清选区，仅 Ctrl+滚轮缩放 clear_selection）
【现象】m_selStart/m_selEnd 是 m_plainText 中的字符偏移，而 m_plainText 每帧由“本次 draw_text 被调用的可见文本”重新拼接；滚动一屏后同一偏移对应完全不同的字符 → 双击取词/复制拿到错位文本；find_and_select/find_next 只在可见范围内匹配（ViewWindow.cpp:75-90 只有 DjVu 有全文分支兜底）。
【根因】选区模型把“视口渲染副产品”当成了“文档状态”。
【修复建议】至少在滚动/重排后调用 clear_selection()；中期把 offset 改为章内文档坐标（litehtml 元素定位），m_plainText 仅供当前帧命中测试。

### P1-10 redraw_func 把视图客户区坐标当作主窗口坐标失效重绘
【位置】SimpleReader/ViewWindow.cpp:451-462
【现象】
```cpp
RECT rc{ g_center_offset + int(redraw_box.left()), int(redraw_box.top()) - offset, ... };
InvalidateRect(g_hWnd, &rc, FALSE);
```
【根因】redraw_box 换算后是视图窗口（g_hView）客户区坐标；g_hView 在主窗口客户区内偏移 (tocW, cyTB)（MainWindow.cpp:515-521 SetWindowPos），状态栏占底部。对 g_hWnd 按此坐标失效 → 重绘区域整体左移 tocW，hover/链接伪类刷新出现错位残影（开启 TOC 时必现）。应 InvalidateRect(g_hView, ...)。
【修复建议】目标窗口改 g_hView。

### P1-11 g_frame_count 头文件 static 定义：每个 TU 一份副本，帧率显示恒为 0
【位置】SimpleReader/Constants.h:56（`static UINT g_frame_count = 0;`）+ ViewWindow.cpp:392（`g_frame_count += 1`，ViewWindow.cpp 自己的副本）+ Tools.cpp:257-264（OnFrameRateTimer 读取/清零 Tools.cpp 的副本）
【根因】头文件里 `static` 变量按翻译单元实例化，读和写落在不同副本上 → 状态栏“帧率”永远是 0。
【修复建议】改为 main.cpp 定义 + Constants.h extern 声明。

### P1-12 present/resize 对设备丢失只 return，无任何重建路径
【位置】SimpleReader/SimpleContainer.cpp:407-410（EndDraw 返回 D2DERR_RECREATE_TARGET → 直接 return，注释写“重建”但无代码）、2773-2776（ResizeBuffers 返回 DXGI_ERROR_DEVICE_REMOVED/RESET → return，注释“（略）”）
【现象】驱动重置/UAC 切换/远程会话等设备丢失后：present 不再 Present、resize 留下空目标位图，阅读区永久黑屏/冻结，必须重启。其他 D2D 资源（m_brushPool、m_pageBackBrush、m_selBrush、m_backgroundBrush、m_d2dBmpCache）也无失效重置逻辑。
【修复建议】实现 recreate_device()：重建 D3D/D2D/交换链/目标位图，清空全部设备相关缓存后 InvalidateRect。

### P1-13 TocPanel::Load 对畸形 navPoint 顺序弹空栈后 st.back() UB
【位置】SimpleReader/TocPanel.cpp:45-53
【现象】
```cpp
while (st.size() > static_cast<size_t>(np.order + 1)) st.pop_back();
...
if (st.back() != SIZE_MAX)   // st 可能已被弹空
```
【根因】np.order = -1（畸形/被篡改的 navMap）时 `np.order+1==0`，循环把哨兵一起弹光，st 为空，`st.back()` 空 vector UB。
【修复建议】循环条件加 `!st.empty()`，或对 order<0 直接按 0 处理。

### P1-14 ScrollBarEx::WndProc 在 GWLP_USERDATA 就绪前解引用空指针
【位置】SimpleReader/ScrollBar.cpp:53-58
【现象】
```cpp
ScrollBarEx* self = (ScrollBarEx*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
case WM_PAINT: self->OnPaint(); return 0;   // 仅 SBM_* 分支有 if (self)
```
【根因】GetWindow（SetWindowLongPtr）在 CreateWindowExW 返回之后才调用（AppBootstrap.cpp:79）；创建期间/最早的 WM_PAINT、WM_PRINTCLIENT、鼠标消息（窗口按 WS_VISIBLE 创建）到达时 self 为空 → 崩溃。当前靠“WM_PAINT 是排队消息”侥幸不炸，属潜在崩溃。TocPanel::WndProc（TocPanel.cpp:87-91）写了判空，风格不一致。
【修复建议】统一 `return self ? self->HandleMsg(...) : DefWindowProc(...)`。

### P1-15 换书清缓存时 SVG 图像缓存被复制三份且绕过互斥锁
【位置】SimpleReader/Tools.cpp:665、892
【现象】
```cpp
g_cImage->m_img_cache[hash] = g_cMain->m_img_cache[hash];   // 直接访问，未持 m_imgCacheMutex
g_cTooltip->m_img_cache[hash] = g_cMain->m_img_cache[hash];
```
【根因】① m_img_cache 其余访问都持锁（isImageCached/addImageCache/getBitmap），此处裸访问破坏同步约定；② operator[] 在 addImageCache 失败（非法 SVG）时插入空条目并再复制两份；③ 每张 SVG 图像在三个容器各存一份 rgba+raw_data，内存×3。
【修复建议】封装持锁写入；子容器仅在展示时按需取用（getBitmap 已能从 m_img_cache 建 D2D 位图）。

---

## P2 — 性能

### P2-1 get_image_size 按值拷贝整个 ImageFrame
【位置】SimpleReader/SimpleContainer.cpp:859-865
```cpp
auto img = m_img_cache[src];   // 值拷贝：rgba + raw_data 两份大 vector
```
排版阶段每个 img 元素都调用一次，大图（数 MB）每帧拷贝。改 `const ImageFrame&` 即可。

### P2-2 record_char_boxes 每帧对每个字符调 HitTestTextPosition
【位置】SimpleReader/SimpleContainer.cpp:1372-1400
选区/命中测试基础设施在每次 draw_text 时逐字符调 DWrite 命中测试（每帧、每文本段、每字符一次 COM 调用）。一屏几千字符即数千次 COM 调用/帧，是绘制耗时的主要来源之一。建议仅当选区/悬停需要时惰性计算，或按行批量获取 DWRITE_HIT_TEST_METRICS。

### P2-3 每帧 Timer 堆分配 + TimerOutput::print 全量 OutputDebugStringA
【位置】SimpleReader/SimpleContainer.cpp:293（`std::make_unique<Timer>`）、424（print）；Timer.cpp:33-64
present 每帧新建堆对象；print 对 map 里每个条目格式化字符串并 OutputDebugStringA（内核调试调用，无调试器也有开销），每帧几十次。建议 Release 下剔除或用开关控制。

### P2-4 draw_conic_gradient 每次绘制做 512×512 逐像素 atan2 循环
【位置】SimpleReader/SimpleContainer.cpp:1924-1977
conic-gradient 每次出现在视口就重建 1MB 位图（约 26 万次 atan2/帧）。应缓存按（尺寸+角度+色标）键控的位图。

### P2-5 draw_borders 每边每帧新建画刷与多组 PathGeometry
【位置】SimpleReader/SimpleContainer.cpp:2081-2320
每元素每帧：outer/inner/borderGeo 三次路径几何 + CombineWithGeometry + 每条边 CreateSolidColorBrush/新 PathGeometry。应缓存几何（按矩形+圆角键）、复用 m_brushPool。

### P2-6 WM_MOUSEMOVE 全量扫描字符盒 + SetStatus 每次重建排序
【位置】SimpleReader/SimpleContainer.cpp:110-131（悬停状态栏扫描全部 m_lines）；Tools.cpp:455-486（每次 SetStatus 把 unordered_map 拷进 vector 再 sort）
鼠标每移动一像素执行一次；滚轮/键盘每 tick 也走 UpdateCache+SetStatus。建议悬停扫描限制在可见行附近或建 y 分桶索引；SetStatus 仅在内容变化时更新。

### P2-7 FontDlgProc 每条消息重新全量枚举字体集合
【位置】SimpleReader/FontPanel.cpp:9
`auto fontList = g_cMain->getFontList();` 位于对话框过程最外层，每个 WM_ 消息（含鼠标移动）都触发 BuildFontList 全集合遍历+字符串分配。应移入 WM_INITDIALOG，用 DWLP_USER 存指针。

### P2-8 主窗口 WM_SIZE 全量立即重绘
【位置】SimpleReader/MainWindow.cpp:519-527
`RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW)` 每次拖拽尺寸同步强制全部子窗口立即重绘，与 ViewWindow 的 60ms 防抖（ViewWindow.cpp:103-116）相抵——拖拽期间每条 WM_SIZE 仍然全量刷一遍。建议去掉 RDW_UPDATENOW，仅 INVALIDATE|ALLCHILDREN。

---

## P3 — 显示与体验

### P3-1 双击取词：点击落在行间隙时误用“最后一行”
【位置】SimpleReader/SimpleContainer.cpp:474-505
查找所在行的循环没有“未命中”出口，未命中时 lineStart/lineEnd 残留为最后一行的值，继续按最后一行选词。应在循环内用 found 标志，未命中直接 return。

### P3-2 夜间模式不作用于分页模式的纸面
【位置】SimpleReader/SimpleContainer.cpp:310-318（纸面画刷固定灰/白）、438-444（apply_theme 只重建背景刷）
page_mode 下 m_pageWhiteBrush 恒为纯白，夜间模式开启后“纸面”仍是高亮白块，与 #1e1e1e 背景冲突刺眼。建议 apply_theme 时按 night_mode 重建纸面两刷（或引入暗色纸面色）。

### P3-3 TocPanel 悬停即弹 tooltip（截断判断被注释）且 OnPaint 无双缓冲
【位置】SimpleReader/TocPanel.cpp:113-172（SetCapture + tooltip 总是显示，`//if (truncated)` 注释掉了判断）、93/236-270（逐行 FillRect+TextOut 直绘窗口 DC）
悬停任何目录项都闪 tooltip（MoveWindow 宽度用 fullW 可超出屏幕）；滚轮逐行重绘触发整面板闪烁。建议恢复 truncated 判断、OnPaint 改内存 DC 双缓冲。

### P3-4 加载占位文本用 GDI 与 D2D 交换链同窗口混绘
【位置】SimpleReader/ViewWindow.cpp:384-430
`g_book && !has_doc` 分支在 BeginPaint 的 DC 上 GDI DrawText，同一窗口其余消息走 D2D present。GDI 文本可能被随后的 Present 位块覆盖（加载完成瞬间占位文字闪没），背景也未擦除（WM_ERASEBKGND 的 D2D Clear 只进了后台缓冲不 Present）。建议占位提示也并入 present 管线绘制。

### P3-5 WM_MOUSELEAVE 为死代码：全工程无 TrackMouseEvent
【位置】SimpleReader/ViewWindow.cpp:277-287（处理分支）；rg 全工程无 TrackMouseEvent 调用（g_mouse_tracked 声明于 Constants.h:177、main.cpp:68，从未使用）
鼠标离开视图窗口时最后一个 hover 元素保持 hover 伪类，链接高亮/预览状态残留到下一次滚轮（滚轮里手动补发 on_mouse_leave）。建议在 WM_MOUSEMOVE 里补 TrackMouseEvent。

### P3-6 键盘/滚轮/惯性三套滚动边界不一致；ScrollWindowEx 滚的是父窗口
【位置】MainWindow.cpp:236-269（VK_UP/DOWN clamp 下界 -1.0f，ScrollWindowEx 作用在主窗口 hwnd）；ViewWindow.cpp:355-360（clamp 下界 -h/2）；Tools.cpp:277-283（惯性 clamp 下界 -h/2、上界 m_height-h，与键盘的 m_height-page 不同）
三个路径越界回弹量不同，滚动到底/顶时停留位置不一致；ScrollWindowEx 无 SW_SCROLLCHILDREN，视觉滚动依赖失效重绘，子窗口边缘可能一帧残影。建议统一滚动工具函数。

### P3-7 主窗口拖动分隔条用 LOWORD(lp)，多显示器负坐标回绕
【位置】SimpleReader/MainWindow.cpp:599-616
WM_LBUTTONDOWN/WM_MOUSEMOVE 用 `LOWORD(lp)` 判断 x（无符号 16 位），左手屏/负客户区坐标回绕成大数（>400 → 被 clamp 到 400）。应改 GET_X_LPARAM。

### P3-8 find_link_in_chain 在遇到 <p> 时提前终止，<a><p> 结构的链接预览失效
【位置】SimpleReader/AppBootstrap.cpp:256-265
向上遍历时先判 `tag=="p"` 就 break，再判 `"a"`；当 <a> 包裹 <p>（块级链接，EPUB 常见）时先遇到 p 直接退出，永远找不到 a。应先判 a 再判 p（或遇 p 时若仍有父节点则继续向上）。

### P3-9 get_html_of_image 守卫逻辑写反（&& 应为 ||）
【位置】SimpleReader/AppBootstrap.cpp:302
`if (!start && std::strcmp(start->get_tagName(), "img") != 0)` —— 短路后该条件永远只表达“start 为空”；非 img 元素照样被序列化预览。当前靠 on_element_click 的 img 判断兜底（SimpleContainer.cpp:1028），守卫本身无效。

### P3-10 SBM_SETPOSITION 走 LOWORD/HIWORD 打包 float（潜在截断；当前无调用方）
【位置】SimpleReader/ScrollBar.cpp:67-69
`(float)LOWORD(lp), (float)HIWORD(lp)` 把两个 float 塞进 16 位字段，章节高度/偏移超 65535 必截断。目前全工程无人发送 SBM_SETPOSITION（只有 SBM_SETSPINECOUNT 被用，MainWindow.cpp:428），属休眠缺陷；若启用需改用指针/结构传参。

### P3-11 copy_to_clipboard 对 SetClipboardData 失败不 GlobalFree
【位置】SimpleReader/SimpleContainer.cpp:183-203、AppBootstrap.cpp:513-533
OpenClipboard 成功后若 SetClipboardData 返回 NULL，hMem 仍归应用所有但既不 free 也不复用 → 每次失败泄漏一块。低频但真实。失败分支补 GlobalFree。

### P3-12 MemoryFontLoader::CreateCollection 传 nullptr loader，必然失败（死代码）
【位置】SimpleReader/MemoryFontLoader.cpp:9-37
`CreateCustomFontCollection(static_cast<IDWriteFontCollectionLoader*>(nullptr), ...)` 按 DWrite 契约 loader 不能为 NULL → 恒 E_INVALIDARG。当前无调用方；要么删除，要么注册真实 loader 后以 blobs 指针为 key。

### P3-13 每帧 Page 模式背景用 ±50000 巨型矩形填充
【位置】SimpleReader/SimpleContainer.cpp:312-317
FillRectangle(-50000..50000) 依赖 D2D 裁剪，缩放大时图元范围巨大；改为按 clip 矩形外扩一圈填充即可。

### P3-14 on_mouse_wheel 手工平移选区矩形补偿滚动（机制性 hack）
【位置】SimpleReader/SimpleContainer.cpp:154-166
仅滚轮路径把 m_sel_rects 平移 delta，滚动条拖拽/键盘翻页/跳转锚点后选区高亮停留在旧屏幕位置（与 P1-9 同根）。统一到 P1-9 的修复。

### P3-15 ImageView 滚轮缩放每次 tick 渲染两遍文档
【位置】SimpleReader/ImageView.cpp:45-85
先 `m_doc->render(g_imageviewRenderW)` 求当前尺寸判断是否顶满，再 `m_doc->render(renderW)` 求新高度——同一文档连续排版两次/每格滚轮。可缓存上次 render 宽度对应高度，仅在宽度变化时排版。

---

## 待证项（本轮未能定位/需要运行验证）

1. **P1-8 的实际症状**：DPI 单位不一致的逻辑链完整（PER_MONITOR_AWARE_V2 + SetDpi(dpi) + text_width×dpi/96 + 鼠标只除 zoom），但未在 150% 显示器实测；建议运行验证文字间距/点击命中偏差，再决定修复方案口径。
2. **分章模式（m_docs）下的选区坐标**：doc_at_y / draw 的 y 换算（SimpleContainer.cpp:3054-3078）与选区坐标系是否一致，需配合 VirtualDoc.cpp（不在本次范围）核对。
3. **FileCollectionLoader 析构引用计数**：构造处 `m_loader = new FileCollectionLoader()`（SimpleContainer.cpp:2887），若 wrl ComPtr 的 operator=(T*) 实现为 Attach 则无泄漏、为 AddRef 则泄漏 1 个引用；无崩溃风险，需对照所用 Windows SDK 的 wrl/client.h 确认。
4. **m_brushPool 无淘汰**：键空间是 RGBA 颜色数（上限约 1600 万），实际书籍用色有限，判定不构成实际问题；如书内大量动态色（渐变插值色不在池中），可在换书时清空——已观察到 clear() 会清空（3115），风险闭合。

## 建议的下一步（按收益排序）

1. 修 P0-1（BuildFontList 越界）与 P1-5（GDI 画刷泄漏）——一行级改动、风险确定。
2. 落地 P0-3（tooltip 移回 UI 线程）与 P1-6（Tick 移回 UI 线程/加锁）——消除两处并发崩溃面。
3. 实现设备丢失重建（P1-12）+ 修 getBitmap 缓存写入（P1-4）——一个正确性一个性能，都是局部改动。
4. 统一 DPI 单位口径（P1-8）并在高 DPI 环境回归；随后修选区模型（P1-9）。
5. 语言切换（P1-1）与 g_frame_count（P1-11）为低成本高感知修复。
