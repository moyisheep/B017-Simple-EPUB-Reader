#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""滚动帧分段报告（SR_PAINT_STATS 两份输出一起看）。纯标准库。

用法：
  python src/Tests/paint_stats_report.py <settings_dir>
  （目录里应有 sr_top_paint_stats.txt 与 sr_paint_stats.txt）

  sr_top_paint_stats.txt  ← 平台层 paint_toplevel：setup/bg/tree/walk/conv/up/total
  sr_paint_stats.txt      ← App 层 on_paint：scene/draw/copy/strip/present/mirror/
                            dlock/dconv/dup/top

分组：kind（1=开机首帧、2=跳转帧）单独剔除；其余按帧间隔 gap 分
「滚动中（<=40ms）」与「空闲帧（>40ms）」，只以滚动中为准。

**字段缺失（旧二进制）直接报错并列出缺哪些**，绝不静默按 0 计——新老格式混读
会得出错误结论，这条是硬规矩（见 CREAM 度量规则：同一度量只能有一个来源）。

判据提醒：本机 Intel HD 630 @60Hz，实际呈现帧率上限 60fps；8.33ms 是渲染预算
的努力目标，16.7ms 是验收线。两把尺子不能混用。
"""

import os
import statistics
import sys

TOP_REQUIRED = ('kind', 'direct', 'gap', 'setup', 'bg', 'tree', 'conv', 'up',
                'walk', 'total')
# 2026-12-20 新增的规模口径（walk 的节点数与其每节点开销）。旧二进制没有这两列，
# 所以不放进 REQUIRED（避免历史样本无法分析），由下面的 TOP_OPTIONAL 提示。
TOP_OPTIONAL = ('nodes', 'wpn', 'fill')
APP_REQUIRED = ('f', '@', 'total', 'scene', 'bg', 'draw', 'read', 'present',
                'copy', 'strip', 'mirror', 'dlock', 'dconv', 'dup', 'top')

# App 行里 copy/strip 来自分段计数器，单位是 us；其余是 ms。
APP_US_FIELDS = ('copy', 'strip')


def die(msg):
    sys.stderr.write('ERROR: ' + msg + chr(10))
    raise SystemExit(2)


def pct(values, p):
    if not values:
        return 0.0
    ordered = sorted(values)
    i = min(len(ordered) - 1, max(0, int(round(p / 100.0 * (len(ordered) - 1)))))
    return ordered[i]


def parse(path, prefix):
    if not os.path.exists(path):
        die('找不到文件：' + path)
    rows = []
    for line in open(path, encoding='utf-8', errors='replace'):
        if not line.startswith(prefix):
            continue
        kv = {}
        for token in line.split():
            if '=' in token:
                key, value = token.split('=', 1)
                kv[key] = value
        if prefix == 'f=' and '@' in line:
            kv['@'] = line.rsplit('@', 1)[1].strip()
        rows.append(kv)
    if not rows:
        die('文件里没有 "%s" 行：%s' % (prefix, path))
    have = set(rows[0])
    missing = [k for k in (TOP_REQUIRED if prefix == 'T ' else APP_REQUIRED) if k not in have]
    if missing:
        die('%s 缺少字段 %s —— 二进制不含最新打点（现有 %s）。'
            '请用新 app_wx 重跑基准，不要拿旧数据顶替。' % (path, missing, sorted(have)))
    return rows


def share_table(rows, title, fields):
    if not rows:
        print('%s (无帧)' % title)
        return
    total = [float(r['total']) for r in rows]
    print('%s n=%d  total p50=%.2fms p95=%.2fms max=%.2fms' %
          (title, len(rows), pct(total, 50) / 1000.0, pct(total, 95) / 1000.0,
           max(total) / 1000.0))
    over_833 = sum(1 for v in total if v > 8330.0)
    over_167 = sum(1 for v in total if v > 16700.0)
    print('  超阈: >8.33ms %d (%.1f%%)   >16.7ms %d (%.1f%%)' %
          (over_833, 100.0 * over_833 / len(total), over_167, 100.0 * over_167 / len(total)))
    for name in fields:
        values = [float(r[name]) for r in rows]
        base = max(1.0, pct(total, 50))
        print('    %-8s p50=%8.0fus p95=%8.0fus  share(p50)=%5.1f%%' %
              (name, pct(values, 50), pct(values, 95), 100.0 * pct(values, 50) / base))


def report_top(path):
    rows = parse(path, 'T ')
    first = [r for r in rows if r['kind'] == '1']
    jumps = [r for r in rows if r['kind'] == '2']
    normal = [r for r in rows if r['kind'] == '0']
    scrolling = [r for r in normal if float(r['gap']) <= 40.0]
    idle = [r for r in normal if float(r['gap']) > 40.0]
    print('== paint_toplevel（平台层）==  帧数 %d（首帧 %d / 跳转 %d / 普通 %d）' %
          (len(rows), len(first), len(jumps), len(normal)))
    share_table(scrolling, '滚动中', ('setup', 'bg', 'fill', 'tree', 'walk', 'conv', 'up'))
    share_table(idle, '空闲帧', ('setup', 'bg', 'fill', 'tree', 'walk', 'conv', 'up'))
    direct = sum(1 for r in rows if r['direct'] == '1')
    print('  direct=1（直写落屏的连续滚动帧）%d/%d' % (direct, len(rows)))


def report_app(path):
    rows = parse(path, 'f=')
    rows = rows[1:]                                    # 丢掉开书首帧
    print('== on_paint（App 层）==  帧数 %d' % len(rows))
    top = [float(r['top']) for r in rows]
    over_833 = sum(1 for v in top if v > 8.33)
    over_167 = sum(1 for v in top if v > 16.7)
    print('  top p50=%.2fms p95=%.2fms   >8.33ms %d (%.1f%%)   >16.7ms %d (%.1f%%)' %
          (pct(top, 50), pct(top, 95), over_833, 100.0 * over_833 / len(top),
           over_167, 100.0 * over_167 / len(top)))
    for name in ('scene', 'bg', 'draw', 'read', 'present', 'copy', 'strip',
                 'mirror', 'dlock', 'dconv', 'dup'):
        values = [float(r[name]) for r in rows]
        unit = 'us' if name in APP_US_FIELDS else 'ms'
        scale = 1.0 if name in APP_US_FIELDS else 1000.0     # 统一按 us 打印
        print('    %-8s(%s) p50=%8.0fus p95=%8.0fus mean=%8.0fus' %
              (name, unit, pct(values, 50) * scale, pct(values, 95) * scale,
               statistics.mean(values) * scale))


def main(argv):
    if len(argv) < 2:
        die('用法：python paint_stats_report.py <settings_dir>')
    directory = argv[1]
    report_top(os.path.join(directory, 'sr_top_paint_stats.txt'))
    print()
    report_app(os.path.join(directory, 'sr_paint_stats.txt'))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
