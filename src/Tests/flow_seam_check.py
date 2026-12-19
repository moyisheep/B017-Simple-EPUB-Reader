#!/usr/bin/env python3
"""连续滚动边界像素连续性检查（S2 验收工具，纯标准库）。

用途：比较连续流滚动前后两帧（app 的 sr_test_flow_plan 钩子导出的 PNG），
验证「重叠区逐行一致（内容位移 == G 变化量）」并报告整行纯色空白带的最长长度。

用法：
  python src/Tests/flow_seam_check.py A.png B.png --shift 50
  （shift = (g_B - g_A) * zoom * dsf 设备行；向下滚动为正）

输出（stdout，一行一个 key=value）：
  width/height/shift/compared_rows/mismatch_rows/max_row_diff
  longest_uniform_run/uniform_run_start
  verdict=OK|FAIL
判据：mismatch_rows == 0（严格：重叠区逐行逐字节一致）。
longest_uniform_run 只作诊断：标题页/章末留白是合法整行纯色，>60% 视口高才可疑。
退出码：0 = OK，1 = FAIL，2 = 输入/格式错误。
"""

import struct
import sys
import zlib


def read_png(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG: " + path)
    pos = 8
    width = height = bit_depth = color_type = interlace = None
    idat = bytearray()
    while pos + 8 <= len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        kind = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
        elif kind == b"IDAT":
            idat += chunk
        elif kind == b"IEND":
            break
    if bit_depth != 8 or interlace != 0 or color_type not in (2, 6):
        raise ValueError("unsupported PNG (need 8-bit non-interlaced RGB/RGBA)")
    channels = 3 if color_type == 2 else 4
    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    rows = []
    previous = bytearray(stride)
    offset = 0
    for _ in range(height):
        filter_type = raw[offset]
        offset += 1
        line = bytearray(raw[offset:offset + stride])
        offset += stride
        if filter_type == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif filter_type == 2:
            for i in range(stride):
                line[i] = (line[i] + previous[i]) & 0xFF
        elif filter_type == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + previous[i]) >> 1)) & 0xFF
        elif filter_type == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = previous[i]
                c = previous[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 0xFF
        elif filter_type != 0:
            raise ValueError("bad PNG filter type %d" % filter_type)
        rows.append(bytes(line))
        previous = line
    return width, height, channels, rows


def longest_uniform_run(rows):
    """最长「整行同色」连续段（空白带近似：行内所有像素完全相同）。"""
    best = 0
    best_start = 0
    run = 0
    start = 0
    for y, row in enumerate(rows):
        first = row[:3]
        uniform = all(row[i:i + 3] == first for i in range(0, len(row), 3))
        if uniform:
            if run == 0:
                start = y
            run += 1
            if run > best:
                best = run
                best_start = start
        else:
            run = 0
    return best, best_start


def main(argv):
    if len(argv) < 4:
        print("usage: flow_seam_check.py A.png B.png --shift N")
        return 2
    path_a, path_b = argv[1], argv[2]
    shift = 0
    if "--shift" in argv:
        shift = int(argv[argv.index("--shift") + 1])
    width_a, height_a, channels_a, rows_a = read_png(path_a)
    width_b, height_b, channels_b, rows_b = read_png(path_b)
    if (width_a, height_a, channels_a) != (width_b, height_b, channels_b):
        print("size_mismatch=1")
        return 2

    # 重叠区：shift>0 表示 B 相对 A 向下滚动了 shift 行，
    # 因此 B 的第 y 行内容等于 A 的第 y+shift 行（新内容出现在底部）。
    compared = 0
    mismatch = 0
    max_diff = 0
    step = channels_a
    for y in range(height_b):
        source = y + shift
        if source < 0 or source >= height_a:
            continue
        compared += 1
        row_b = rows_b[y]
        row_a = rows_a[source]
        if row_b == row_a:
            continue
        diff = 0
        for i in range(0, len(row_b), step):
            d = max(abs(row_b[i] - row_a[i]), abs(row_b[i + 1] - row_a[i + 1]),
                    abs(row_b[i + 2] - row_a[i + 2]))
            if d > diff:
                diff = d
        if diff > 0:
            mismatch += 1
            if diff > max_diff:
                max_diff = diff

    run, run_start = longest_uniform_run(rows_b)
    # 判定只看逐行一致性：整行纯色可能是合法的标题页/章末留白，只作诊断输出。
    ok = mismatch == 0
    print("width=%d height=%d shift=%d" % (width_b, height_b, shift))
    print("compared_rows=%d mismatch_rows=%d max_row_diff=%d" % (compared, mismatch, max_diff))
    print("longest_uniform_run=%d uniform_run_start=%d" % (run, run_start))
    print("verdict=%s" % ("OK" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
