# Continuous-scroll stall reproduction (automated version of
# docs/continuous-scroll-rewrite-handoff-2026-12-09.md section 2.2).
#
# Usage (from repo root or anywhere):
#   powershell -ExecutionPolicy Bypass -File src/Tests/repro_ack_scroll.ps1 `
#       -Book "C:\Users\MoYi-Sheep\Desktop\EPUB TEST\...\Directing the Camera - Gil Bettman.epub"
#
# Flow: isolated SR_SETTINGS_DIR -> start app_wx -> open book -> (optional nav)
#       -> enable continuous mode -> wheel up one step -> print
#       sr_test_scroll_done.txt -> close the process we started ourselves.
# Expectation: with the stall present, spine sticks at a chapter top and
# scroll=0 (wheel up does nothing). After the fix, spine keeps moving and
# scroll lands inside the chapter.
#
# Red lines: the real book is read-only; only the PID started here is closed.
param(
    [Parameter(Mandatory = $true)][string]$Book,
    [string]$Dir = "",
    [string]$App = "",
    [string]$Nav = "",
    [int]$Steps = 1,
    [int]$Dy = -300
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSCommandPath))
if ($App -eq "") { $App = Join-Path $root "build-win-skia2\Release\app_wx.exe" }
if ($Dir -eq "") { $Dir = Join-Path $root "build-win-skia2\e2e_ack" }
if (-not (Test-Path $App)) { throw "app_wx not found: $App" }
if (-not (Test-Path $Book)) { throw "book not found: $Book" }

[IO.Directory]::CreateDirectory($Dir) | ForEach-Object { $_.FullName }
$enc = New-Object System.Text.UTF8Encoding($false)
$env:SR_SETTINGS_DIR = $Dir

$p = Start-Process -FilePath $App -PassThru -WorkingDirectory $Dir
try {
    [Threading.Thread]::Sleep(6000)
    [IO.File]::WriteAllText("$Dir\sr_test_open.txt", $Book, $enc)
    [Threading.Thread]::Sleep(45000)
    if ($Nav -ne "") {
        [IO.File]::WriteAllText("$Dir\sr_test_nav.txt", $Nav, $enc)
        [Threading.Thread]::Sleep(12000)
    }
    [IO.File]::WriteAllText("$Dir\sr_test_continuous.txt", '1', $enc)
    [Threading.Thread]::Sleep(12000)
    [IO.File]::WriteAllText("$Dir\sr_test_scroll.txt", "$Steps $Dy", $enc)
    [Threading.Thread]::Sleep(10000)
    if (Test-Path "$Dir\sr_test_scroll_done.txt") { Get-Content "$Dir\sr_test_scroll_done.txt" }
    else { "NO_DONE" }
}
finally {
    $null = $p.CloseMainWindow()
    $null = $p.WaitForExit(8000)
}
