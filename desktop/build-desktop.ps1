param(
  [string]$CscExe = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe',
  [string]$OutDir = "$PSScriptRoot\..\dist\win"
)
$ErrorActionPreference = 'Stop'

if (-not (Test-Path $CscExe)) { throw "csc.exe not found: $CscExe" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$src = Join-Path $PSScriptRoot 'OhosAiKitStudio.cs'
$html = Join-Path $PSScriptRoot 'studio.html'
$ico = Join-Path $PSScriptRoot 'ohos-ai-kit.ico'
$manifest = Join-Path $PSScriptRoot 'app.manifest'
$outExe = Join-Path $OutDir 'OhosAiKitStudio.exe'

if (-not (Test-Path $ico)) { throw "icon not found: $ico" }
if (-not (Test-Path $manifest)) { throw "manifest not found: $manifest" }

Write-Host '[1/1] Compiling OhosAiKitStudio.exe (C# 5, /warn:4 /warnaserror, icon + PerMonitorV2 manifest)...'
& $CscExe /nologo /target:winexe /optimize+ /platform:anycpu /warn:4 /warnaserror `
  "/win32icon:$ico" `
  "/win32manifest:$manifest" `
  "/resource:$html,studio.html" `
  /r:System.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll `
  "/out:$outExe" $src
if ($LASTEXITCODE -ne 0) { throw "csc compile failed (exit=$LASTEXITCODE)" }

$item = Get-Item $outExe
$hash = (Get-FileHash $outExe -Algorithm SHA256).Hash
$vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($outExe)
Write-Host "Build complete: $($item.FullName) ($($item.Length) bytes) SHA256=$hash"
Write-Host "Metadata: Product=$($vi.ProductName) FileVersion=$($vi.FileVersion)"
