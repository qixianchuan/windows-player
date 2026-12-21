# fetch-deps.ps1 — CI 用：获取 third_party/ 下的第三方依赖
#
# 为什么要单独一个脚本：third_party/ 整目录被 .gitignore 排除（Qt 光开发包就
# 961 MB），CI runner 上必须重新获取。放在这里而不是内嵌在工作流里，是为了
# 同一份逻辑能在本地和 CI 共用 —— 本地换机器、重装依赖时也用它。
#
# 用法:
#   powershell -File scripts\fetch-deps.ps1                    # 全量
#   powershell -File scripts\fetch-deps.ps1 -SkipQt           # 跳过 Qt（最占时间）
#   powershell -File scripts\fetch-deps.ps1 -CacheDir D:\ci-cache
#
# 环境变量:
#   WP_DEPS_MIRROR   下载镜像前缀。国内访问 qt.io/github 慢时可指向内网镜像，
#                    例如 https://mirrors.tuna.tsinghua.edu.cn/qt/
#
# 退出码: 0 成功 / 1 缺必需项 / 2 下载或解压失败

[CmdletBinding()]
param(
    [switch]$SkipQt,
    [switch]$SkipFfmpeg,
    [switch]$SkipSdl2,
    [switch]$SkipLibass,
    [string]$CacheDir = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$tp = Join-Path $root 'third_party'

# ---------------------------------------------------------------- 依赖清单
# 版本号集中在这里，改版本只动这一处。
# qtserial 末位是 msvc 工具链序号：2015_2017_2019_2022 对应 msvc2015/2017/2019/2022
$deps = @(
    @{ name = 'qt'
       url  = 'https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/qt6_683/6.8.3/6.8.3-0-202410030734qtbase-Windows-MSVC_2022_64bit.7z'
       dest = 'qt/6.8.3'
       # 实际解压后需要的是 msvc2022_64 这一层
       sizeMB = 961
       optional = $false
       notes = 'windeployqt 与 Qt6 CMake 依赖解析都要求 msvc2022_64/lib 下的 *d.lib 存在' }
    @{ name = 'ffmpeg'
       url  = 'https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win64-lgpl-shared.zip'
       dest = 'ffmpeg'
       sizeMB = 80
       optional = $false
       notes = '解压后需重排为 third_party/ffmpeg/{bin,include,lib,presets}' }
    @{ name = 'sdl2'
       url  = 'https://github.com/libsdl-org/SDL/releases/download/release-2.30.6/SDL2-devel-2.30.6-VC.zip'
       dest = 'sdl2'
       sizeMB = 12
       optional = $false
       notes = '' }
    @{ name = 'libass'
       url  = ''   # 见下方 fetch-libass-runtime.ps1
       dest = 'libass'
       sizeMB = 8
       optional = $false
       notes = '走 scripts/fetch-libass-runtime.ps1，不走直链' }
)

function Info  { param($m) Write-Host "  [..] $m" -ForegroundColor DarkGray }
function Ok    { param($m) Write-Host "  [OK] $m" -ForegroundColor Green }
function Warn  { param($m) Write-Host "  [--] $m" -ForegroundColor Yellow }
function Bad   { param($m) Write-Host "  [X] $m"  -ForegroundColor Red }

Write-Host "=== fetch-deps ===" -ForegroundColor Cyan
if (-not (Test-Path $tp)) { New-Item -ItemType Directory -Path $tp | Out-Null }

# 缓存目录：CI 上跨次运行复用，避免每次重下 1 GB
if ($CacheDir) {
    if (-not (Test-Path $CacheDir)) { New-Item -ItemType Directory -Path $CacheDir -Force | Out-Null }
    Info "缓存目录: $CacheDir"
}

$mirror = $env:WP_DEPS_MIRROR
$dlDir = if ($CacheDir) { $CacheDir } else { Join-Path $env:TEMP 'wp-deps' }
if (-not (Test-Path $dlDir)) { New-Item -ItemType Directory -Path $dlDir -Force | Out-Null }

$skipMap = @{ qt = $SkipQt; ffmpeg = $SkipFfmpeg; sdl2 = $SkipSdl2; libass = $SkipLibass }
$missing = @()

foreach ($d in $deps) {
    if ($skipMap[$d.name]) { Warn "跳过 $($d.name)（-Skip$($d.name.Substring(0,1).ToUpper()+$d.name.Substring(1))）"; continue }

    $target = Join-Path $tp $d.dest
    if (Test-Path $target) {
        # 已存在则只做最小校验：目录非空即可，避免每次 CI 都重下 1 GB
        $n = (Get-ChildItem $target -EA SilentlyContinue | Measure-Object).Count
        if ($n -gt 0) { Ok "$($d.name) 已就绪（$target，$n 项）"; continue }
        Warn "$($d.name) 目录存在但为空，重新获取"
    }

    if (-not $d.url) {
        # libass 走专用脚本
        Info "获取 $($d.name) → scripts\fetch-libass-runtime.ps1"
        $s = Join-Path $PSScriptRoot 'fetch-libass-runtime.ps1'
        if (-not (Test-Path $s)) { Bad "缺少 $s"; $missing += $d.name; continue }
        try {
            & powershell -ExecutionPolicy Bypass -File $s -DestDir (Join-Path $tp 'libass') | Out-Null
            if ($LASTEXITCODE -eq 0 -and (Test-Path $target)) { Ok "$($d.name) 已获取" }
            else { Bad "$($d.name) 获取失败（exit $LASTEXITCODE）"; $missing += $d.name }
        } catch { Bad "$($d.name) 异常: $_"; $missing += $d.name }
        continue
    }

    $url = $d.url
    if ($mirror -and $d.name -eq 'qt') { $url = $mirror.TrimEnd('/') + '/' + (Split-Path $d.url -Leaf) }

    $ext = if ($url -match '\.(7z|zip)$') { $Matches[1] } else { 'zip' }
    $archive = Join-Path $dlDir "$($d.name).$ext"
    Info "下载 $($d.name)（约 $($d.sizeMB) MB）…"
    Info "  $url"

    # 已有缓存的归档就不重下
    if (Test-Path $archive) {
        $sz = [math]::Round((Get-Item $archive).Length / 1MB, 1)
        if ($sz -gt ($d.sizeMB * 0.3)) { Info "  复用缓存归档 $archive（$sz MB）" }
        else { Remove-Item $archive -Force }
    }

    if (-not (Test-Path $archive)) {
        try {
            # TLS12 在旧版 PowerShell 上默认关闭，Qt/FFmpeg 站点会直接握手失败
            [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -Uri $url -OutFile $archive -UseBasicParsing -TimeoutSec 1800
        } catch {
            Bad "下载失败: $_"
            $missing += $d.name
            continue
        }
    }
    $sz = [math]::Round((Get-Item $archive).Length / 1MB, 1)
    Ok "已下载 $($d.name) $sz MB"

    Info "解压到 $target …"
    $unpackRc = 1
    # 第八轮 review：解压目标目录必须自己建。原实现直接 -C / -o 指向一个不存在的目录：
    #   · bsdtar: "could not chdir to ..."  exit=1（实测）
    #   · 7z -o<dir> 同样不建目录
    # 而下面从不检查原生工具的 $LASTEXITCODE，失败照样打印 "[OK] 解压完成"。
    try {
        if (-not (Test-Path $target)) { New-Item -ItemType Directory -Path $target -Force | Out-Null }
        if ($ext -eq '7z') {
            # 7z 需要 7-Zip；找不到就明确报出来，不要静默跳过
            $szExe = @(
                "$env:ProgramFiles\7-Zip\7z.exe",
                "${env:ProgramFiles(x86)}\7-Zip\7z.exe"
            ) | Where-Object { Test-Path $_ } | Select-Object -First 1
            if (-not $szExe) {
                # Windows 10+ 自带 tar，bsdtar 支持 7z
                $tar = Get-Command tar -EA SilentlyContinue
                if ($tar) { & $tar.Source -xf $archive -C $target; $unpackRc = $LASTEXITCODE }
                else { throw "需要 7-Zip（或 Win10 自带 tar）来解压 .7z" }
            } else {
                & $szExe x $archive "-o$target" -y | Out-Null
                $unpackRc = $LASTEXITCODE
            }
        } else {
            Expand-Archive -Path $archive -DestinationPath $target -Force
            $unpackRc = 0
        }
        # 第八轮 review：原生工具的退出码不进 try/catch，必须显式检查——否则解压失败仍报 [OK]。
        if ($unpackRc -ne 0) { throw "解压工具返回 $unpackRc" }
        # 第八轮 review：Expand-Archive / tar 都保留压缩包内的**顶层目录**（实测 BtbN 的 ffmpeg zip
        # 解出 third_party/ffmpeg/ffmpeg-master-latest-win64-lgpl-shared/lib），而 CMake 找的是
        # third_party/ffmpeg/lib。上面的 notes 早就写了"解压后需重排"，代码里一直没有。
        # 判据：目标目录下只有一个子目录、且没有直接需要的 bin/include/lib → 把该子目录内容上移。
        $top = @(Get-ChildItem -Path $target -Force | Where-Object { $_.Name -notmatch '^(\._|\.DS_Store)' })
        if ($top.Count -eq 1 -and $top[0].PSIsContainer -and
            -not (Test-Path (Join-Path $target 'lib')) -and
            -not (Test-Path (Join-Path $target 'include'))) {
            $inner = $top[0].FullName
            Info "  重排顶层目录 $($top[0].Name) → $($d.name)"
            Get-ChildItem -Path $inner -Force | ForEach-Object { Move-Item $_.FullName $target -Force }
            Remove-Item $inner -Recurse -Force -EA SilentlyContinue
        }
        Ok "$($d.name) 解压完成"
    } catch {
        Bad "解压失败: $_"
        $missing += $d.name
        continue
    }

    if ($d.notes) { Info "  注意: $($d.notes)" }
}

Write-Host ""
if ($missing.Count -gt 0) {
    Write-Host "=== fetch-deps 失败：缺 $($missing -join ', ') ===" -ForegroundColor Red
    Write-Host "参见 docs\PACKAGING.md 第 1 节（各依赖的手工准备步骤）" -ForegroundColor Yellow
    exit 2
}
Write-Host "=== third_party 就绪 ===" -ForegroundColor Green
exit 0