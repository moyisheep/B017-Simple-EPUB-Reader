#!/usr/bin/env python3
"""生成 RAR golden 表（独立参照：7-Zip 解出的 SHA-256）。

原则：解压器不能自证，所以本表**只**由 7-Zip 生成；`test_rar_golden.cpp`
只负责比较"我们的输出 == 7z 的输出"。7z 用 `e -so` 流式输出到 stdout，
不落盘（241MB 的 PPMd 样本也不占磁盘）。

用法（工作目录 = 仓库根）：
    python tests/tools/gen_rar_golden.py [--7z PATH] [--data data]
产物：data/tests/rar/golden.txt，行格式 `archive|entry|size|sha256`。
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path

ARCHIVES = [
    "test_read_format_rar.rar",
    "test_read_format_rar_compress_normal.rar",
    "test_read_format_rar_compress_best.rar",
    "test_read_format_rar_binary_data.rar",
    "test_read_format_rar_ppmd_lzss_conversion.rar",
    "test_read_format_rar5_stored.rar",
    "test_read_format_rar5_compressed.rar",
    "test_read_format_rar5_multiple_files.rar",
    "test_read_format_rar5_multiple_files_solid.rar",
    "test_read_format_rar5_arm.rar",
    "test_read_format_rar5_blake2.rar",
    "bobby_make_believe_sample.cbr",
]

DEFAULT_7Z = r"C:\Program Files\7-Zip\7z.exe"


def list_entries(seven_zip: str, archive: Path):
    out = subprocess.run(
        [seven_zip, "l", "-slt", str(archive)],
        capture_output=True, text=True, errors="replace",
    ).stdout
    rows, cur = [], {}
    for line in out.splitlines():
        if not line.strip():
            if cur:
                rows.append(cur)
                cur = {}
            continue
        m = re.match(r"^([A-Za-z][A-Za-z ]*?) = (.*)$", line)
        if m:
            cur[m.group(1).strip()] = m.group(2)
    if cur:
        rows.append(cur)
    entries = []
    for r in rows:
        if "Path" not in r or "Size" not in r:
            continue
        if r.get("Folder") == "+":
            continue
        entries.append((r["Path"].replace("/", "\\"), int(r["Size"])))
    return entries


def stream_sha256(seven_zip: str, archive: Path, entry: str):
    proc = subprocess.Popen(
        [seven_zip, "e", "-so", str(archive), entry],
        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
    )
    h = __import__("hashlib").sha256()
    total = 0
    while True:
        chunk = proc.stdout.read(1 << 20)
        if not chunk:
            break
        h.update(chunk)
        total += len(chunk)
    proc.wait()
    return total, h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--7z", dest="seven_zip", default=DEFAULT_7Z)
    ap.add_argument("--data", default="data")
    args = ap.parse_args()

    data = Path(args.data)
    out_path = data / "tests" / "rar" / "golden.txt"
    out_path.parent.mkdir(parents=True, exist_ok=True)

    lines = [
        "# RAR golden —— 由 7-Zip 独立解压后的 SHA-256（tests/tools/gen_rar_golden.py 生成）",
        "# 格式：archive|entry|size|sha256",
        "# 重新生成：python tests/tools/gen_rar_golden.py（不要用本仓库解码器的输出改写）",
    ]
    for name in ARCHIVES:
        archive = data / name
        if not archive.exists():
            print(f"[SKIP] 缺样本 {archive}", file=sys.stderr)
            continue
        entries = list_entries(args.seven_zip, archive)
        if not entries:
            print(f"[WARN] {name} 无条目", file=sys.stderr)
            continue
        for entry, declared in entries:
            size, sha = stream_sha256(args.seven_zip, archive, entry)
            if size != declared:
                print(f"[WARN] {name} · {entry} 流式长度 {size} != 列表 {declared}", file=sys.stderr)
            lines.append(f"{name}|{entry}|{size}|{sha}")
            print(f"  {name} · {entry} {size} {sha[:12]}…")

    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(f"[WROTE] {out_path} ({len(lines) - 3} 条目)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
