#!/usr/bin/env python3
"""Layer dependency guard: lower layers must not include upper-layer headers.

Direction (CREW.md / SIMP-31): platform -> core(Book/Engine) -> render -> appcore -> app_wx.

The scan builds an include graph over src/ (quoted includes only; system and
third-party angle includes are out of scope) and flags every edge that points
upwards, i.e. a file in layer L including a header from layer L' > L.

Existing violations are pinned in src/Tests/layer_deps_allow.txt as
    <relative-path>:<line> <included-relative-path>  <reason>
The list may only shrink: an entry whose violation no longer exists is itself an
error (stale pin), so the count cannot silently drift.

Exit codes: 0 = clean, 1 = violations / stale pins, 2 = setup error.
ASCII-only output on purpose: this runs under ctest on a GBK console.
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from pathlib import Path

LAYERS = ["platform", "core", "render", "appcore", "app_wx"]
RANK = {name: index for index, name in enumerate(LAYERS)}

# Directory -> layer. src/App is appcore by default; the wx shell files are
# re-classified as app_wx from the CMake source lists (single source of truth).
DIR_LAYER = [
    ("src/Platform", "platform"),
    ("src/Core", "core"),
    ("src/Book", "core"),
    ("src/Engine", "core"),
    ("src/Render", "render"),
    ("src/App", "appcore"),
]

# Include search roots used when a relative include does not resolve directly.
SEARCH_ROOTS = [
    "",
    "src",
    "src/App",
    "src/Core",
    "src/Book",
    "src/Engine",
    "src/Render",
    "src/Platform",
]

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
SOURCE_SUFFIXES = {".h", ".hpp", ".hh", ".hxx"}
SCAN_SUFFIXES = {".h", ".hpp", ".hh", ".hxx", ".cpp", ".cc", ".c"}


def cmake_app_wx_files(root: Path) -> set:
    """Files declared inside an app_wx / APP_WX_*_SOURCES block of the build files."""
    found = set()
    for path in sorted(root.glob("cmake/*.cmake")) + [root / "CMakeLists.txt"]:
        if not path.exists():
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        in_block = False
        for raw in text.splitlines():
            line = raw.split("#")[0].strip()
            if "APP_WX_PORTABLE_SOURCES" in line or "APP_WX_COMMON_SOURCES" in line:
                in_block = True
                continue
            if "APP_WX_SOURCES" in line and line.startswith("set("):
                in_block = True
                continue
            if in_block:
                match = re.search(r"(src/[\w./-]+\.(?:cpp|h))", line)
                if match:
                    found.add(match.group(1).replace("\\", "/"))
                    if line.endswith(")"):
                        in_block = not line.endswith(")")
                elif line.endswith(")"):
                    in_block = False
    return found


def classify(rel: str, wx_files: set) -> str:
    rel = rel.replace("\\", "/")
    if rel in wx_files:
        return "app_wx"
    for prefix, layer in DIR_LAYER:
        if rel.startswith(prefix + "/"):
            return layer
    return ""


def index_sources(root: Path):
    files = {}
    for base, _dirs, names in os.walk(root / "src"):
        for name in names:
            if Path(name).suffix.lower() not in SCAN_SUFFIXES:
                continue
            full = Path(base) / name
            rel = full.relative_to(root).as_posix()
            files[rel] = full
    return files


def resolve(include: str, from_rel: str, sources: dict):
    include = include.replace("\\", "/")
    if include.startswith("../"):
        candidate = os.path.normpath(os.path.join(os.path.dirname(from_rel), include))
        candidate = candidate.replace("\\", "/")
        return candidate if candidate in sources else None
    for base in SEARCH_ROOTS:
        candidate = (base + "/" + include).lstrip("/").replace("//", "/")
        candidate = candidate.replace("\\", "/")
        if candidate in sources:
            return candidate
    matches = [rel for rel in sources if rel.endswith("/" + include) or rel == include]
    if len(matches) == 1:
        return matches[0]
    return None


def load_allow(root: Path):
    path = root / "src/Tests/layer_deps_allow.txt"
    pins = {}
    if not path.exists():
        return pins
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        head, _, reason = line.partition("#")
        parts = head.split()
        if not parts:
            continue
        location = parts[0]
        file_part, _, line_part = location.rpartition(":")
        if not file_part:
            file_part, line_part = location, "0"
        included = parts[1] if len(parts) > 1 else ""
        key = (file_part, included)
        pins[key] = {"line": line_part, "reason": reason.strip()}
    return pins


def collect(root: Path):
    wx_files = cmake_app_wx_files(root)
    sources = index_sources(root)
    edges = []
    violations = []
    for rel, full in sorted(sources.items()):
        layer = classify(rel, wx_files)
        if not layer:
            continue
        text = full.read_text(encoding="utf-8", errors="replace")
        for match in INCLUDE_RE.finditer(text):
            target = resolve(match.group(1), rel, sources)
            if not target:
                continue
            target_layer = classify(target, wx_files)
            if not target_layer:
                continue
            line = text.count("\n", 0, match.start()) + 1
            edges.append((rel, layer, target, target_layer))
            if RANK[target_layer] > RANK[layer]:
                violations.append(
                    {
                        "from": rel,
                        "from_layer": layer,
                        "line": line,
                        "to": target,
                        "to_layer": target_layer,
                    }
                )
    return sources, edges, violations


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=None, help="repository root (default: script/../..)")
    parser.add_argument("--list", action="store_true", help="print every violation")
    parser.add_argument(
        "--write-allow",
        action="store_true",
        help="regenerate the whitelist from the current violations (bootstrap only)",
    )
    args = parser.parse_args()

    root = Path(args.root).resolve() if args.root else Path(__file__).resolve().parents[2]
    if not (root / "src").is_dir():
        print("layer_deps: src/ not found under %s" % root)
        return 2

    sources, edges, violations = collect(root)
    pins = load_allow(root)

    if args.write_allow:
        out = root / "src/Tests/layer_deps_allow.txt"
        lines = [
            "# Layer dependency whitelist (SIMP-31). Direction: "
            "platform -> core -> render -> appcore -> app_wx.",
            "# Format: <from-path>:<line> <included-path>  # <reason>",
            "# This list may only SHRINK. A stale entry fails the check on purpose.",
        ]
        for item in sorted(violations, key=lambda v: (v["from"], v["line"])):
            lines.append(
                "%s:%d %s  # %s includes %s"
                % (item["from"], item["line"], item["to"], item["from_layer"], item["to_layer"])
            )
        out.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print("layer_deps: wrote %d pins to %s" % (len(violations), out))
        return 0

    resolved = set()
    for item in violations:
        key = (item["from"], item["to"])
        if key in pins:
            resolved.add(key)
    stale = sorted(key for key in pins if key not in resolved)
    unknown = [
        item for item in violations if (item["from"], item["to"]) not in pins
    ]

    print("layer_deps: layers %s" % " -> ".join(LAYERS))
    print(
        "layer_deps: scanned %d source files, %d intra-src include edges"
        % (len(sources), len(edges))
    )
    print(
        "layer_deps: violations %d, whitelisted %d (stale %d, unlisted %d)"
        % (len(violations), len(pins), len(stale), len(unknown))
    )
    if args.list:
        for item in sorted(violations, key=lambda v: (v["from"], v["line"])):
            print(
                "  %s:%d  %s -> %s  (%s above %s)"
                % (
                    item["from"],
                    item["line"],
                    item["from_layer"],
                    item["to"],
                    item["to_layer"],
                    item["from_layer"],
                )
            )

    if unknown:
        print("layer_deps: FAIL - %d upward include(s) not whitelisted:" % len(unknown))
        for item in unknown:
            print(
                "  %s:%d includes %s (%s -> %s)"
                % (item["from"], item["line"], item["to"], item["from_layer"], item["to_layer"])
            )
    if stale:
        print("layer_deps: FAIL - %d whitelist entry/entries no longer reproduce:" % len(stale))
        for from_path, included in stale:
            print("  %s includes %s" % (from_path, included))

    if unknown or stale:
        return 1
    print("layer_deps: OK (%d pins)" % len(pins))
    return 0


if __name__ == "__main__":
    sys.exit(main())
