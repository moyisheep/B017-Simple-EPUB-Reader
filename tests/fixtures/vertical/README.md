# 竖排排版夹具（孫子兵法，公版）

用来把「竖排排版对不对」变成**可判定的几何断言**，而不是看截图顺眼。

- 正文：《孫子兵法》原文（公版），六章各压一个排版维度
- 排版：固定 CSS —— SimSun 16px / `line-height: 24px` / `writing-mode: vertical-rl` / `text-orientation: mixed` / `rt{font-size:50%}`
- 期望值：`expect.json`，**每条都带 `source_kind`**
  - `spec`：JLReq / JIS X 4051 等标准条文
  - `browser`：Chromium（Edge）实测语义，**若与 spec 冲突以 spec 为准**
  - `reference`：真书实测（参考竖排书）
- 判定：`compare.py` —— 六章各自独立判红；**零字符 = RED**（空断言不算绿）；`box:null` 按章统计并打印

## 章矩阵

| 章 | 维度 | 断言要点 |
|---|---|---|
| ch01 | 纯竖排 + 直排标点 | 列内字进=1em、列距=line-height、`。`/`，`墨迹在字框右上 |
| ch02 | 竖排里的西文与数字 | 数字与拉丁字母按 90° 旋转（墨迹长宽比 >1） |
| ch03 | 注音 ruby + 行内夹注 | `rt` 字身=50%、位于亲文字右侧；`warichu` **无 oracle**，按规范人工判 |
| ch04 | 诗词 | 每个 `<br/>` 换行在竖排中 = 独立一列 |
| ch05 | 表格 | 横排的行方向变成竖排的列方向（6 行 → 6 列） |
| ch06 | 长段落 | 分列数 ≥2、任何字底边不越过列高 |

## 用法

```bash
python tests/fixtures/vertical/pack_epub.py     # 生成 sunzi-vertical.epub
python tests/fixtures/vertical/run_oracle.py    # Edge 无头取几何 -> .build/vertical-oracle/oracle.json
python tests/fixtures/vertical/compare.py       # 按 expect.json 判定，六章独立
```

`run_oracle.py` 里写死：Edge 路径与版本、字体文件、stage 尺寸、视口、`--force-device-scale-factor`、虚拟时间预算。
换机器或换 Edge 版本时必须重记这些值，否则几何不可比（`compare.py` 会打印版本不一致告警）。

## 已知缺口（无 oracle，必须标着）

- `warichu`（双行夹注）：Edge 159 不支持 → 只能按 JLReq 4.3.3 人工判
- `text-combine-upright`（縦中横）：Chromium 部分支持 → 涉及处按规范判，不得拿浏览器缺失当通过
