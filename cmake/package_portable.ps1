<#
.SYNOPSIS
  Build the portable package (zip) from a build output directory, asserting that
  the third-party license/notice files are inside the archive.

.DESCRIPTION
  Why this exists: the portable package used to be assembled by hand, and the
  2026-12-15 package (61 entries, measured) carried no LICENSE and no NOTICE at
  all - only fonts/LICENSE-STIX.txt. MIT / BSD-3 / Apache-2.0 / FTL / zlib all
  require the notice or the full text to travel with a binary distribution.
  The same archive still shipped files from before the SDL3 migration
  (skia*, wxbase331u*, wxmsw331u_core*, tiff, jpeg62, pcre2-16, libwebp*).

  This script fixes the file list and asserts on the produced zip itself:
  a missing required entry or any stale entry is a hard failure (exit 1), not a
  warning.

  Required (fail if missing):
    app_wx.exe, LICENSE, NOTICE, licenses/*.txt (>= 22), licenses/LICENSE-STIX.txt,
    fonts/LICENSE-STIX.txt, vcruntime140.dll, vcruntime140_1.dll, msvcp140.dll
  Forbidden (fail if present):
    skia*, skparagraph*, skshaper*, skunicode*, wx*.dll, tiff.dll, jpeg62.dll,
    pcre2-*.dll, libwebp*, libsharpyuv.dll

  The license files are placed next to the executable by
  cmake/deploy_licenses.cmake during the build (app_wx POST_BUILD and the
  sr_deploy_runtime ALL target both call it), so this script only gathers,
  packs and asserts.

.NOTES
  Keep this file ASCII-only: Windows PowerShell 5.1 reads a BOM-less file as
  ANSI, so non-ASCII comments here turn into parse errors.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File cmake/package_portable.ps1 -BuildDir .build/licenses/Release
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [string]$OutDir = "",
    [string]$Name = ""
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (-not $OutDir) { $OutDir = Join-Path $repo 'output' }
$BuildDir = (Resolve-Path $BuildDir).Path
if (-not (Test-Path $OutDir)) { New-Item -ItemType Directory -Path $OutDir | Out-Null }
if (-not $Name) { $Name = 'SimpleReader-portable-' + (Get-Date -Format 'yyyyMMdd-HHmm') }

$stale = @('skia*', 'skparagraph*', 'skshaper*', 'skunicode*', 'wx*.dll', 'tiff.dll',
           'jpeg62.dll', 'pcre2-*.dll', 'libwebp*.dll', 'libsharpyuv.dll')
$required = @('app_wx.exe', 'LICENSE', 'NOTICE', 'licenses\LICENSE-STIX.txt',
              'fonts\LICENSE-STIX.txt', 'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll')
$requiredDirs = @('ui', 'lang', 'res', 'fonts', 'licenses')

function Fail($msg) { Write-Host "PKG FAIL $msg" -ForegroundColor Red; exit 1 }

Write-Host "PKG build=$BuildDir"
Write-Host "PKG out=$OutDir name=$Name"

# Input assertions: the build output must already carry the notices and the MSVC
# runtime; otherwise deploy_licenses.cmake did not run for this configuration.
foreach ($r in $required) {
    if (-not (Test-Path (Join-Path $BuildDir $r))) {
        Fail "build output is missing $r - build app_wx first (deploy_licenses.cmake writes the notices in POST_BUILD)"
    }
}
foreach ($d in $requiredDirs) {
    if (-not (Test-Path (Join-Path $BuildDir $d))) { Fail "build output is missing directory $d" }
}

# Stage
$stage = Join-Path $env:TEMP ("SimpleReader-out\pkg-" + $Name)
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Path $stage | Out-Null

foreach ($d in $requiredDirs) {
    Copy-Item -Recurse -Force (Join-Path $BuildDir $d) (Join-Path $stage $d)
}
foreach ($f in @('app_wx.exe', 'LICENSE', 'NOTICE')) {
    Copy-Item -Force (Join-Path $BuildDir $f) (Join-Path $stage $f)
}

# DLLs: take every *.dll from the build output and drop the pre-SDL3 leftovers.
$skipped = @()
$copied = 0
Get-ChildItem -Path $BuildDir -Filter *.dll -File | ForEach-Object {
    $hit = $false
    foreach ($p in $stale) { if ($_.Name -like $p) { $hit = $true } }
    if ($hit) { $skipped += $_.Name }
    else { Copy-Item -Force $_.FullName (Join-Path $stage $_.Name); $copied++ }
}
Write-Host ("PKG dll copied={0} skipped_stale={1}" -f $copied, ($skipped -join ','))

# Package README (reflects the current dependency set, no wxWidgets/Skia wording).
$readme = @(
    'SimpleReader portable package',
    '=============================',
    'Unpack anywhere and run app_wx.exe.',
    '- Settings live in %APPDATA%\SimpleReader\ and "My Documents\Simple Reader\data\", not next to the exe.',
    '- All dependencies are bundled (SDL3 / FreeType / HarfBuzz / fontconfig / LunaSVG / cmark-gfm /',
    '  pdfium / SQLite ...) together with the Microsoft Visual C++ runtime; do not delete any dll.',
    '- LICENSE, NOTICE and the licenses\ directory carry the third-party notices; keep them when',
    '  you redistribute this package.'
) -join "`r`n"
Set-Content -Path (Join-Path $stage 'README.txt') -Value $readme -Encoding UTF8

# Pack
$zip = Join-Path $OutDir ($Name + '.zip')
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -CompressionLevel Optimal

# Assert on the archive, not on the staging directory.
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::OpenRead($zip)
try {
    $entries = @($archive.Entries | Where-Object { $_.Name -ne '' } | ForEach-Object { $_.FullName -replace '/', '\' })
} finally { $archive.Dispose() }

$missing = @()
foreach ($r in $required) { if (-not ($entries -contains $r)) { $missing += $r } }
if ($missing.Count -gt 0) { Fail ("zip is missing required entries: " + ($missing -join ', ')) }

# Count only the top level of licenses\ (the pdfium bundle sits one level deeper and is
# counted separately below); -like would let * swallow the separator.
$licCount = @($entries | Where-Object { $_ -match '^licenses\\[^\\]+\.txt$' }).Count
if ($licCount -lt 22) { Fail "zip has only $licCount files directly under licenses\*.txt (minimum 22)" }
$pdfCount = @($entries | Where-Object { $_ -like 'licenses\pdfium-third-party\*' }).Count
if ($pdfCount -lt 18) { Fail "zip has only $pdfCount files under licenses\pdfium-third-party (minimum 18)" }

$bad = @()
foreach ($e in $entries) {
    $leaf = Split-Path $e -Leaf
    foreach ($p in $stale) { if ($leaf -like $p) { $bad += $e } }
}
if ($bad.Count -gt 0) { Fail ("zip still contains stale entries: " + ($bad -join ', ')) }

# Manifest for later review.
$manifest = Join-Path $OutDir ($Name + '.contents.txt')
$lines = @("# zip: $(Split-Path $zip -Leaf)", "# entries: $($entries.Count)", "# stage: $stage") + ($entries | Sort-Object)
Set-Content -Path $manifest -Value $lines -Encoding UTF8

$sizeMB = [math]::Round((Get-Item $zip).Length / 1MB, 2)
Write-Host ("PKG ok=1 zip={0} entries={1} dll={2} licenses={3} pdfium_third_party={4} size={5}MB manifest={6}" -f `
        $zip, $entries.Count, $copied, $licCount, $pdfCount, $sizeMB, (Split-Path $manifest -Leaf))
exit 0
