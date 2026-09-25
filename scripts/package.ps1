# package.ps1 — R9 打包脚本：产出可直接运行的便携包目录 + zip
# 用法: powershell -ExecutionPolicy Bypass -File scripts\package.ps1
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root "build\Release"
$out = Join-Path $root "dist\windows-player-1.3.0-portable"

if (-not (Test-Path "$release\player-app.exe")) {
    Write-Error "先构建: cmake --build build --config Release --target player-app"
}

# 1) Qt 运行时部署（含 QML 模块）
& "$root\third_party\qt\6.8.3\msvc2022_64\bin\windeployqt.exe" --release --qmldir "$root\app" "$release\player-app.exe"

# 2) 组装便携目录
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force -Path $out | Out-Null
Copy-Item "$release\player-app.exe" $out
Copy-Item "$release\*.dll" $out
# Qt 的 QML 模块目录（windeployqt 输出）；platforms/qwindows.dll 是启动必备平台插件，
# 少了它便携包在干净机器上直接 "could not find the Qt platform plugin" 拒绝启动。
# tls 必带：缺 TLS 后端时 Qt Network 的所有 HTTPS（R24 更新检查 / R19 弹幕）静默失败
foreach ($d in @("qml", "QtQuick", "QtQml", "plugins", "platforms", "styles", "imageformats", "multimedia", "tls", "generic", "networkinformation")) {
    if (Test-Path "$release\$d") { Copy-Item -Recurse "$release\$d" $out }
}
# 保险：若 windeployqt 没把 platforms 放进 Release 根，则从 Qt 安装目录补拷
if (-not (Test-Path "$out\platforms\qwindows.dll")) {
    New-Item -ItemType Directory -Force -Path "$out\platforms" | Out-Null
    Copy-Item "$root\third_party\qt\6.8.3\msvc2022_64\plugins\platforms\qwindows.dll" "$out\platforms\"
}
# MSVC 运行时（目标机器可能缺）
foreach ($rt in @("vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll")) {
    $src = Join-Path $env:SystemRoot "System32\$rt"
    if (Test-Path $src) { Copy-Item $src $out }
}

# 3) 说明文件
@"
windows-player 1.3.0 - portable
===============================
C++ + Qt(QML) + FFmpeg self-built video player (learning project).

Run: player-app.exe <video-file>
Shortcuts: Space pause | Left/Right seek | F fullscreen | M mute | [/] speed
           PgUp/PgDn playlist | S snapshot | ./, frame step | Ctrl+O open
"@ | Out-File -Encoding utf8 "$out\README.txt"

# 4) zip
$zip = "$out.zip"
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path $out -DestinationPath $zip
$size = [math]::Round((Get-ChildItem $out -Recurse | Measure-Object Length -Sum).Sum / 1MB, 1)
Write-Host "便携包完成: $out ($size MB) + $zip"
