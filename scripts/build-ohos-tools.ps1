param(
  [string]$SdkRoot = 'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony',
  [string]$JavaExe = 'C:\Program Files\Huawei\DevEco Studio\jbr\bin\java.exe',
  [string]$OutDir = "$PSScriptRoot\..\dist"
)
$ErrorActionPreference = 'Stop'

$clang = Join-Path $SdkRoot 'native\llvm\bin\clang.exe'
$sysroot = Join-Path $SdkRoot 'native\sysroot'
$signTool = Join-Path $SdkRoot 'toolchains\lib\binary-sign-tool.jar'
$srcDir = Join-Path $PSScriptRoot '..\src'
$webuiHtml = Join-Path $PSScriptRoot '..\webui\index.html'
$uiHeader = Join-Path $srcDir 'ui_assets.h'

if (-not (Test-Path $clang)) { throw "clang not found: $clang" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# Embed webui/index.html -> src/ui_assets.h as unsigned char array
if (Test-Path $webuiHtml) {
  Write-Host '[0/6] Embedding webui/index.html -> src/ui_assets.h ...'
  $bytes = [System.IO.File]::ReadAllBytes($webuiHtml)
  $sb = New-Object System.Text.StringBuilder
  [void]$sb.AppendLine('/* Auto-generated from webui/index.html by scripts/build-ohos-tools.ps1 */')
  [void]$sb.AppendLine('#ifndef OHOS_UI_ASSETS_H')
  [void]$sb.AppendLine('#define OHOS_UI_ASSETS_H')
  [void]$sb.AppendLine('#include <stddef.h>')
  [void]$sb.AppendLine('static const unsigned char OHOS_UI_HTML[] = {')
  for ($i = 0; $i -lt $bytes.Length; $i += 16) {
    $end = [Math]::Min($i + 15, $bytes.Length - 1)
    $chunk = ($bytes[$i..$end] | ForEach-Object { "0x{0:x2}" -f $_ }) -join ','
    if ($end -lt $bytes.Length - 1) {
      [void]$sb.AppendLine("  $chunk,")
    } else {
      [void]$sb.AppendLine("  $chunk")
    }
  }
  [void]$sb.AppendLine('};')
  [void]$sb.AppendLine("static const size_t OHOS_UI_HTML_LEN = $($bytes.Length)UL;")
  [void]$sb.AppendLine('#endif')
  [System.IO.File]::WriteAllText($uiHeader, $sb.ToString(), (New-Object System.Text.UTF8Encoding($false)))
} else {
  throw "webui/index.html not found: $webuiHtml"
}

$targets = @(
  @{ Name = 'ohos-cli-bridge';   Src = 'ohos_cli_bridge.c'; Args = @('-O2', '-Wall', '-Wextra', '-pthread') },
  @{ Name = 'ohos-cli-client';   Src = 'ohos_cli_client.c'; Args = @('-O2', '-Wall', '-Wextra') },
  @{ Name = 'ohos-elf-audit';    Src = 'ohos_elf_audit.c';  Args = @('-O2', '-Wall', '-Wextra') },
  @{ Name = 'probe_mmap';        Src = 'probe_mmap.c';      Args = @('-O2', '-Wall', '-Wextra') },
  @{ Name = 'ohos-ui-server';    Src = 'ohos_ui_server.c';  Args = @('-O2', '-Wall', '-Wextra') },
  @{ Name = 'libohos_sigsys.so'; Src = 'ohos_sigsys.c';     Args = @('-O2', '-Wall', '-Wextra', '-fno-builtin', '-fPIC', '-shared', '-nostdlib', '-Wl,-soname,libohos_sigsys.so') }
)

$builtFiles = @()
$step = 1
foreach ($t in $targets) {
  $outPath = Join-Path $OutDir $t.Name
  $srcPath = Join-Path $srcDir $t.Src
  Write-Host "[$step/$($targets.Count)] Compiling $($t.Name) (aarch64-linux-ohos)..."
  $cArgs = @('--target=aarch64-linux-ohos', "--sysroot=$sysroot") + $t.Args + @('-o', $outPath, $srcPath)
  & $clang @cArgs
  if ($LASTEXITCODE -ne 0) { throw "compile $($t.Name) failed (exit=$LASTEXITCODE)" }
  $builtFiles += $outPath
  $step++
}

if (Test-Path $signTool) {
  Write-Host "[SIGN] Self-signing $($builtFiles.Count) artifacts with binary-sign-tool.jar..."
  $prevEAP = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  try {
    foreach ($bin in $builtFiles) {
      $signedBin = "$bin.signed"
      if (Test-Path $signedBin) { Remove-Item -Force $signedBin }
      $signOut = & $JavaExe -jar $signTool sign -inFile $bin -outFile $signedBin -selfSign 1 2>&1
      $signExit = $LASTEXITCODE
      if ($signExit -ne 0 -or -not (Test-Path $signedBin)) {
        $signOut | ForEach-Object { Write-Host $_ }
        throw "self-sign failed for $(Split-Path -Leaf $bin) (exit=$signExit)"
      }
      Move-Item -Path $signedBin -Destination $bin -Force
      Write-Host "  [SIGNED] $(Split-Path -Leaf $bin)"
    }
  } finally {
    $ErrorActionPreference = $prevEAP
  }
} else {
  Write-Warning "binary-sign-tool.jar not found at $signTool; outputs are unsigned."
}

Write-Host "`nBuild complete! Output directory: $OutDir"
foreach ($bin in $builtFiles) {
  $item = Get-Item $bin
  $hash = (Get-FileHash $bin -Algorithm SHA256).Hash
  Write-Host ("  {0,-20} {1,8} bytes  SHA256={2}" -f $item.Name, $item.Length, $hash)
}
