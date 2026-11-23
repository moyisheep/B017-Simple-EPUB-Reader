$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$base = "C:\Users\MoYi-Sheep\Desktop\SimpleReader_AI\SimpleReader_ChatGPT_V1\SimpleReader"
$rel  = "$base\build-cmake\Release"
$out  = "$base\output"
$stamp = Get-Date -Format 'yyyyMMdd-HHmm'
if (-not (Test-Path $out)) { New-Item -ItemType Directory -Path $out | Out-Null }

$portDir = "$out\SimpleReader-portable-$stamp"
if (Test-Path $portDir) { Remove-Item $portDir -Recurse -Force }
New-Item -ItemType Directory -Path $portDir | Out-Null

Copy-Item "$rel\app_wx.exe" $portDir
Get-ChildItem "$rel\*.dll" | ForEach-Object { Copy-Item $_.FullName $portDir }
foreach ($vc in @('vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll')) {
  $p = "C:\Windows\System32\$vc"
  if (Test-Path $p) { Copy-Item $p $portDir -Force }
}
foreach ($d in @('lang', 'res')) {
  if (Test-Path "$rel\$d") { Copy-Item "$rel\$d" "$portDir\$d" -Recurse }
}
@'
SimpleReader 便携版
====================
解压到任意目录后运行 app_wx.exe 即可。
- 设置与阅读记录保存在 %APPDATA%\SimpleReader\ 与 我的文档\Simple Reader\data\，随系统而非随目录。
- 全部依赖 DLL 已随包（wxWidgets/lunasvg/freetype/sqlite/pdfium/quickjs 等）；勿删除任何 dll。
- 建议同时安装 Visual Studio 2015-2022 Redistributable (x64) 以获得系统级运行库。
'@ | Out-File "$portDir\README.txt" -Encoding utf8

$portZip = "$out\SimpleReader-portable-$stamp.zip"
if (Test-Path $portZip) { Remove-Item $portZip -Force }
[IO.Compression.ZipFile]::CreateFromDirectory($portDir, $portZip)
Remove-Item $portDir -Recurse -Force
"portable: $portZip ($([math]::Round((Get-Item $portZip).Length/1MB,1)) MB)"

$srcDir = "$out\SimpleReader-src-$stamp"
if (Test-Path $srcDir) { Remove-Item $srcDir -Recurse -Force }
New-Item -ItemType Directory -Path $srcDir | Out-Null

$exclDirs = @('build-cmake', 'build-skia', 'build-linux', 'build-tomltest', 'x64', '.git', 'testdata', 'output', 'test-output', 'Testing', '.vs', '.zcode', '.zwork')
$exclRoot = @('_*.ps1', '_*.cmd', '_*.txt', '_*.exe', '_stderr*')

Get-ChildItem $base | Where-Object {
  $n = $_.Name
  -not ($exclDirs -contains $n) -and
  -not ($exclRoot | Where-Object { $n -like $_ })
} | ForEach-Object {
  Copy-Item $_.FullName "$srcDir\$($_.Name)" -Recurse -Force -ErrorAction SilentlyContinue
}

$srcZip = "$out\SimpleReader-src-$stamp.zip"
if (Test-Path $srcZip) { Remove-Item $srcZip -Force }
[IO.Compression.ZipFile]::CreateFromDirectory($srcDir, $srcZip)
Remove-Item $srcDir -Recurse -Force
"source:   $srcZip ($([math]::Round((Get-Item $srcZip).Length/1MB,1)) MB)"

"done -> $out"
