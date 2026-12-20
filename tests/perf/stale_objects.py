#!/usr/bin/env python3
"""陈旧对象审计：找出「早于最新头文件」的 .obj，替代整树 clean。

背景（2026-12-20）：一次构建被中途杀掉会让 .tlog 半路丢失，留下大量早于最新头文件
的 .obj。写方与读方对结构体偏移认知不同，运行期表现为「新代码引入的垃圾指针」——
看起来完全像代码缺陷，实际是构建产物不一致。整树 clean 要几十分钟，本脚本 2 秒内
给出同样的判断，并只列出需要重编的那几个 TU。

用法：
    python tests/perf/stale_objects.py                     # 自动发现 <根>/.build/* 构建树
    python tests/perf/stale_objects.py --root . --build-dir .build/simp25
    python tests/perf/stale_objects.py --quiet             # 只在有陈旧对象时输出详情

输出（每棵树一行）：
    STALE tree=<构建树> headers_newest=<YYYY-mm-dd HH:MM:SS> stale_objs=<N> sample=<前 5 个>

退出码：0 = 干净；1 = 存在陈旧对象（可当 ctest 用，LABELS perf）。
"""
import argparse
import os
import sys
import time

HEADER_SUFFIXES = ('.h', '.hpp', '.hxx', '.inl')
SOURCE_SUFFIXES = ('.cpp', '.cxx', '.cc', '.c')
SKIP_DIRS = {'.git', '.build', '.worktrees', 'output', 'test-output', '.attic',
             'node_modules', '__pycache__'}


def newest_header_mtime(root, build_dir):
    """src/、third_party/ 下的头 + 构建树里生成的预编译头，取最新 mtime。"""
    newest = 0.0
    newest_path = ''
    for sub in ('src', 'third_party', 'tests'):
        base = os.path.join(root, sub)
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
            for name in filenames:
                if name.endswith(HEADER_SUFFIXES):
                    path = os.path.join(dirpath, name)
                    try:
                        mtime = os.path.getmtime(path)
                    except OSError:
                        continue
                    if mtime > newest:
                        newest, newest_path = mtime, path
    if build_dir:
        for dirpath, dirnames, filenames in os.walk(build_dir):
            dirnames[:] = [d for d in dirnames if d not in ('.git',)]
            for name in filenames:
                if 'pch' in name.lower() and name.endswith(('.h', '.hxx', '.hpp')):
                    path = os.path.join(dirpath, name)
                    try:
                        mtime = os.path.getmtime(path)
                    except OSError:
                        continue
                    if mtime > newest:
                        newest, newest_path = mtime, path
    return newest, newest_path


def collect_objects(build_dir):
    """构建树里的 .obj：只在 <target>.dir/ 下找（VS 生成器唯一的对象目录）。
    不整树遍历：700 MB 的构建树里有几万个 .tlog/.pdb，全走一遍要 8 秒。"""
    found = []
    try:
        entries = list(os.scandir(build_dir))
    except OSError:
        return found
    for entry in entries:
        if not entry.is_dir() or not entry.name.endswith('.dir'):
            continue
        target = entry.name[:-4]
        for dirpath, dirnames, filenames in os.walk(entry.path):
            dirnames[:] = [d for d in dirnames if d not in ('temp', 'tmp')]
            config = os.path.basename(dirpath)
            for name in filenames:
                if name.endswith('.obj'):
                    found.append((os.path.join(dirpath, name), target, config))
    return found


def index_sources(root):
    """basename(去扩展名) -> [源文件相对路径]，用于把 foo.obj 映射回源文件。"""
    index = {}
    for sub in ('src', 'tests', 'third_party'):
        base = os.path.join(root, sub)
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
            for name in filenames:
                if name.endswith(SOURCE_SUFFIXES):
                    stem = os.path.splitext(name)[0]
                    rel = os.path.relpath(os.path.join(dirpath, name), root)
                    index.setdefault(stem, []).append(rel)
    return index


def find_msbuild(build_dir):
    """MSBuild 路径：先看缓存，再按 VS2019 已知安装位置探测（VS 生成器不写 CMAKE_MAKE_PROGRAM）。"""
    cache = os.path.join(build_dir, 'CMakeCache.txt')
    if os.path.exists(cache):
        with open(cache, encoding='utf-8', errors='replace') as handle:
            for line in handle:
                if line.startswith(('CMAKE_MAKE_PROGRAM:', 'CMAKE_VS_MSBUILD_COMMAND:')):
                    value = line.split('=', 1)[1].strip()
                    if value.lower().endswith('msbuild.exe'):
                        return value
    candidates = [
        r'C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/MSBuild/Current/Bin/MSBuild.exe',
        r'C:/Program Files (x86)/Microsoft Visual Studio/2019/Professional/MSBuild/Current/Bin/MSBuild.exe',
        r'C:/Program Files (x86)/Microsoft Visual Studio/2019/Enterprise/MSBuild/Current/Bin/MSBuild.exe',
        r'C:/Program Files (x86)/Microsoft Visual Studio/2019/BuildTools/MSBuild/Current/Bin/MSBuild.exe',
        r'C:/Program Files/Microsoft Visual Studio/2022/Community/MSBuild/Current/Bin/MSBuild.exe',
    ]
    for path in candidates:
        if os.path.exists(path):
            return path
    return ''


def audit(root, build_dir, show_limit, quiet, args_show_targets=3):
    newest, newest_path = newest_header_mtime(root, build_dir)
    if not newest:
        print('STALE tree=%s headers_newest=none stale_objs=0 sample=' % build_dir)
        return 0
    objects = collect_objects(build_dir)
    stale = [(path, target) for path, target, _cfg in objects
             if os.path.getmtime(path) < newest]
    when = time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(newest))
    sample = ', '.join(os.path.basename(p) for p, _t in stale[:5])
    print('STALE tree=%s headers_newest=%s stale_objs=%d sample=%s'
          % (build_dir, when, len(stale), sample))
    if stale and not quiet:
        index = index_sources(root)
        msbuild = find_msbuild(build_dir)
        print('  newest header: %s' % os.path.relpath(newest_path, root).replace(os.sep, '/'))
        by_target = {}
        for path, target in stale:
            stem = os.path.splitext(os.path.basename(path))[0]
            by_target.setdefault(target, set()).add(stem)
        ranked = sorted(by_target.items(), key=lambda kv: -len(kv[1]))
        print('  %d target(s) affected; rebuild only these TUs (do NOT clean the whole tree):'
              % len(ranked))
        for target, stems in ranked[:args_show_targets]:
            print('    # %s: %d stale object(s)' % (target or '?', len(stems)))
            shown = 0
            for stem in sorted(stems):
                sources = index.get(stem, [])
                if not sources:
                    continue
                if shown >= show_limit:
                    print('    # ... (%d more, same pattern)' % (len(stems) - shown))
                    break
                proj = os.path.join(build_dir, '%s.vcxproj' % target)
                exe = msbuild or 'MSBuild.exe'
                print('    "%s" "%s" /t:ClCompile /p:Configuration=Release /p:SelectedFiles="%s"'
                      % (exe.replace('/', os.sep), proj, sources[0].replace('/', os.sep)))
                shown += 1
            if not msbuild:
                print('    # MSBuild.exe not found; fill in the path yourself')
        if len(ranked) > args_show_targets:
            print('    # ... %d more target(s) not shown (raise --show-targets to see them)'
                  % (len(ranked) - args_show_targets))
    return 1 if stale else 0


def default_build_dirs(root):
    base = os.path.join(root, '.build')
    if not os.path.isdir(base):
        return []
    found = []
    for name in sorted(os.listdir(base)):
        candidate = os.path.join(base, name)
        if os.path.isdir(candidate) and os.path.exists(os.path.join(candidate, 'CMakeCache.txt')):
            found.append(candidate)
    return found


def main():
    parser = argparse.ArgumentParser(description='陈旧对象审计（早于最新头文件的 .obj）')
    parser.add_argument('--root', default=os.getcwd(), help='工作区根（含 src/ third_party/）')
    parser.add_argument('--build-dir', action='append', default=None,
                        help='构建树目录，可多次指定；缺省自动发现 <root>/.build/*')
    parser.add_argument('--show-limit', type=int, default=5, help='每个目标最多列出多少条重编命令')
    parser.add_argument('--show-targets', type=int, default=3, help='最多列出多少个目标的重编命令')
    parser.add_argument('--quiet', action='store_true', help='只输出 STALE 汇总行')
    args = parser.parse_args()

    root = os.path.abspath(args.root)
    build_dirs = args.build_dir or default_build_dirs(root)
    if not build_dirs:
        print('STALE tree=<none> no build tree found under %s/.build/*' % root)
        return 0
    worst = 0
    for build_dir in build_dirs:
        worst = max(worst, audit(root, os.path.abspath(build_dir), args.show_limit,
                                  args.quiet, args.show_targets))
    return worst


if __name__ == '__main__':
    sys.exit(main())
