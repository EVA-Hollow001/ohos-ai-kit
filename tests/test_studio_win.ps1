param(
  [Parameter(Mandatory = $true)][string]$ExePath,
  [Parameter(Mandatory = $true)][int]$Port,
  [Parameter(Mandatory = $true)][string]$Token
)
$ErrorActionPreference = 'Stop'

if (-not (Test-Path $ExePath)) { throw "Exe not found: $ExePath" }

$asm = [System.Reflection.Assembly]::LoadFrom((Resolve-Path $ExePath).Path)
$bp = $asm.GetType('OhosAiKitStudio.BridgeProto')
$ju = $asm.GetType('OhosAiKitStudio.JsonUtil')
$pg = $asm.GetType('OhosAiKitStudio.Program')
$bf = [System.Reflection.BindingFlags]'Public,NonPublic,Static'

$execM = $bp.GetMethod('Exec', $bf)
$getStrM = $ju.GetMethod('GetStr', $bf)
$getIntM = $ju.GetMethod('GetInt', $bf)
$getArrM = $ju.GetMethod('GetStrArray', $bf)
$fmtExecM = $pg.GetMethod('FormatBridgeExecJson', $bf)
$readBoundM = $pg.GetMethod('ReadStreamBounded', $bf)
$encPsM = $pg.GetMethod('EncodePowerShellCommand', $bf)
$normSdkM = $pg.GetMethod('NormalizeSdkRoot', $bf)
$parseFportM = $pg.GetMethod('ParseFportRulesJson', $bf)
$isLoopM = $pg.GetMethod('IsLoopbackHost', $bf)
$constEqM = $pg.GetMethod('ConstTimeEq', $bf)

function Invoke-Bridge([string]$HostAddr, [int]$P, [string]$Tok, [string]$Cmd, [string]$Cwd, [string[]]$ArgsArr) {
  $params = New-Object object[] 10
  $params[0] = $HostAddr
  $params[1] = $P
  $params[2] = $Tok
  $params[3] = $Cmd
  $params[4] = $Cwd
  $params[5] = $ArgsArr
  $params[6] = 0
  $params[7] = 0
  $params[8] = ''
  $params[9] = 0.0
  $stdout = [string]$execM.Invoke($null, $params)
  return @{
    stdout   = $stdout
    exitCode = [int]$params[6]
    sig      = [int]$params[7]
    stderr   = [string]$params[8]
    rttMs    = [double]$params[9]
  }
}

# 1. ping & info (fragmented TCP)
$rPing = Invoke-Bridge '127.0.0.1' $Port $Token '__ping' '' @()
if ($rPing.exitCode -ne 0 -or -not $rPing.stdout.StartsWith('PONG ohos-cli-bridge/1.0.0')) {
  throw "ping failed: exit=$($rPing.exitCode) out=$($rPing.stdout) err=$($rPing.stderr)"
}
$rInfo = Invoke-Bridge '127.0.0.1' $Port $Token '__info' '' @()
if ($rInfo.exitCode -ne 0 -or $rInfo.stdout -notmatch '"version":\s*"1\.0\.0"') {
  throw "info failed: exit=$($rInfo.exitCode) out=$($rInfo.stdout)"
}
Write-Host '  [PASS] studio c# ping & info (fragmented TCP)'

# 2. echo + utf8 args + cwd + stderr
$cjkArg = -join ([char]0x4E2D, [char]0x6587, [char]0x53C2, [char]0x6570)
$rEcho = Invoke-Bridge '127.0.0.1' $Port $Token 'echo-demo' '/tmp/cs' @('--flag', $cjkArg)
if ($rEcho.exitCode -ne 0 -or $rEcho.stdout -notmatch 'cwd=/tmp/cs' -or -not $rEcho.stdout.Contains($cjkArg) -or $rEcho.stderr -notmatch 'sample-stderr') {
  throw "echo failed: exit=$($rEcho.exitCode) out=$($rEcho.stdout) err=$($rEcho.stderr)"
}
Write-Host '  [PASS] studio c# echo + utf8 args + cwd + stderr'

# 3. multibyte UTF-8 (CJK + emoji) across 3-byte frames
$utf8Expected = -join ([char]0x4E2D, [char]0x6587, [char]0xD83D, [char]0xDE80, [char]0x7AEF, [char]0x5230, [char]0x7AEF, [char]0x6821, [char]0x9A8C)
$rUtf = Invoke-Bridge '127.0.0.1' $Port $Token 'utf8-demo' '' @()
if ($rUtf.exitCode -ne 0 -or $rUtf.stdout.Contains([char]0xFFFD) -or -not $rUtf.stdout.Contains($utf8Expected)) {
  throw "utf8 failed: exit=$($rUtf.exitCode) out=$($rUtf.stdout)"
}
Write-Host '  [PASS] studio c# utf8 multibyte 3-byte streaming'

# 4. localhost IPv4 fast connect
$rLocal = Invoke-Bridge 'localhost' $Port $Token '__ping' '' @()
if ($rLocal.exitCode -ne 0 -or -not $rLocal.stdout.StartsWith('PONG ohos-cli-bridge/1.0.0')) {
  throw "localhost ping failed: $($rLocal.stdout) $($rLocal.stderr)"
}
Write-Host '  [PASS] studio c# localhost IPv4 fast connect'

# 5. auth/allowlist/nonzero exit
$rBad = Invoke-Bridge '127.0.0.1' $Port 'wrong-token' '__ping' '' @()
$rDeny = Invoke-Bridge '127.0.0.1' $Port $Token 'rm' '' @()
$rFail = Invoke-Bridge '127.0.0.1' $Port $Token 'fail-demo' '' @()
if ($rBad.exitCode -ne 13 -or $rDeny.exitCode -ne 126 -or $rFail.exitCode -ne 42) {
  throw "status codes mismatch: bad=$($rBad.exitCode) deny=$($rDeny.exitCode) fail=$($rFail.exitCode)"
}
Write-Host '  [PASS] studio c# auth/allowlist/nonzero exit'

# 6. control-char smuggling & oversized frame rejected
$ctrlCaught = $false
try {
  [void](Invoke-Bridge '127.0.0.1' $Port $Token 'echo-demo' '' @("bad`narg"))
} catch {
  if ($_.Exception.InnerException -is [System.ArgumentException]) { $ctrlCaught = $true }
}
$tabCaught = $false
try {
  [void](Invoke-Bridge '127.0.0.1' $Port $Token "echo`tbad" '' @())
} catch {
  if ($_.Exception.InnerException -is [System.ArgumentException]) { $tabCaught = $true }
}
$hugeCaught = $false
try {
  [void](Invoke-Bridge '127.0.0.1' $Port $Token 'huge-frame-demo' '' @())
} catch {
  if ($_.Exception.InnerException -is [System.IO.IOException] -and $_.Exception.InnerException.Message -match 'Invalid frame length') { $hugeCaught = $true }
}
if (-not $ctrlCaught -or -not $tabCaught -or -not $hugeCaught) {
  throw "guard failed: ctrl=$ctrlCaught tab=$tabCaught huge=$hugeCaught"
}
Write-Host '  [PASS] studio c# control-char smuggling & oversized frame rejected'

# 7. JsonUtil nested/escaped/array/int edge cases
$j1 = '{"nested":{"cmd":"evil","p":"C:\\"},"cmd":"real\"cmd","port":19380,"neg":-7,"args":["a","b\"c","' + $cjkArg + '"]}'
$cmdVal = [string]$getStrM.Invoke($null, @($j1, 'cmd'))
$portVal = [int]$getIntM.Invoke($null, @($j1, 'port', 0))
$negVal = [int]$getIntM.Invoke($null, @($j1, 'neg', 0))
$arrVal = [string[]]$getArrM.Invoke($null, @($j1, 'args'))
if ($cmdVal -ne 'real"cmd' -or $portVal -ne 19380 -or $negVal -ne -7 -or $arrVal.Length -ne 3 -or $arrVal[1] -ne 'b"c' -or $arrVal[2] -ne $cjkArg) {
  throw "JsonUtil mismatch: cmd=$cmdVal port=$portVal neg=$negVal arr=$($arrVal -join '|')"
}
Write-Host '  [PASS] studio c# JsonUtil nested/escaped/array/int edge cases'

# 8. de-DE locale FormatBridgeExecJson valid JSON
$origCulture = [System.Threading.Thread]::CurrentThread.CurrentCulture
try {
  [System.Threading.Thread]::CurrentThread.CurrentCulture = [System.Globalization.CultureInfo]::GetCultureInfo('de-DE')
  $jsonOut = [string]$fmtExecM.Invoke($null, @(0, 0, 1.25, 'ok', ''))
} finally {
  [System.Threading.Thread]::CurrentThread.CurrentCulture = $origCulture
}
if (-not $jsonOut.Contains('"rtt_ms":1.25') -or $jsonOut.Contains('"rtt_ms":1,25')) {
  throw "de-DE JSON invalid: $jsonOut"
}
$parsedJson = $jsonOut | ConvertFrom-Json
if ([double]$parsedJson.rtt_ms -ne 1.25) {
  throw "de-DE parsed rtt mismatch: $($parsedJson.rtt_ms)"
}
Write-Host '  [PASS] studio c# de-DE locale FormatBridgeExecJson valid JSON'

# 9. NormalizeSdkRoot 3 levels + invalid rejected
$tmpBase = Join-Path ([System.IO.Path]::GetTempPath()) ('ohos-sdk-test-' + [System.Guid]::NewGuid().ToString('N'))
try {
  $ohDir = Join-Path $tmpBase 'sdk\default\openharmony'
  $clangDir = Join-Path $ohDir 'native\llvm\bin'
  New-Item -ItemType Directory -Force -Path $clangDir | Out-Null
  New-Item -ItemType File -Force -Path (Join-Path $clangDir 'clang.exe') | Out-Null
  $emptyDir = Join-Path $tmpBase 'empty'
  New-Item -ItemType Directory -Force -Path $emptyDir | Out-Null

  $n1 = [string]$normSdkM.Invoke($null, @([string]$ohDir))
  $n2 = [string]$normSdkM.Invoke($null, @([string](Join-Path $tmpBase 'sdk')))
  $n3 = [string]$normSdkM.Invoke($null, @([string]$tmpBase))
  $n4 = [string]$normSdkM.Invoke($null, @([string]$emptyDir))
  if ($n1 -ne $ohDir -or $n2 -ne $ohDir -or $n3 -ne $ohDir -or $n4 -ne '') {
    throw "NormalizeSdkRoot mismatch: n1=$n1 n2=$n2 n3=$n3 n4=$n4"
  }
} finally {
  if (Test-Path $tmpBase) { Remove-Item -Recurse -Force $tmpBase }
}
Write-Host '  [PASS] studio c# NormalizeSdkRoot 3 levels + invalid rejected'

# 10. ParseFportRulesJson + IsLoopbackHost + ConstTimeEq
$fportRaw = "12345    tcp:19380 tcp:19380    [Forward]`r`n[Empty]`r`n67890    tcp:19381 tcp:19381    [Forward]`r`n"
$fportRules = ([string]$parseFportM.Invoke($null, @($fportRaw))) | ConvertFrom-Json
if ($fportRules.Count -ne 2 -or $fportRules[0].local -ne 'tcp:19380' -or $fportRules[1].remote -ne 'tcp:19381') {
  throw "ParseFportRulesJson mismatch: $fportRaw"
}
if (-not [bool]$isLoopM.Invoke($null, @('127.0.0.1:8080')) -or
    -not [bool]$isLoopM.Invoke($null, @('localhost:19381')) -or
    -not [bool]$isLoopM.Invoke($null, @('[::1]:8080')) -or
    [bool]$isLoopM.Invoke($null, @('evil.com'))) {
  throw 'IsLoopbackHost check failed'
}
if (-not [bool]$constEqM.Invoke($null, @('abc123', 'abc123')) -or
    [bool]$constEqM.Invoke($null, @('abc123', 'abc124')) -or
    [bool]$constEqM.Invoke($null, @('abc', 'abc123'))) {
  throw 'ConstTimeEq check failed'
}
Write-Host '  [PASS] studio c# ParseFportRulesJson + IsLoopbackHost + ConstTimeEq'

# 11. ReadStreamBounded caps oversized stream (Zip Bomb guard)
$bigBytes = New-Object byte[] 102400
for ($i = 0; $i -lt $bigBytes.Length; $i++) { $bigBytes[$i] = [byte]($i % 251) }
$ms = New-Object System.IO.MemoryStream (,$bigBytes)
try {
  $rbArgs = New-Object object[] 3
  $rbArgs[0] = [System.IO.Stream]($ms.PSObject.BaseObject)
  $rbArgs[1] = 4096
  $rbArgs[2] = $false
  $bounded = [byte[]]$readBoundM.Invoke($null, $rbArgs)
  if ($bounded.Length -ne 4096 -or -not [bool]$rbArgs[2]) {
    throw "ReadStreamBounded mismatch: len=$($bounded.Length) truncated=$($rbArgs[2])"
  }
} finally {
  $ms.Dispose()
}
Write-Host '  [PASS] studio c# ReadStreamBounded caps oversized stream'

# 12. JsonUtil unicode escape & control chars
$jUni = '{"msg":"\u4E2D\u6587\tline1\nline2"}'
$uniVal = [string]$getStrM.Invoke($null, @($jUni, 'msg'))
$uniExpected = (-join ([char]0x4E2D, [char]0x6587)) + "`tline1`nline2"
if ($uniVal -ne $uniExpected) {
  throw "JsonUtil unicode mismatch: $uniVal"
}
Write-Host '  [PASS] studio c# JsonUtil unicode escape & control chars'

# 13. EncodePowerShellCommand round-trip
$psSample = "& 'C:\Dir With Spaces\script.ps1' -SdkRoot 'D:\O''Brien' -Note `$env:HOME"
$encoded = [string]$encPsM.Invoke($null, @([string]$psSample))
$decoded = [System.Text.Encoding]::Unicode.GetString([System.Convert]::FromBase64String($encoded))
if ($decoded -ne $psSample) {
  throw "EncodePowerShellCommand round-trip mismatch: $decoded"
}
Write-Host '  [PASS] studio c# EncodePowerShellCommand round-trip'
