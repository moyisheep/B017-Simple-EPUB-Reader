# B：文本类格式解析审查报告（EPUB/HTML/Markdown/TXT/VirtualDoc）

审查日期：2026-11-18
范围：Book/EPUBBook.cpp/.h、Book/HtmlBook.cpp、Book/MarkdownBook.cpp、Book/TXTBook.cpp/.h、SimpleReader/VirtualDoc.cpp/.h、Book/TextUtil.h、Book/BookFactory.cpp、Book/Book.h（静态审查，未运行、未修改代码；SimpleContainer/MainWindow/ViewWindow/Tools 仅作为调用点取证）。
说明：任务指定路径 .zwork/audit/B-text.md 为系统运行时保留目录不可写，报告改存本文件（audit/B-text.md）。
方法：全量读上述文件 + rg 定位调用点 + MSVC 工程配置核对。证据等级：一级=仓库代码直读；二级=工程配置/官方文档行为；标注"推测"的为推断。

---

## 结论摘要

1. **最高风险是两处真实的跨线程数据竞争**（确定性结论）：VirtualDoc::m_blocks 被 worker 线程写入、UI 线程和 timeSetEvent 定时器线程无锁读取（P0-B01）；EPUBBook 的 LRU 缓存/当前路径状态无锁，存在 UI 线程菜单入口与 worker 并发调用的真实窗口（P0-B02）。
2. **EPUB 解析主干健壮性尚可**：container/OPF/NCX 缺失均有 fail-fast，zip 有 128MB 条目/96MB 缓存上限，LRU 命中零拷贝属实；但非 ASCII 内部路径经 `std::filesystem::path` 的 ANSI 代码页转码会损毁（P1-B03），spine 指向缺失 manifest 项会静默产生空章节（P3-B13）。
3. **编码处理**：TXT/HTML/Markdown 走 `detect_and_convert`（BOM→UTF-8 严格校验→ACP 回退），TXT 分块按整行切无多字节截断问题；但"单字节污染整册降级 ACP"和"UTF-16 仅 BOM 即整本加载失败"是真实缺陷（P2-B12），EPUB 章节完全不做编码探测（P2-B08）。
4. **TXT 虚拟化**：128KB 分块本身按行切，无块边界截断字符问题；真实缺陷是 4096 块上限静默丢内容（P1-B07）与 BookFactory 的 MOBI 魔数死代码（P1-B05）。
5. **资源泄漏**：字体/SVG 临时文件目录永不清理（P2-B10）；析构 detach 与 clear() 无超时等待互相矛盾（P2-B11）。

---

## 发现列表

### P0 —— 崩溃 / 数据损坏

#### B-01 VirtualDoc::m_blocks 多线程无锁并发读写【确定】
- **位置**：SimpleReader/VirtualDoc.cpp:464-466（worker 写）、:481-498（get_scroll_position 读）、:78-110（jump_to_page/current_page 读）、:949-957（exists 读）；ViewWindow.cpp:143、332（UI 线程 update_doc → get_scroll_position）；Tools.cpp:317、353（timeSetEvent 回调 Tick 在**定时器线程**调 `g_vd->get_scroll_position()`）。
- **现象**：`std::vector<HtmlBlock> m_blocks` 同时被 worker 线程 `m_blocks.push_back(std::move(block))`（464）写入，被 UI 线程（滚动/绘制时 update_doc）和多媒体定时器线程（每 record_update_interval_ms 一次的 Tick）遍历读取，全程无锁。push_back 触发扩容重分配时其他线程正在遍历 → 野指针/UB，典型表现为滚动或阅读几分钟后崩溃。
- **根因**：snapshot_docs()（960-966）只为 m_doc_cache 加了锁，注释也写明"避免与 worker 的 push 竞争"，但 m_blocks 本身的所有读路径（get_scroll_position/jump_to_page/current_page/exists/get_height_by_id）都没有同等保护。
- **关键证据**：
  - `m_blocks.push_back(std::move(block));`（VirtualDoc.cpp:464，worker 线程）
  - `ScrollPosition p = g_vd->get_scroll_position();`（Tools.cpp:353，Tick 定时器线程；`void CALLBACK Tick(...)` 定义于 317，经 ViewWindow.cpp:243 `timeSetEvent` 触发）
  - `pos.offset = g_offsetY.load(...); for (const auto& hb : m_blocks)`（VirtualDoc.cpp:487-497，无锁遍历）
- **修复建议**：m_blocks 的读写统一走 m_taskMtx 或独立 mutex 的快照模式（与 snapshot_docs 一致）；至少 Tick 线程与 UI 线程的读取路径全部加锁。
- **同族问题**：`m_height`（普通 float）在 worker `m_height += h;`（921）与 UI 线程 `offsetY > m_height - client_h*3`（update_doc，513 起）之间同样无同步。

#### B-02 EPUBBook LRU 缓存与可变状态跨线程竞争【竞争入口确定存在；其余调用点时序安全（推测依赖调用顺序）】
- **位置**：Book/EPUBBook.cpp:454-506（read_zip 无锁修改 m_cache/m_lru/m_cache_bytes）、:508-517（get_string 无锁写 m_current_html_path）；SimpleReader/MainWindow.cpp:780-782（UI 线程 IDM_TOGGLE_EPUB_FONTS）；SimpleReader/SimpleContainer.cpp:741、919（get_binary → read_zip）。
- **现象**：worker 线程渲染章节时 load_by_id → get_string → read_zip 修改缓存，同时 `import_css`（worker，litehtml 建档期）→ get_binary 也改缓存——这两处同线程尚安全；**真实竞争入口**是用户在 worker 忙时点菜单"切换 EPUB 字体"：UI 线程 `build_font_index` → `m_book->get_binary(css_dir, url)`（SimpleContainer.cpp:741）与 worker 的 read_zip 并发修改同一 unordered_map/std::list → 迭代器失效/堆损坏。
- **根因**：read_zip 的缓存结构完全无锁（`m_lru.splice`、`m_cache.emplace` 均在裸状态下执行，EPUBBook.cpp:464/492-501）；打开书路径（MainWindow.cpp:407-412）因先 `g_vd->clear()` 等 worker 空闲而侥幸安全，菜单切换路径没有这个前置等待。
- **关键证据**：
  - `m_lru.splice(m_lru.begin(), m_lru, it->second.lru);`（EPUBBook.cpp:464，无锁）
  - `if (g_cMain && g_cMain->m_fontBin.empty()) { g_cMain->build_font_index(make_temp_dir()); }`（MainWindow.cpp:782，无 workerBusy 前置检查）
- **修复建议**：read_zip/m_current_html_path 加 mutex；或在所有 UI 线程进入点先等待 worker 空闲（与打开书路径一致）。

### P1 —— 功能错误

#### B-03 EPUB 非 ASCII 内部路径经 fs::path 按 ANSI 代码页转码损毁【高置信（MSVC 文档化行为，未运行验证）】
- **位置**：Book/EPUBBook.cpp:634-637（resolve_path）、:508-511（get_string 再次归一化）、:469-474（locate_file 用转码后的名字）。
- **现象**：zip 内文件名含中文/全角字符的 EPUB，章节与图片资源定位失败（read_zip 返回空 → get_string 返回空 → 空白章/图挂）。中文 EPUB（"第01章.xhtml"、"封面.png" 类命名）在中文 Windows（ACP=936）上普遍受影响。
- **根因**：`fs::path` 由 `std::string` 构造时按"native narrow encoding"= 系统 ANSI 代码页解码（MSVC STL 行为；`/utf-8` 只改编译期字符集不改它；工程 SimpleReader.vcxproj:170-171 的 AdditionalManifestDependencies 为空，无 activeCodePage=UTF-8 清单）。UTF-8 中文每字 3 字节，与 GBK 2 字节对错位，转换产生替换符，`generic_string()` 回转后的字节串 ≠ zip 中央目录里的原始 UTF-8 名 → `mz_zip_reader_locate_file` 找不到。纯 ASCII 路径不受影响。
- **关键证据**：
  - `fs::path p = fs::path(base_url) / url_decode(href); return p.lexically_normal().generic_string();`（EPUBBook.cpp:636-637）
  - `std::string norm = fs::path(path).lexically_normal().generic_string();`（EPUBBook.cpp:511）
- **修复建议**：路径拼接与归一化全程用原始字节串（手写 '..' 归一化），或改用 CP_UTF8 显式转换的宽字符路径；不要让 fs::path 参与字节重编码。

#### B-04 HtmlBook::get_binary 路径遍历 + 无百分号解码【确定】
- **位置**：Book/HtmlBook.cpp:245-263（get_binary），:253 关键行。MarkdownBook 复用同一实现（MarkdownBook 包 HTML 后调 load_from_html，图像/CSS 走 HtmlBook::get_binary）。
- **现象**：`full = impl->current_dir + url` 后直接 ifstream 打开：① 无任何 `../` 过滤与归一化 → 恶意 HTML/MD 中 `<img src="../../../../Users/.../任意文件">` 可把磁盘上 ≤64MB 的任意文件读进渲染管线（EPUB 走 zip 内定位无此问题，两相对照）；② url 不做 URL 解码 → `my%20image.png`、中文百分号编码资源名永远加载失败。
- **关键证据**：
  - `std::string full = impl->current_dir + url; std::ifstream f(full, std::ios::binary | std::ios::ate);`（HtmlBook.cpp:253-254）
  - 仅拒绝 `://`、首字符 `/`、`\`、盘符（248-251），无 `..` 处理。
- **修复建议**：拼接后 `lexically_normal` 并校验前缀仍在 current_dir 内；进入前对 url 做百分号解码。

#### B-05 BookFactory MOBI 魔数嗅探永不命中（死代码）【确定】
- **位置**：Book/BookFactory.cpp:55（`read_head(path, 64)`）vs :67（`head.size() >= 68 && memcmp(head.data()+60, "BOOKMOBI", 8)`）。
- **现象**：读入上限 64 字节，而 MOBI 判定要求 ≥68 字节 → 条件恒假 → PalmDB 容器魔数识别完全失效；非 .mobi/.azw/.azw3/.prc 扩展名的 MOBI（.pdb、扩展名错误）识别不出（create 返回 nullptr 或走 '<' 兜底失败）。
- **修复建议**：`read_head(path, 128)`。

#### B-06 非标准 zip 布局的 .epub 被误判为 CBZ【高置信（逻辑直读）】
- **位置**：Book/BookFactory.cpp:45-53（is_epub_zip）、:61-66（PK 分支）。
- **现象**：PK 头命中后，is_epub_zip 硬编码 mimetype 条目必须落在偏移 30/38（要求 local header extra field 为空且首条目即 mimetype）。打包器给 mimetype 写了 extra field、使用 zip64、或首条目非 mimetype 的 EPUB → 一律 `return CBZBook`。`ext == ".epub"` 的扩展名检查（71 行）排在 PK 分支之后，对 PK 文件不可达。
- **关键证据**：`if (is_epub_zip(head)) return std::make_shared<EPUBBook>(); return std::make_shared<CBZBook>();`（64-65）
- **修复建议**：PK 分支内先看扩展名是否 .epub，再用魔数决定 CBZ 兜底。

#### B-07 TXT 超 4096 块静默丢内容【确定（触发依赖文件形态）】
- **位置**：Book/TXTBook.cpp:13（TXT_MAX_CHUNKS=4096）、:67。
- **现象**：章节标题密集（网文每章一行标题）或行数极多时，块数达到 4096 后 `break` 直接跳出循环，之后的所有行**静默丢弃**——书从中间被截断，无任何提示。64MB 文件内完全可能触发（平均每块 <16KB 即可）。
- **关键证据**：`if (chunks.size() + 1 >= TXT_MAX_CHUNKS && !cur.empty()) break; // 保护`（67）
- **修复建议**：达上限后停止新开块但继续向当前块追加（放弃按章切分），或提高上限并对超出部分提示。

### P2 —— 性能 / 资源

#### B-08 EPUB 章节无编码探测，非 UTF-8 章节整章乱码【高置信】
- **位置**：SimpleReader/VirtualDoc.cpp:443-470（load_by_id 直接使用 get_string 原始字节 → PreprocessHTML → createFromString 明确标注 utf_8）；对比 Book/HtmlBook.cpp:107、Book/TXTBook.cpp:134 均先过 `bookutil::detect_and_convert`。
- **现象**：EPUB 规范允许 UTF-16 资源；盗版/老 EPUB 常见 GBK/Big5 XHTML。这些章节不做转换直接按 UTF-8 建档 → 整章乱码（UTF-16 则变成 NUL 分隔乱码）。
- **修复建议**：load_by_id 中对 get_string 结果先 detect_and_convert。

#### B-09 章级渲染不分块：get_body_blocks 的 max_chunk_bytes 失效【确定】
- **位置**：SimpleReader/VirtualDoc.cpp:296-320（现行实现：整个 body 一个 BodyBlock）、:322-437（按块级元素序列化分块的旧实现整段被注释停用）。
- **现象**：EPUB 单章上限 128MB（read_zip 的 MAX_ENTRY_SIZE，EPUBBook.cpp:455），而现行路径把整章一次性 gumbo 解析 + litehtml 渲染 → 大章内存峰值与长时间无响应；`max_chunk_bytes` 形参（304）完全未使用。
- **修复建议**：恢复分块实现或对超过阈值的章节做截断/提示。

#### B-10 临时字体/SVG 文件永不清理（磁盘泄漏）【确定】
- **位置**：SimpleReader/SimpleContainer.cpp:744-762（字体按 blake3 哈希名写入 `%TEMP%\<g_cfg.temp_dir>\`）、Tools.cpp:232-239（make_temp_dir 是**固定**目录名，非每次唯一）、Tools.cpp:947-949（SVG 渲染 PNG 写同一目录）、SimpleContainer.h:323（m_tempFontFiles 声明但全工程无一处使用）、Book/EPUBBook.cpp:297-306（析构里的 RemoveFontResourceExW/DeleteFileW 清理整段被注释）。
- **现象**：临时目录跨会话只增不减，程序内无任何删除路径；EPUB 嵌入字体多的书每次首开都写盘。
- **修复建议**：退出/换书时按记录清理（注释掉的骨架稍加恢复即可），或启动时清空自己的固定临时目录。

#### B-11 ~VirtualDoc 的 detach 兜底被 clear() 的无超时等待抵消【确定】
- **位置**：SimpleReader/VirtualDoc.cpp:112-131（析构：3 秒等不到 worker 空闲则 detach，注释称"进程退出即回收"）、:1016-1035（clear() 内 `m_cvFinish.wait(lock, ...)` **无超时**，析构最后调用 clear()）。
- **现象**：detach 后析构继续 clear() → 仍在渲染大章的 worker 未结束前，析构一直阻塞（直到渲染完成），"关窗卡死"场景并未真正消除，只是上限从"永远"变成"一章渲染时间"。
- **修复建议**：析构路径置 stopping 后跳过 clear() 的等待（或给 clear() 增加超时参数）。

#### B-12 detect_and_convert：单字节污染 → 整册降级 ACP；UTF-16 仅 BOM → 整本加载失败【高置信】
- **位置**：Book/TextUtil.h:43-76（detect_and_convert）、:26-41（convert_utf16）。
- **现象**：① UTF-8 严格校验（MB_ERR_INVALID_CHARS，54 行）失败即整文件按 CP_ACP 重转（66-73）——文件只有一处坏字节（下载截断、文件尾截断多字节）时，中文系统下全文乱码，正确做法是逐字节替换 U+FFFD；② UTF-16 文件只有 BOM（载荷 < 2 字节）时 `convert_utf16` 返回 false（28 行）→ detect_and_convert 返回 false → HtmlBook/TXTBook/MarkdownBook 的 load 直接失败，用户看到"打不开"。
- **修复建议**：失败段落用替换符策略转换；UTF-16 空载荷按空书成功处理。

### P3 —— 显示与体验

#### B-13 spine 指向缺失的 manifest 项 → 静默空章节
- 位置：Book/EPUBBook.cpp:705-718（`ref.href = id2href[ref.idref]` 缺失时 operator[] 插入空串）、:577（load 只检查 spine.empty()）。畸形 OPF 的 idref 拼错时，书能打开但对应章空白、翻页跳空。建议过滤空 href 或报错。

#### B-14 TXT 目录标签按字节截断产生乱码
- 位置：Book/TXTBook.cpp:73 `label = line.substr(0, 48)` 可切在 UTF-8 多字节中间 → 目录面板乱码。建议按字符边界截断。

#### B-15 大 HTML 分块：c2+ 章节名空白；切割点可命中文本/脚本；无 body 不分块
- 位置：Book/HtmlBook.cpp:286-290（get_chapter_name_by_id 只认 spine_id==0）、:192-195（`tags[]` 子串搜索 `<p ` 等可命中正文/脚本字符串，切点不保证在标签边界）、:189-193（>512KB 且找不到 `<body>` 时退化整册渲染）。

#### B-16 WM_EPUB_ANCHOR 无文档时泄漏 _wcsdup 字符串
- 位置：SimpleReader/ViewWindow.cpp:249-250（`if (!g_cMain->has_doc()) return 0;` 在读取/free `wp` 之前 return；`_wcsdup` 在 VirtualDoc.cpp:62）。有文档路径已正确 `free(sel)`（约 258 行）。

#### B-17 has_script/has_font/has_css 大小写敏感；parse_toc 按 id 子串猜目录
- 位置：Book/EPUBBook.cpp:401-425（`.ends_with(".js")` 等，".TTF"/".JS" 漏判）、:735-737（`it.id.find("ncx")` 会把 id 含 "ncx" 子串的非目录项误当 TOC，如 id="ncx-cover"）。

#### B-18 extract_text 对属性含 '>' 的标签剥壳错位
- 位置：Book/EPUBBook.cpp:276-290。`xml.find('>')` 取第一个 '>'，属性值内含 '>' 时剥壳范围错位 → 目录标签带脏字符；`start == std::string::npos` 检查无效（npos+1==0）但实际不可达（printer 输出必含 '>'）。低危。

#### B-19 clear() 不复位 m_total_words
- 位置：Book/EPUBBook.cpp:308-322（clear 未清 m_total_words）。加载失败后 get_total_words（395）返回上一本书的字数 → 统计错数。

---

## 正面验证（审过无问题，避免重复怀疑）

1. **LRU 命中零拷贝属实**：命中路径 `m_lru.splice` + 返回缓存内 shared_ptr（EPUBBook.cpp:462-467），无数据拷贝；淘汰计数（m_cache_bytes）与 list/map 同步维护，当前不变量下 `m_cache.find(m_lru.back())` 不会为 end()（建议加防御检查，非缺陷）。
2. **TXT 128KB 分块无多字节截断**：build_chunks 先按整行切（TXTBook.cpp:47-59），再按 128KB/章节行组块（69-80），块边界永远是行边界，比 HTML 分块更安全。
3. **url_decode 边界正确**：`i + 2 < in.size()` 保证读到两个 hex 字符（EPUBBook.cpp:604-631）；'+' 保留是注释声明的有意行为。
4. **zip 防御上限在位**：单条目 128MB / 缓存总量 96MB（EPUBBook.cpp:455-457），先查声明解压尺寸再解压（474-477）。
5. **count_words 尾部越界防护在位**：`if (i + char_len > text.size()) break;`（EPUBBook.cpp:113 附近）。
6. **is_chapter_line 的 UTF-8 关键字匹配安全**：`E7 AB A0` 等首字节不可能出现在多字节序列内部（UTF-8 自同步），TXTBook.cpp:16-37。
7. **容器的锚点消息字符串释放正确**：WM_EPUB_ANCHOR 正常路径 `free(sel)`（ViewWindow.cpp 约 258）；仅 B-16 所述提前返回分支泄漏。

## 待证项

1. **B-03 运行级验证**：在 ACP=936 的机器上用中文文件名 EPUB 实测 locate_file 失败率（机制依 MSVC 文档，未运行）。
2. **tinyxml2/gumbo 超深嵌套行为**：畸形 EPUB 深层嵌套 XML 是否栈溢出——第三方库内部按指示未审，建议用 10 万层嵌套样本实测（调用点：parse_ocf/parse_opf/parse_toc 与 get_head）。
3. **SimpleContainer 图像缓存/字体集合的线程安全**：不在本次范围文件内，但与 B-01/B-02 同处一个并发环境，建议单独立项。

## 建议下一步

1. 先修 B-01/B-02（两处数据竞争是唯一可能直接崩溃的一级问题），工作量小、收益最大。
2. B-03/B-05/B-06 是"识别/定位类"功能错误，修复都是几行改动。
3. B-10/B-11/B-12 打包成一次"健壮性小修"。
4. 如需继续深挖，按待证项顺序执行。
