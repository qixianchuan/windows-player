#Requires -Version 5.1
# package-lib.ps1 的回归测试（第六轮 review 建，R93 改为直接测真实实现）——
# 不依赖打包/Inno，独立可跑，也已接入 ci-check.ps1 的 check 阶段：
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\tests\package_checks.tests.ps1
#
# 第七轮 review 挂账：旧版把 package.ps1 的 DLL 匹配 / iss 替换"抄"进测试，第八轮 review 把 iss 改成
# __APP_VERSION__/__DIST_DIR__ 占位符后，测试仍在测旧格式而且一直是绿的。
# 现在统一 dot-source scripts\lib\package-lib.ps1，package.ps1 与测试跑同一份函数。
#
# 覆盖：
#  1) Get-MissingFFmpegDlls：5 个前缀齐全 = 无缺失；缺 swresample = 恰好报它。
#  2) Expand-InstallerIss：真实 scripts\installer.iss 的占位符被替换、OutputDir 绝对化、
#     不再残留 __ 占位符或相对 OutputDir。
#  3) Get-AppVersion：显式 -Version 优先（第七轮 review 挂账的不可达分支）、CMake 真值源、
#     -SkipBuild 时退 CMakeCache、全无时 0.0.0。

$ErrorActionPreference = 'Stop'
$script:fail = 0; $script:checks = 0
function Assert([bool]$cond, [string]$what) {
    if ($cond) { Write-Host "  [PASS] $what" } else { $script:fail++; Write-Host "  [FAIL] $what" -ForegroundColor Red }
    $script:checks++
}

. (Join-Path $PSScriptRoot "..\lib\package-lib.ps1")

$root = Join-Path $env:TEMP "wp-r6test"
if (Test-Path $root) { Remove-Item -Recurse -Force $root }
New-Item -ItemType Directory -Force $root | Out-Null

Write-Host ""
Write-Host "=== 1) FFmpeg DLL 完整性检查（真实函数）==="
$all = @("avformat-61.dll","avcodec-61.dll","avutil-59.dll","swscale-8.dll","swresample-5.dll","Qt6Quick.dll")
$need = @("avformat","avcodec","avutil","swscale","swresample")
$missingAll = @(Get-MissingFFmpegDlls -Names $all -Need $need)
Assert ($missingAll.Count -eq 0) "5 个前缀齐全 → 无缺失（旧 bug 会误报 5 个缺失）"
$noResample = @($all | Where-Object { $_ -ne "swresample-5.dll" })
$missingNo = @(Get-MissingFFmpegDlls -Names $noResample -Need $need)
Assert ($missingNo.Count -eq 1 -and $missingNo[0] -eq "swresample") "缺 swresample → 恰好报它"

Write-Host ""
Write-Host "=== 2) installer.iss 预处理（真实文件 + 真实函数）==="
$iss = Join-Path $PSScriptRoot "..\installer.iss"
$pre = Expand-InstallerIss -Text (Get-Content $iss -Raw -Encoding UTF8) `
    -AppVersion "1.7.2" `
    -DistDir "$root\dist-portable" `
    -OutputDir "$root\dist"
Assert ($pre -match [regex]::Escape('#define AppVersion "1.7.2"')) "AppVersion 占位符被替换"
Assert ($pre -match [regex]::Escape("#define DistDir `"$root\dist-portable`"")) "DistDir 占位符被替换为绝对路径"
Assert ($pre -match [regex]::Escape("OutputDir=`"$root\dist`"")) "OutputDir 被替换为绝对路径"
Assert (-not ($pre -match '__APP_VERSION__|__DIST_DIR__')) "不再残留 __ 占位符"
Assert (-not ($pre -match '(?m)^OutputDir=\.\.\\dist\b')) "不再残留相对 OutputDir=..\dist"
# R95（O-05）：安装器快捷方式必须带 AppUserModelID，且与 main.cpp 的 JumpList::kAppId 一字不差
$mainCpp = Get-Content (Join-Path $PSScriptRoot "..\..\app\main.cpp") -Raw -Encoding UTF8
$mId = [regex]::Match($mainCpp, 'kAppId\[\]\s*=\s*L"([^"]+)"')
$appId = if ($mId.Success) { $mId.Groups[1].Value } else { "" }
Assert ($appId -ne "") "main.cpp 可解析 JumpList::kAppId（$appId）"
$iconLines = @($pre -split "`r?`n" | Where-Object { $_ -match '^\s*Name:' -and $_ -match 'player-app\.exe' })
Assert ($iconLines.Count -ge 2) "installer.iss 至少 2 条 exe 快捷方式（开始菜单 / 桌面）"
$badIcons = @($iconLines | Where-Object { $_ -notmatch [regex]::Escape("AppUserModelID: `"$appId`"") })
Assert ($badIcons.Count -eq 0) "每条快捷方式都带 AppUserModelID = $appId（与 main.cpp 一致）"

Write-Host ""
Write-Host "=== 3) 版本号解析（显式覆盖 / CMake / Cache / 兜底）==="
$vroot = Join-Path $root "ver"
New-Item -ItemType Directory -Force (Join-Path $vroot "build") | Out-Null
"project(windows-player VERSION 9.9.9 LANGUAGES CXX)" |
    Set-Content -Path (Join-Path $vroot "CMakeLists.txt") -Encoding UTF8
"CMAKE_PROJECT_VERSION:STATIC=8.8.8" |
    Set-Content -Path (Join-Path $vroot "build\CMakeCache.txt") -Encoding UTF8
Assert ((Get-AppVersion -Root $vroot) -eq "9.9.9") "默认读 CMakeLists 单一真值源"
# 第七轮 review 挂账：旧实现先读 CMake，-Version 不配 -SkipBuild 时被静默盖掉（分支不可达）
Assert ((Get-AppVersion -Root $vroot -Version "1.8.0") -eq "1.8.0") "显式 -Version 优先于 CMake（不带 -SkipBuild）"
Assert ((Get-AppVersion -Root $vroot -SkipBuild) -eq "8.8.8") "-SkipBuild 且无显式版本 → 退 CMakeCache"
$empty = Join-Path $root "empty"
New-Item -ItemType Directory -Force $empty | Out-Null
Assert ((Get-AppVersion -Root $empty -SkipBuild) -eq "0.0.0") "全无来源 → 0.0.0"

Remove-Item -Recurse -Force $root -EA SilentlyContinue
Write-Host ""
Write-Host "=== package_checks: $script:checks checks, $script:fail failed ==="
exit $(if ($script:fail -gt 0) { 1 } else { 0 })