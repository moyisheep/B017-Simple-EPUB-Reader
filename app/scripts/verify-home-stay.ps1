# verify-home-stay.ps1
# P0 回归验收（2026-11-30 首页空状态 unhandled exception 崩溃修复）：
#   1) 无参启动 app_wx.exe 停留首页至少 -HomeStaySeconds（默认 120s），期间：
#        - 进程必须存活（不得硬崩溃退出）；
#        - 不得出现任何 "Unhandled exception / exception / 错误 / Error" 顶层窗口标题，
#          也不得出现 wx 异常对话框（类 #32770 且正文含 exception/error/错误/Abort/Retry/Ignore）；
#        - 不得产生新的 sr_crash_*.dmp（崩溃处理器在致命异常时写 dump）。
#      注意：wx 主循环捕获逃逸 C++ 异常后会弹模态框且进程不退出，旧脚本只判存活+dump 会假阳性 PASS，
#      本脚本通过 Win32 枚举顶层窗口/子控件文本显式检测，并记录出现时刻与正文。
#      口径（2026-11-30 用户决定）：首页空闲 wx 异常对话框为【已知挂起缺陷】
#      （docs/known-issue-home-idle-exception-2026-11-30.md），Phase1 默认标 KNOWN-SUSPENDED、
#      不计入新增失败；进程早退/新 dump 仍判 FAIL。Phase2/3（退出循环、开书冒烟）出现对话框一律判 FAIL。
#      修复后验收可加 -StrictHome，把 Phase1 对话框也转为硬 FAIL。
#   2) 优雅关闭（WM_CLOSE -> destroy_host -> 进程退出）重复 -QuickCycles 次，覆盖退出阶段
#      静态对象析构 / litehtml 文档析构回调 delete_font 的路径（本次根因之一）。
#   3) EPUB/PDF/TXT 各打开一本，窗口标题命中关键字且无异常对话框/新 dump 后优雅关闭。
# 隔离：默认把 SR_SETTINGS_DIR 与 [storage] data_dir 都放到 -SettingsDir 下，
#      使 recorder/crashes/logs 也落在隔离目录，不污染用户真实 Documents\Simple Reader\data。
# 只启动/关闭进程并读取窗口与 dump；绝不删除任何文件。
#
# 用法（VS2019 cmake 构建树）：
#   powershell -ExecutionPolicy Bypass -File app\scripts\verify-home-stay.ps1
#   可选：-ExeDir app\build-win\Release -TestData testdata -HomeStaySeconds 120 -SkipBooks
#         -SettingsDir app\build-win\verify-home-settings -NoIsolateData
# 退出码：0 = 全部通过；1 = 存在异常对话框 / 崩溃 dump / 首页提前退出 / 开书失败。

[CmdletBinding()]
param(
    [string]$ExeDir = (Join-Path $PSScriptRoot '..\build-win\Release'),
    [string]$TestData = (Join-Path $PSScriptRoot '..\..\testdata'),
    [int]$HomeStaySeconds = 120,
    [int]$QuickCycles = 3,
    [switch]$SkipBooks,
    # 隔离设置目录，避免污染用户真实 APPDATA；传空字符串可改用真实设置。
    [string]$SettingsDir = (Join-Path $PSScriptRoot '..\build-win\verify-home-settings'),
    # 默认把 [storage] data_dir 也隔离到 SettingsDir\data（crashes/recorder/logs 随之隔离）。
    [switch]$NoIsolateData,
    # 首页空闲 wx 异常对话框当前为【已知挂起缺陷】（见 docs/known-issue-home-idle-exception-2026-11-30.md）：
    # 默认在 Phase1 标记为 KNOWN-SUSPENDED 且不计入新增失败；加 -StrictHome 则恢复为硬 FAIL（修复后验收用）。
    [switch]$StrictHome
)

$ErrorActionPreference = 'Continue'
$ExeDir = (Resolve-Path -LiteralPath $ExeDir).Path
$TestData = (Resolve-Path -LiteralPath $TestData).Path
$exe = Join-Path $ExeDir 'app_wx.exe'
if (-not (Test-Path -LiteralPath $exe)) { Write-Error "app_wx.exe not found: $exe"; exit 2 }

# 证据日志（项目内构建树，gitignored）。
$LogFile = Join-Path $ExeDir ("verify-home-stay-{0}.log" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
try { Start-Transcript -Path $LogFile -Force | Out-Null } catch { Write-Warning "transcript unavailable: $_" }
Write-Output ("LOG_FILE=" + $LogFile)
Write-Output ("EXE=" + $exe)
Write-Output ("TESTDATA=" + $TestData)

# ---- Win32 窗口枚举（检测 wx #32770 异常对话框；不依赖 MainWindowTitle，避免漏检模态框） ----
if (-not ('SrWinEnum' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public class SrWinInfo {
    public string Class;
    public string Title;
    public bool Visible;
    public List<string> Children = new List<string>();
}
public static class SrWinEnum {
    public delegate bool EnumWindowsProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc cb, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr h, EnumWindowsProc cb, IntPtr l);
    public static List<SrWinInfo> Dump(uint targetPid) {
        var res = new List<SrWinInfo>();
        EnumWindows((h,l)=>{
            uint pid; GetWindowThreadProcessId(h, out pid);
            if (pid != targetPid) return true;
            var t = new StringBuilder(1024); GetWindowText(h, t, 1024);
            var c = new StringBuilder(256);  GetClassName(h, c, 256);
            var wi = new SrWinInfo { Class = c.ToString(), Title = t.ToString(), Visible = IsWindowVisible(h) };
            EnumChildWindows(h, (ch,cl)=>{
                var ct = new StringBuilder(2048); GetWindowText(ch, ct, 2048);
                var cc = new StringBuilder(256);  GetClassName(ch, cc, 256);
                if (ct.Length > 0) wi.Children.Add("[" + cc + "] " + ct);
                return true;
            }, IntPtr.Zero);
            res.Add(wi);
            return true;
        }, IntPtr.Zero);
        return res;
    }
}
'@ -Language CSharp
}

function Set-TomlKey {
    param([string[]]$Lines, [string]$Section, [string]$Key, [string]$Value)
    $out = New-Object System.Collections.Generic.List[string]
    $cur = ''; $inSec = $false; $done = $false
    foreach ($l in $Lines) {
        if ($l -match '^\s*\[([^\]]+)\]\s*$') {
            if ($inSec -and -not $done) { $out.Add("$Key = $Value"); $done = $true }
            $cur = $Matches[1].Trim()
            $inSec = ($cur -eq $Section)
            $out.Add($l)
            continue
        }
        if ($inSec -and $l -match ("^\s*" + [regex]::Escape($Key) + "\s*=")) {
            $out.Add("$Key = $Value"); $done = $true; continue
        }
        $out.Add($l)
    }
    if ($inSec -and -not $done) { $out.Add("$Key = $Value"); $done = $true }
    if (-not $done) {
        if ($out.Count -gt 0 -and $out[$out.Count - 1].Trim() -ne '') { $out.Add('') }
        $out.Add("[$Section]")
        $out.Add("$Key = $Value")
    }
    return ,$out.ToArray()
}

# ---- 隔离设置/数据目录 ----
$DataDir = $null
$CrashDirs = New-Object System.Collections.Generic.List[string]
[void]$CrashDirs.Add($ExeDir)
# 已知默认数据目录（崩溃处理器在未隔离时写到 Documents\Simple Reader\data\crashes）。
$defaultCrash = Join-Path $env:USERPROFILE 'Documents\Simple Reader\data\crashes'
if (Test-Path -LiteralPath $defaultCrash) { [void]$CrashDirs.Add($defaultCrash) }

if ($SettingsDir) {
    New-Item -ItemType Directory -Force -Path $SettingsDir | Out-Null
    $env:SR_SETTINGS_DIR = $SettingsDir
    if (-not $NoIsolateData) {
        $DataDir = Join-Path $SettingsDir 'data'
        New-Item -ItemType Directory -Force -Path $DataDir | Out-Null
        [void]$CrashDirs.Insert(0, (Join-Path $DataDir 'crashes'))
        # 确保 settings.toml 内 [storage] data_dir 指向隔离目录、[session] 不恢复旧标签。
        $toml = Join-Path $SettingsDir 'settings.toml'
        $lines = @()
        if (Test-Path -LiteralPath $toml) { $lines = @(Get-Content -LiteralPath $toml) }
        $lines = Set-TomlKey -Lines $lines -Section 'storage' -Key 'data_dir' -Value ("'" + ($DataDir -replace "'","''") + "'")
        $lines = Set-TomlKey -Lines $lines -Section 'session' -Key 'restore_last_tabs' -Value '0'
        Set-Content -LiteralPath $toml -Value $lines -Encoding UTF8
        Write-Output ("ISOLATED_SETTINGS=" + $SettingsDir)
        Write-Output ("ISOLATED_DATA=" + $DataDir)
    } else {
        Write-Output ("SETTINGS_DIR=" + $SettingsDir + " (data dir NOT isolated)")
    }
}
Write-Output ("CRASH_SCAN_DIRS=" + ($CrashDirs -join '; '))

function Get-NewCrashDumps {
    param([datetime]$Since)
    $found = New-Object System.Collections.Generic.List[object]
    foreach ($d in $CrashDirs) {
        if (Test-Path -LiteralPath $d) {
            Get-ChildItem -LiteralPath $d -Filter 'sr_crash_*.dmp' -ErrorAction SilentlyContinue |
                Where-Object { $_.LastWriteTime -gt $Since } |
                ForEach-Object { $found.Add($_) | Out-Null }
        }
    }
    return @($found)
}

function Get-AppWindows {
    param($Proc)
    if ($null -eq $Proc -or $Proc.HasExited) { return @() }
    try { return @([SrWinEnum]::Dump([uint32]$Proc.Id)) } catch { return @() }
}

# 判定异常对话框：标题命中关键字，或 #32770 标准对话框正文含异常/中止重试忽略特征。
function Find-ExceptionDialog {
    param($Proc)
    $hits = @()
    foreach ($w in (Get-AppWindows $Proc)) {
        $childText = ($w.Children -join " | ")
        $blob = "$($w.Title) $childText"
        $isExc = $false
        if ($w.Title -match '(?i)unhandled exception|exception|错误|error') { $isExc = $true }
        if ($w.Class -eq '#32770' -and $blob -match '(?i)unhandled exception|exception|错误|error|abort|retry|ignore|中止|重试|忽略') { $isExc = $true }
        if ($isExc) {
            $hits += [pscustomobject]@{ Class = $w.Class; Title = $w.Title; Visible = $w.Visible; Children = @($w.Children) }
        }
    }
    return ,$hits
}

function Format-DialogEvidence {
    param($Hits)
    $sb = New-Object System.Text.StringBuilder
    foreach ($h in $Hits) {
        [void]$sb.AppendLine(("  DIALOG class=" + $h.Class + " visible=" + $h.Visible + " title=[" + $h.Title + "]"))
        foreach ($ch in $h.Children) { [void]$sb.AppendLine("    CHILD " + $ch) }
    }
    return $sb.ToString()
}

function Stop-AppGracefully {
    param($Proc, [int]$WaitMs = 10000)
    if ($Proc -and -not $Proc.HasExited) {
        [void]$Proc.CloseMainWindow()
        if (-not $Proc.WaitForExit($WaitMs)) {
            Write-Warning "CloseMainWindow timed out; killing PID $($Proc.Id)"
            $Proc.Kill()
            $Proc.WaitForExit(5000)
        }
    }
    Start-Sleep -Milliseconds 800
    if ($Proc) { $Proc.Refresh() }
}

$results = New-Object System.Collections.Generic.List[object]
# 已知挂起缺陷（首页空闲 wx 异常对话框）单独归集，不与新增回归混淆。
$knownSuspended = New-Object System.Collections.Generic.List[object]
function Add-Result {
    param([string]$Phase, [bool]$Ok, [string]$Detail)
    $results.Add([pscustomobject]@{ Phase = $Phase; Ok = $Ok; Detail = $Detail }) | Out-Null
    $tag = if ($Ok) { 'PASS' } else { 'FAIL' }
    Write-Output ("[{0}] {1} :: {2}" -f $tag, $Phase, $Detail)
}

# ---- Phase 1：首页空状态长停留（每秒轮询进程 + 异常对话框） ----
Write-Output "===== Phase 1: home stay ${HomeStaySeconds}s ====="
$since = Get-Date
$p = Start-Process -FilePath $exe -WorkingDirectory $ExeDir -PassThru
$alive = $true; $title = ''; $dialogHits = @(); $dialogAt = $null
$deadline = (Get-Date).AddSeconds($HomeStaySeconds)
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 1
    $p.Refresh()
    if ($p.HasExited) { $alive = $false; break }
    $title = $p.MainWindowTitle
    $hits = Find-ExceptionDialog $p
    if ($hits.Count -gt 0) { $dialogHits = $hits; $dialogAt = Get-Date; break }
}
$dumpsDuring = Get-NewCrashDumps $since
if (-not $p.HasExited) { Stop-AppGracefully $p }
$dumpsAfter = Get-NewCrashDumps $since
$exitCode = if ($p.HasExited) { $p.ExitCode } else { $null }
$detail = "alive_at_end=$alive exit=$exitCode title=[$title] dialogs=$($dialogHits.Count) new_dumps=$($dumpsAfter.Count)"
if ($dialogAt) { $detail += " dialog_at=" + $dialogAt.ToString('HH:mm:ss') }
# 硬失败：进程早退 / 新崩溃 dump；对话框仅在 -StrictHome 时算硬失败。
$homeHardFail = (-not $alive) -or ($dumpsAfter.Count -gt 0) -or ($StrictHome -and $dialogHits.Count -gt 0)
if ($dialogHits.Count -gt 0 -and -not $StrictHome) {
    # 首页空闲 wx 异常对话框 = 已知挂起缺陷（docs/known-issue-home-idle-exception-2026-11-30.md）。
    $knownSuspended.Add([pscustomobject]@{
        Phase = 'home-stay'; At = $(if ($dialogAt) { $dialogAt.ToString('HH:mm:ss') } else { '' });
        Count = $dialogHits.Count; Evidence = (Format-DialogEvidence $dialogHits)
    }) | Out-Null
    Write-Output ("[KNOWN-SUSPENDED] home-stay :: 首页空闲 wx 异常对话框（已知挂起缺陷，不计入新增失败；-StrictHome 可转为硬 FAIL）。" + $detail)
    Write-Output (Format-DialogEvidence $dialogHits)
} else {
    Add-Result 'home-stay' (-not $homeHardFail) $detail
    if ($dialogHits.Count -gt 0) { Write-Output (Format-DialogEvidence $dialogHits) }
}
if ($dumpsAfter.Count -gt 0) { $dumpsAfter | ForEach-Object { Write-Output ("  DUMP: " + $_.FullName) } }

# ---- Phase 2：多次启动-优雅退出循环（覆盖退出析构路径） ----
Write-Output "===== Phase 2: quick launch/close cycles x$QuickCycles ====="
for ($i = 1; $i -le $QuickCycles; $i++) {
    $since = Get-Date
    $p = Start-Process -FilePath $exe -WorkingDirectory $ExeDir -PassThru
    $startedAlive = $false; $cycleDialogs = @()
    $cdl = (Get-Date).AddSeconds(6)
    while ((Get-Date) -lt $cdl) {
        Start-Sleep -Seconds 1
        $p.Refresh()
        if ($p.HasExited) { break }
        $startedAlive = $true
        $hits = Find-ExceptionDialog $p
        if ($hits.Count -gt 0) { $cycleDialogs = $hits; break }
    }
    Stop-AppGracefully $p
    $dumps = Get-NewCrashDumps $since
    $code = if ($p.HasExited) { $p.ExitCode } else { $null }
    $ok = $startedAlive -and ($cycleDialogs.Count -eq 0) -and ($dumps.Count -eq 0)
    Add-Result ("close-cycle-$i") $ok ("started_alive=$startedAlive exit=$code dialogs=$($cycleDialogs.Count) new_dumps=$($dumps.Count)")
    if ($cycleDialogs.Count -gt 0) { Write-Output (Format-DialogEvidence $cycleDialogs) }
    if ($dumps.Count -gt 0) { $dumps | ForEach-Object { Write-Output ("  DUMP: " + $_.FullName) } }
}

# ---- Phase 3：EPUB/PDF/TXT 开书冒烟（轮询异常对话框） ----
if (-not $SkipBooks) {
    Write-Output "===== Phase 3: book open smoke ====="
    $books = @(
        @{ Fmt = 'EPUB'; Path = Join-Path $TestData 'PRINCIPLES OF GEOLOGY - Charles Lyell.epub'; Kw = 'PRINCIPLES' },
        @{ Fmt = 'PDF';  Path = Join-Path $TestData 'sample2.pdf';                                   Kw = 'sample2' },
        @{ Fmt = 'TXT';  Path = Join-Path $TestData 'big_test.txt';                                  Kw = 'big_test' }
    )
    foreach ($b in $books) {
        if (-not (Test-Path -LiteralPath $b.Path)) { Add-Result ("book-" + $b.Fmt) $false "missing sample: $($b.Path)"; continue }
        $since = Get-Date
        $arg = '"' + $b.Path + '"'
        $p = Start-Process -FilePath $exe -WorkingDirectory $ExeDir -ArgumentList $arg -PassThru
        $opened = $false; $title = ''; $bookDialogs = @()
        $deadline = (Get-Date).AddSeconds(40)
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Seconds 1
            $p.Refresh()
            if ($p.HasExited) { break }
            $title = $p.MainWindowTitle
            if ($title -and ($title -match [regex]::Escape($b.Kw))) { $opened = $true; break }
            $hits = Find-ExceptionDialog $p
            if ($hits.Count -gt 0) { $bookDialogs = $hits; break }
        }
        Stop-AppGracefully $p
        $dumps = Get-NewCrashDumps $since
        $code = if ($p.HasExited) { $p.ExitCode } else { $null }
        $ok = $opened -and ($bookDialogs.Count -eq 0) -and ($dumps.Count -eq 0)
        Add-Result ("book-" + $b.Fmt) $ok ("opened=$opened exit=$code title=[$title] dialogs=$($bookDialogs.Count) new_dumps=$($dumps.Count)")
        if ($bookDialogs.Count -gt 0) { Write-Output (Format-DialogEvidence $bookDialogs) }
        if ($dumps.Count -gt 0) { $dumps | ForEach-Object { Write-Output ("  DUMP: " + $_.FullName) } }
    }
}

Write-Output "===== summary ====="
$failed = @($results | Where-Object { -not $_.Ok })
$results | Format-Table -AutoSize | Out-String | Write-Output
if ($knownSuspended.Count -gt 0) {
    Write-Output "===== KNOWN-SUSPENDED（首页空闲弹窗，已知挂起缺陷；不计入新增失败） ====="
    foreach ($k in $knownSuspended) {
        Write-Output ("[" + $k.Phase + "] at=" + $k.At + " dialogs=" + $k.Count)
        Write-Output $k.Evidence
    }
}
if ($failed.Count -gt 0) {
    Write-Output ("VERIFY RESULT: FAIL ({0} phase(s) failed)" -f $failed.Count)
    try { Stop-Transcript | Out-Null } catch {}
    exit 1
}
if ($knownSuspended.Count -gt 0) {
    Write-Output ("VERIFY RESULT: PASS (with {0} known-suspended home-idle dialog(s); see docs/known-issue-home-idle-exception-2026-11-30.md)" -f $knownSuspended.Count)
} else {
    Write-Output "VERIFY RESULT: PASS"
}
try { Stop-Transcript | Out-Null } catch {}
exit 0
