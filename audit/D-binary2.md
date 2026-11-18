# D-binary2 · PDF/DjVu/漫画解析审查（PDFBook / DJVUBook / DjVuCodec / DjVuIW44 / DjVuZP / CBRBook / RarUnpack / CBZBook）

- 日期：2026-11-18；方式：纯静态审查（未运行 msbuild、未改任何源码）
- 工作目录：`C:\Users\MoYi-Sheep\Desktop\SimpleReader_AI\SimpleReader_ChatGPT_V1\SimpleReader`
- 指定输出路径 `.zwork/audit/D-binary2.md` 被运行时拒绝写入（.zwork 为保留目录），本文件为替代输出。
- 审查文件：`Book/PDFBook.{cpp,h}`、`Book/DJVUBook.{cpp,h}`、`Book/DjVuCodec.{cpp,h}`、`Book/DjVuIW44.cpp`、`Book/DjVuZP.h`、`Book/CBRBook.{cpp,h}`、`Book/RarUnpack.{cpp,h}`、`Book/CBZBook.cpp`；另取证 `Book/BookFactory.cpp`、`SimpleReader/MainWindow.cpp`、`SimpleReader/Tools.cpp`、`SimpleReader/ViewWindow.cpp`
- 证据等级标注：【一手代码】= 当前仓库实现；【上游一致】= 与 unrar/libarchive 参考实现行为相同；【推测】= 未能完全定位/需动态验证

## 结论摘要（高置信）

1. **pdfium 动态加载与资源配对质量良好**：DLL 三级搜索、必需导出组校验（PDFBook.cpp:296-317）、能力组降级、doc/avail/page/bitmap/text 全路径配对释放均已核对无误；全仓库无并发 FPDF_* 调用路径。
2. **线程模型有一个真实缺陷**：`load()` 在 `std::async` 工作线程执行（MainWindow.cpp:352），而多媒体定时器线程 `Tick` 同时读 `g_book->get_title()/get_chapter_name_by_id()`（Tools.cpp:339/342/357），与 load 写 `impl->title/impl->toc` 构成数据竞争（UB，可崩溃）。
3. **最严重解码缺陷在 MMR(G4)**：`scanruns` 的 `xr` 写指针与 `pr` 读指针均无上界，构造 Smmr 块可堆溢出写（P0）。
4. **CBR solid 链存在功能性错误**：整条 solid 段共用目标条目的 `unpacked_size`，中间条目几乎必然解压失败 → solid CBR 除每段首页外全部空白。
5. 各渲染缓存均有字节上限（PDF 96MB/12 项 + 文本 64MB；DjVu 96MB/6 项；CBR 256MB），总量受控；CBR 淘汰策略可当场逐出刚解压的大页（边缘缺陷）。

---

## P0（崩溃 / 数据损坏）

### P0-1 MMR(G4) 解码 `xr` 写指针无上界 → 堆溢出写
- 【位置】`Book/DjVuCodec.cpp:1010`（`uint16_t* xr = lineruns_.data();`）、`1027-1035`（case H 两次 `*xr++`）、`1049`（V 模式）、`1120` 附近（`xr[0]=0; xr[1]=0;`）；缓冲尺寸 `lineruns_.assign(width_ + 4)`（`992-993`）。
- 【现象】`scanruns` 外层循环 `for (; a0 < width_;)`（约 1018 行）只有在 `a0` 前进时才收敛。H（水平）模式允许零长游程（kWCodes 首项 `{0x06a0,8,0}` 即游程 0），两次 `inc==0` 后 `a0` 不前进，每码写 2 个 `uint16`，`xr` 无任何越界检查 → 只要码流持续提供 H+零长游程即持续越界写。V 模式（`1042-1052`）同理，且 `b1 += *pr++` 的 `pr` 亦无检查（仅 `1020` 的 P 分支与 `1100` 的推进循环检查 `pr_end`），`pr` 可越过 `prevruns_` 末尾越界读。
- 【根因】`xr`/`pr` 依赖"每个游程 ≥1、每码 a0 至少前进 1"的流假设，但 G4 码表明确包含 0 长游程；参考实现同样依赖该假设（【上游一致】，libarchive 对此有 fuzzer 修复记录，本实现未吸收）。
- 【触发路径】任意 DjVu 页含 Smmr 块 → `DJVUBook.cpp:1254-1255` `djc::mmr_decode(p, n, ...)` → `render_page_png` → UI 线程 `get_binary("#page=N")`。
- 【修复建议】`scanruns` 每次写入前检查 `xr < lineruns_.data() + width_ + 2`（超限 throw "MMR: corrupt"）；V 分支读 `*pr` 前检查 `pr + 1 < pr_end`；H 模式累计 `inc == 0` 超过小阈值（如 4 次）即判损坏。
- 【证据等级】一手代码；触发序列为代码推演（推测，但条件明确、构造容易）。

### P0-2 统计定时器线程与 load 工作线程的数据竞争（含目录 vector 并发迭代）
- 【位置】`SimpleReader/MainWindow.cpp:352`（`g_parse_task = std::async(std::launch::async, ... loadingBook->load(...))`）；`SimpleReader/ViewWindow.cpp:173-175`（滚动/绘制事件反复 `timeSetEvent(..., Tick, ...)`）；`SimpleReader/Tools.cpp:317-357`（`Tick` 在定时器线程调用 `g_book->get_title()`:339、`get_author()`:342、`get_chapter_name_by_id(p.spine_id)`:357）；被读对象内部为无锁成员：`Book/PDFBook.cpp:932-936`（遍历 `impl->toc`）、`Book/DJVUBook.cpp:1519-1526`（遍历 `impl->package.toc`）、`Book/PDFBook.cpp:969-972`（`impl->title` 于 load 末尾赋值）。
- 【现象】用户打开新书（`g_book` 已换成新对象，UI 线程在 `MainWindow.cpp:326` 赋值）后、load 尚在工作线程进行时，`Tick` 可在多媒体定时器线程并发读新对象的 `title/toc/package.toc`。`walk_bookmarks`/`build_package` 正在 push_back/重分配 vector → 定时器线程迭代同一 vector → use-after-free；`std::string title` 并发读写 → 撕裂读。均为 UB。
- 【根因】Book 实现全部无锁；宿主仅用 `g_loadGeneration` 门限保护 WM_EPUB_PARSED/WM_LOAD_ERROR 消息（MainWindow.cpp:395/551），未覆盖定时器线程的元数据读取。
- 【修复建议】最小修法：`WM_EPUB_OPEN` 里先 `timeKillEvent` 停掉 `g_tickTimer`/`g_scrollTimer` 再启动 async；或给 Book 增加加载期原子标志，`Tick` 检测到"加载中"直接跳过读取。
- 【证据等级】一手代码；并发窗口存在是事实，是否实际崩溃取决于时序（推测成分：实际触发概率）。
- 【备注】pdfium 本体的 FPDF_* 调用链（load 在工作线程、get_binary/get_string 在 UI 线程）被 generation 门限与"任务运行中禁止再开新档"（MainWindow.cpp:311-317）隔离，**未发现并发 FPDF_ 调用路径**；`pdfium_api()` 用 `std::call_once`（PDFBook.cpp:338-342）线程安全。

## P1（功能错误）

### P1-1 CBR solid 链：中间条目使用目标条目的 unpacked_size → solid CBR 除段首页外全部解压失败
- 【位置】`Book/CBRBook.cpp:331-380`（`decode_entry`：`run_start` 回溯到段首，`params.unpacked_size = e.unp_size` 在 `339` 行对**整条链只设置一次**，循环内对 `k < idx` 的中间条目调 `unpack.unpack(sk, ..., sink)`）；`Book/RarUnpack.cpp:2223`（`m.r4.unp_size = m.params.unpacked_size`）与 `2326`（`if (out.size() != (size_t)m.params.unpacked_size) → false`）。
- 【现象】solid 段中第 2..N 个条目（除每段首页外的所有 solid 页）作为"中间条目"解压时，`out.size()` 必须与**目标页**的 unp_size 相等才算成功。图像大小互不相同（常态）→ 中间条目要么提前达到目标尺寸停错流位置（窗口状态错位），要么耗尽自身压缩数据报"数据截断"，要么在 2326 行因尺寸不符被拒 → `unpack_mid` 失败（CBRBook.cpp:370-373）→ 该页空白。
- 【根因】unrar 语义要求每个 solid 成员按**自己的** DestUnpSize 停止（unrAR 为每文件设 UnpDestSize 后复用同一解包器）；本实现把目标页尺寸泄漏给了全链。【一手代码 + 上游对照】
- 【修复建议】`RarUnpacker` 增加"按条目设置输出上限"接口（如 `set_entry_limit(unp_size)`，仅改 `r4.unp_size/r5.unp_size` 与最终校验基准，不动窗口/表状态）；CBRBook 循环内每个 k 先设置 `ek.unp_size` 再解压。
- 【附带】RAR5 archive_solid（主档头 0x0004）使每个条目都 solid（CBRBook.cpp:269），配合 331-333 的段首回溯 → solid 大档案每页 O(段长) 重解压（见 P2-6）。

### P1-2 RAR4 解析把文件头标志 0x0004 当作"整档终止"条件
- 【位置】`Book/CBRBook.cpp:170`：`if (flags & 0x0004) break;  // 加密块（表头加密）→ 停止`。
- 【现象】RAR4 的 0x0004 在**文件头(0x74)**里才是 LHD_PASSWORD（加密文件）；对**主档头(0x73)**它是 LOCK（WinRAR"锁定档案"，常见），对其它块类型含义也不同。主档头带 LOCK 位 → 第一个块就 break → 0 条目 → load 失败；档案中间出现一个加密文件 → 其后所有页面丢失（解析中途截断）。
- 【根因】块级通用循环里套用了文件头专属语义，且对加密条目应"跳过并记录"而非"终止解析"。
- 【修复建议】把 0x0004 检查移入 `type == 0x74` 分支（该分支已有 `e.encrypted = has_salt || (flags & 0x0004)`，CBRBook.cpp:221），命中时仅不收集该条目；主档头按 0x0008 读 SOLID、其余类型不检查 0x0004。
- 【证据等级】一手代码 + RAR 技术说明（RAR4 块标志位定义）。

### P1-3 RAR5 `extra_size > head_size` 时 `body_end` 无符号回绕 → 越界读
- 【位置】`Book/CBRBook.cpp:255`：`const uint64_t body_end = head_end - extra_size;`；其后 `257-265` 以 `body_end` 为 `read_vint` 的 size 上界。
- 【现象】`extra_size` 是不可信 vint（最大 2^63-1），`extra_size <= head_size` 的检查在 **269 行的 extra 区解析**里才有；255 行先做减法，恶意值 > head_size 时回绕成天文数字，`read_vint(data.data(), body_end, q, ...)`（57-70 行实现只对比传入 size）越过 `data.size()` 继续 `d[pos++]` → 堆越界读。
- 【根因】缺少"先校验 extra_size ≤ head_size 再做减法"的顺序错误。
- 【修复建议】读出 `extra_size` 后立即 `if (extra_size > head_size) break;`。
- 【证据等级】一手代码；触发条件明确（推测：需构造 flags&1 且超大 extra_size 的 RAR5 文件，构造容易）。

### P1-4 JB2 `Bits::init` 尺寸检查未含 border → 畸形 MATCHED_REFINE 触发 GB 级分配
- 【位置】`Book/DjVuCodec.h:47-51`：检查 `size_t(rows+2)*size_t(cols+2) > 64MB` 后，实际分配 `px.assign(size_t(h + 2*border) * size_t(w + 2*border), 0)`；`Book/DjVuCodec.cpp:414-420`：`code_bitmap_by_cross_coding` 计算 `need`（可由形状 bbox 与目标尺寸差放大到 ~49k）后 `cbm.ensure_border(need)`。
- 【现象】`ensure_border(minimum)` → `init(h, w, minimum)`：小尺寸位图（如 10×10）配 border≈49000 时检查式 (12×12) 轻松通过，实际分配 (10+98000)² ≈ **9.6GB** 零填内存。bad_alloc 会被 DJVUBook 的 try/catch 兜住（DJVUBook.cpp:1423-1429、`resolve_shared_dict` 1150-1162），不崩溃，但 Windows 下提交 9.6GB 可能先引发系统级内存耗尽/卡死（DoS）。
- 【根因】上限公式漏乘 border 项。
- 【修复建议】`init` 检查改为 `size_t(h + 2*aborder) * size_t(w + 2*aborder) > 64MB → throw`，并给 `ensure_border` 的 minimum 设独立上限（如 ≤4096，超出判流损坏）。
- 【证据等级】一手代码；分配量级为算术推演（推测：是否拖垮系统取决于机器内存）。

## P2（性能 / 资源）

### P2-1 PPMd 模型对损坏流不做防御（除零 / 无界扫描）
- 【位置】`Book/RarUnpack.cpp:235-238`（`get_threshold`：`range_ /= total; return (code_-low_)/range_`；范围解码器仅保证 `range_ ≥ 2^15`，uint16 的 `summ_freq` 可达 65535 → 商为 0 → 除零）；`Book/RarUnpack.cpp:547`、`562`（`for (s = stats_of(...); s->sym != state(found_state_)->sym; s++) {}` 无界扫描）。
- 【现象】CBR 页渲染**不校验 RAR 文件 CRC** → 恶意/损坏 PPMd 流直接进入模型。模型与 unrar/libarchive 行为一致，同样依赖流自洽（【上游一致】），损坏时可能除零崩溃或扫描越界读。
- 【修复建议】`get_threshold` 加 `if (total == 0 || range_/total == 0) throw`；stats 扫描加上界 `s < stats + num_stats`；最低成本方案：解压成功后校验 file_crc（RAR4 头内偏移 12、RAR5 file_flags&4），失败弃页。
- 【证据等级】一手代码定位 + 上游一致佐证；实际可崩性【推测】（fuzz 未做）。

### P2-2 CBR 页缓存可当场逐出刚解压的页；淘汰非 LRU
- 【位置】`Book/CBRBook.cpp:388-397`（`get_page`：插入后 `while (cache_bytes > CBR_PAGE_CACHE && !page_cache.empty())` 从 `begin()`（页号最小）淘汰，随后 `find(page)` 失败即返回空）。
- 【现象】单页允许至 `CBR_MAX_ENTRY=512MB`（CBRBook.cpp:46），缓存上限 256MB：一页 > 256MB 时解压成功、缓存即被淘汰、`get_page` 返回空 → 该页永久空白且每次翻页重复 GB 级解压。淘汰按 map 序而非访问序（注释自认）。
- 【修复建议】淘汰循环排除当前页；或改记录访问序。
- 【证据等级】一手代码。

### P2-3 DjVu 文本层总量无上限（对比 PDF 有 64MB 上限）
- 【位置】`Book/DJVUBook.cpp:784`（每 TXTz `bzz_decode` ≤64MB）、`814`（`page.text += cleaned` 无上限）；块数仅受 `DJVU_MAX_PAGES=20000` 约束；对照 `Book/PDFBook.cpp:79`（PDF_TEXT_CACHE_BYTES=64MB）。
- 【现象】构造多页多 TXTz 块的 DjVu，解压期间内存可远超文件 256MB 上限（坏情形 GB 级）；最终 bad_alloc 会被 load 的 try/catch（MainWindow.cpp:374-383）接住不崩溃，但提交内存峰值可先拖垮系统。
- 【修复建议】`Internal` 增加 `total_text_bytes` 计数，超阈值（如 128MB）停止接受后续 TXT 块。
- 【证据等级】一手代码 + 算术推演（推测：实际峰值）。

### P2-4 渲染内存峰值偏大（IW44 / compose_page）
- 【位置】`Book/DjVuIW44.cpp:352`（`Map::image` 的 `data16` = bw*bh*2 ≤ ~68MB/分量）；`695`（`render` 的 rgb = w*h*3 ≤ 102MB，Map 上限 w*h ≤ 34MP）；`compose_page`（757-896）mask + `colidx`（int，4B/px）+ out(4B/px)，上限 16M 像素 → 合计 ~145MB 峰值。
- 【现象】上限存在但偏松；实际调用方 `DJVUBook.cpp:1216-1226` 已把输出压到 ≤1600×1600 且 w*h ≤ 40MP，真实峰值小。若未来放开 `DJVU_PNG_MAX_DIM` 会立刻放大。
- 【修复建议】`colidx` 改窄整型或按 blit 顺序覆盖；`Map` 尺寸上限与页面 40MP 上限统一。
- 【证据等级】一手代码 + 算术。

### P2-5 PDF 页面 PNG 用 stored-deflate 内置编码器，体积约 4B/像素
- 【位置】`Book/PDFBook.cpp:250-303`（zlib stored 块，注释自认"仅损失文件体积（约 4B/像素）"）；对照 DjVu 侧已用 miniz `tdefl_write_image_to_png_file_in_memory`（DjVuIW44.cpp:919）。
- 【现象】1600×1600 页 ≈ 10MB PNG，缓存 96MB/12 项虽受控，但 I/O 带宽与缓存命中数被显著浪费。
- 【修复建议】PDFBook 改用同仓库已有的 miniz tdefl（无新依赖）。
- 【证据等级】一手代码。

### P2-6 RAR5 solid 档案每页重解压整段（archive_solid 传播到每个条目）
- 【位置】`Book/CBRBook.cpp:269`（`e.solid = archive_solid || (comp_info & 0x40)`）、`331-333`（`run_start` 回溯到段首）、`368-375`（中间条目全解全弃）。
- 【现象】RAR5 整档 solid 的 CBR：第 N 页解码 = 重解压前 N-1 个条目；页缓存被逐出后反复发生，最坏 O(N²) 解压量。
- 【修复建议】与 P1-1 一并解决：保留跨页解码会话，或缓存"solid 段解码游标"。
- 【证据等级】一手代码。

## P3（显示 / 体验 / 健壮性细节）

### P3-1 PDF 元数据二次调用失败时转换未初始化缓冲
- 【位置】`Book/PDFBook.cpp:515-521`：`got==0` 时用 `need` 字节未初始化内存转 UTF-8 → 随机标题（不崩溃）。修复：`got < 2` 返回空串。

### P3-2 TXT 区域坐标 int 累加可溢出（随后被校验拒绝）
- 【位置】`Book/DJVUBook.cpp:136`（`z.tstart += prev->tstart + prev->tlen;`）与 `144-146`（校验拒绝）。【推测】需畸形 TXTz；MSVC 实际回绕后变负被拒 → 仅解析中止，严格意义上 UB，建议改 uint64 累加。

### P3-3 文本层百分比基准与图像尺寸可不一致 → 覆盖层错位
- 【位置】`Book/DJVUBook.cpp:837-839`（`text_zone_w/h` 取区域根尺寸，注释自认"可能与 INFO 尺寸不同"）；`render_page_html` 的 `pct_x/pct_y` 用该基准，而 `<img>` 是 INFO 尺寸渲染的 PNG。修复：基准统一换算到 INFO 尺寸。

### P3-4 `compose_page::fetch_rgb2` 对空图层/零尺寸无自检
- 【位置】`Book/DjVuIW44.cpp:719-726`：`pw==0` 时 `fx = pw-1 = -1` → 越界读。当前唯一调用方 DJVUBook 在 `bg_w/h <= 0` 时清空缓冲（DJVUBook.cpp:1290-1292），靠约定保证；作为公共 API 缺防御。

### P3-5 BookFactory 魔数嗅探漏掉无 AT&T 前缀的 DjVu
- 【位置】`Book/BookFactory.cpp:60` 仅嗅探 `AT&TFORM`；`DJVUBook::parse_buffer` 同时接受裸 `FORM:DJVU`。裸 FORM 的 DjVu 带任意后缀时无法按内容识别。

### P3-6 `FPDF_InitLibraryWithConfig` 返回 void，旧版 DLL 静默失败不可检测
- 【位置】`Book/PDFBook.cpp:325-331`（`cfg.version = 2` 直接初始化）。必需导出缺失已覆盖（296-317），但"存在导出、版本过旧（仅支持 config v1）"无法检测。【推测：需旧版 pdfium.dll 实测】

### P3-7 CBZ 无页面缓存
- 【位置】`Book/CBZBook.cpp:200-218`：每次 `#img=N` 都重新解压；上限/异常处理正确（`out_len > CBZ_MAX_ENTRY` 拒绝、`mz_free` 配对），仅性能项。

---

## 核对过、未发现问题的重点项（按任务清单逐项）

1. **pdfium.dll 动态加载失败路径**：三级搜索（exe 目录→exe 同级 third_party\pdfium→CWD）+ GetLastError 记录（PDFBook.cpp:266-280）；必需导出组逐个检查并命名缺失项（296-317）；能力组（meta/version/toc/text/dataavail）缺失降级不失败（319-334）；`Avail_Create` 失败回退 `FPDF_LoadMemDocument`（731-745），avail 存活到 close_doc 统一销毁（587-597）。未发现未检查就调用的函数指针。
2. **FPDF 资源配对**：`render_bgra` 的 LoadPage→ClosePage 在 do/while 外统一执行（含全部 break 路径，639-655）；Bitmap 缓冲异常路径先 Bitmap_Destroy（630-646）；Text_LoadPage→Text_ClosePage（668-676）；close_doc 顺序 doc→avail→file_data 正确（587-597，符合"Avail_Destroy 必须在 CloseDocument 之后"的契约）。
3. **RAR LZSS 缓冲**：`BitReader` 全程边界检查（RarUnpack.cpp:33-90，peek 48 位窗口、skip 越尾置 bad）；HuffTable Kraft 校验拒超额表（117-150）；RAR4 `copy_string` 双条件（dist ≤ win_size 且 solid 起始期 dist ≤ wpos）+ 每字节对 unp_size 截停（395-409）；RAR5 `copy_string` 显式拒绝 dist==0/dist>win_size/len 超声明（2077-2089）；RAR5 距离 >0x7FFFFFFF 拒绝（2003）；RAR5 滤波器互叠/长度/越界全查（1917-1940、2255-2257）。RAR4/RAR5 全部符号表索引上界核对无误。
4. **RAR5 变长字段**：`read_vint` 限 10 字节、shift>63 拒绝（CBRBook.cpp:57-70）；head_end、name、extra 区全部对 `data.size()`/`head_end`/`body_end` 校验——除 P1-3 一处外无其它回绕点（`pos = head_end + data_size` 无溢出，循环条件立即钳制）。
5. **加密条目**：RAR4 salt(0x0400)/文件头 0x0004、RAR5 extra type=0x01 均标记 encrypted（CBRBook.cpp:221、282-287）→ decode_entry 直接拒绝（308-309）；RAR5 块校验和失败以"可能已加密"报错（RarUnpack.cpp:2049-2052）。缺陷仅在 P1-2 的"整档终止"。
6. **ZP 编解码器状态**：`ZPDecoder` 每流独立实例（BZZ/JB2/IW44 各自构造，DjVuZP.h:122-146）；状态表 251 项、上下文 0..250 内转移；`scount_ ≥ 16` 进入、单次消耗 ≤8，`buffer_ >> scount_` 无 ≥32 移位；EOF 延迟 25 字节后抛异常（DjVuZP.h:190-197）——截断流有界。
7. **IW44**：chunk serial 严格连续（635-641）；Map 尺寸上限 34MP（318-322）；`ctxBucket[10][8]`/`ctxStart[32]`/`coeffstate[256]` 索引上界核对无误（472-560）；桶号 ≤63 → `cdata`/`data` 的组/桶索引均在界内。
8. **JB2 其余**：`code_num` 树 cell 引用在 `new_cell()` 扩容后重新派生（DjVuCodec.cpp:152-178，作者已自证）；MTF/freq 第二循环 k≤3 才索引 freq[4]（236-247）；BWT 逆变换索引由构造时计数保证在界内（252-286）。
9. **缓存上限**：PDF 图像 96MB/12 项 + 文本 64MB 清空策略（PDFBook.cpp:82-84、880-890、680-690）；DjVu 图像 96MB/6 项且保底 1 项（DJVUBook.cpp:64-66、360-385）；CBR 256MB（CBRBook.cpp:47）；单页 PNG ≤1600²（PDF：40MP+1600 边长上限，PDFBook.cpp:617-631；DjVu：DJVU_PNG_MAX_DIM=1600）——PDF/DjVu 缓存"单页超上限"不可能（最大页 ~10MB PNG），CBR 例外见 P2-2。
10. **泄漏**：pdfium 库按注释进程级常驻不 FreeLibrary（设计决定，注释已写明）；miniz `mz_free`/stb `stbi_image_free` 配对正确（DjVuIW44.cpp:928、970）；IW44Decoder 析构释放全部 Map/Codec（662-669）；CBZ `mz_zip_reader_end` 在 clear（CBZBook.cpp:53-55）。未发现确定性泄漏。

## 待证项

1. **ZP 状态表 251 项逐项值**未与 djvucompat/unrar `ztable_` 逐项比对（仅结构核对）——建议用 DjVuLibre 官方样例集做位图回归（错误表只影响画质不越界）。
2. **RAR3 PPMd solid 续块的 `rc->init()` 语义**：本实现每次进入 PPMd 块都重置范围解码器（RarUnpack.cpp:1053-1062）；unrar `DecodeInit` 在"不重置"分支是否同样重初始化未逐句比对——影响个别 solid PPMd 档案正确性，不影响内存安全。
3. **旧版 pdfium（config v1-only）对 version=2 的实际行为**：需取 2016 年前的 pdfium.dll 实测（P3-6）。
4. **stb_image / miniz 内部**：按任务边界未审内部实现，仅审调用方式（`jpeg_decode_rgb` 的 `int(len)` 在 256MB 上限内安全）。
5. **MMR 触发 PoC**：P0-1 的触发序列是代码推演，建议构造最小 Smmr 块（width=8，全 H+零长游程）做 fuzz 验证。

## 建议的下一步（若继续投入）

1. 先修 P0-1（MMR xr/pr 上界，约 6 行）与 P1-1（solid 链 per-entry unp_size）——覆盖最高崩溃面与最大功能损失。
2. 用 libarchive fuzz 语料（rar/djvu）对 `mmr_decode`、`bzz_decode`、`jb2_decode_*`、`RarUnpacker` 做一轮离线 fuzz（导出静态库即可，无需接 UI）。
3. 宿主层把 `Tick` 与 load 互斥（P0-2），一次改动消除整类 UB。
4. CBR 解压成功后补 file_crc 校验（同时缓解 P2-1 的全部下游崩溃路径）。
