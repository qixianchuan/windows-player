#Requires -Version 5.1
# package.ps1 两处纯逻辑的回归测试（R6）——不依赖打包/Inno，独立可跑：
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\tests\package_checks.tests.ps1
#
#  1) FFmpeg DLL 完整性检查的命名匹配：内层 Where-Object 若把 $_ 重绑到 FileInfo，
#     "$_*" 会变成"该 DLL 自己的全路径+"永远比不中 → 健康包被误判为缺 DLL、exit 2。
#     断言：5 个前缀都在 = 无缺失；缺 swresample = 恰好报它。
#  2) installer.iss 预处理的 OutputDir 绝对化（R6 新增）：相对 "OutputDir=..\dist"
#     会按临时脚本目录解析 → 安装包落到 %TEMP% 旁而非仓库 dist。断言替换后为绝对路径。

$ErrorActionPreference = 'Stop'
$script:fail = 0; $script:checks = 0
function Assert([bool]$cond, [string]$what) {
    if ($cond) { Write-Host "  [PASS] $what" } else { $script:fail++; Write-Host "  [FAIL] $what" -ForegroundColor Red }
    $script:checks++
}

$root = Join-Path $env:TEMP "wp-r6test"
if (Test-Path $root) { Remove-Item -Recurse -Force $root }
New-Item -ItemType Directory -Force $root | Out-Null
$out = Join-Path $root "portable"; New-Item -ItemType Directory -Force $out | Out-Null

Write-Host ""
Write-Host "=== 1) FFmpeg DLL 完整性检查（命名匹配）==="
function Missing([string[]]$need, [string[]]$names) {
    $need | Where-Object { $p = $_; -not ($names | Where-Object { $_ -like "$p*" }) }
}
# 用 @(...) 强制成数组：Where-Object 只吐一个结果时 PowerShell 会把它拆成标量，
# 标量字符串的 [0] 是"首字符"而非元素 → 断言会假红（与 package.ps1 的 bug 无关）
$all = @("avformat-61.dll","avcodec-61.dll","avutil-59.dll","swscale-8.dll","swresample-5.dll","Qt6Quick.dll")
$missingAll = @(Missing @("avformat","avcodec","avutil","swscale","swresample") $all)
Assert ($missingAll.Count -eq 0) "5 个前缀齐全 → 无缺失（旧 bug 会误报 5 个缺失）"
$noResample = @($all | Where-Object { $_ -ne "swresample-5.dll" })
$missingNo = @(Missing @("avformat","avcodec","avutil","swscale","swresample") $noResample)
Assert ($missingNo.Count -eq 1 -and $missingNo[0] -eq "swresample") "缺 swresample → 恰好报它"

Write-Host ""
Write-Host "=== 2) installer.iss 预处理（OutputDir 绝对化）==="
$iss = Join-Path $root "installer.iss"
@'
#define AppName "windows-player"
#define AppVersion "1.7.1"
OutputDir=..\dist
OutputBaseFilename=windows-player-{#AppVersion}-setup
'@ | Set-Content -Path $iss -Encoding UTF8
$appVersion = "1.7.2"
$pre = (Get-Content $iss -Raw -Encoding UTF8) `
    -replace '(?m)^#define AppVersion\s+"[^"]*"', "#define AppVersion `"$appVersion`"" `
    -replace '(?m)^OutputDir=.*',                 "OutputDir=`"$root\dist`""
Assert ($pre -match [regex]::Escape("OutputDir=`"$root\dist`"")) "OutputDir 被替换为绝对路径"
Assert ($pre -match [regex]::Escape("#define AppVersion `"$appVersion`"")) "AppVersion 替换仍生效"
Assert (-not ($pre -match '(?m)^OutputDir=\\.\\dist\b')) "不再残留相对 OutputDir=..\dist"

Remove-Item -Recurse -Force $root -EA SilentlyContinue
Write-Host ""
Write-Host "=== package_checks: $checks checks, $fail failed ==="
exit $(if ($fail -gt 0) { 1 } else { 0 })
