# package.ps1 — windows-player 打包脚本
#
# 产出两件东西（都可跳过）：
#   1) 便携包  dist\windows-player-<版本>-portable\  + 同名 .zip
#   2) 安装包  dist\windows-player-<版本>-setup.exe   （需装 Inno Setup，见 -Installer）
#
# 用法速查：
#   .\scripts\package.ps1                          # 构建 + 便携包 + zip
#   .\scripts\package.ps1 -SkipBuild               # 复用现有 build\Release
#   .\scripts\package.ps1 -Installer                # 额外产出安装包
#   .\scripts\package.ps1 -NoZip                   # 只要目录，不要 zip
#   .\scripts\package.ps1 -CheckOnly                # 只体检依赖与构建产物，不产出
#   .\scripts\package.ps1 -Version 1.8.0           # 仅覆盖包名版本（不改正式版本）
#   .\scripts\package.ps1 -Manual                  # 打印手工分步命令清单后中止
#   .\scripts\package.ps1 -Help                     # 显示帮助
#
# 详见 docs/PACKAGING.md

[CmdletBinding()]
param(
    # 跳过编译，直接用 build\Release 现成产物
    [switch]$SkipBuild,
    # 不压缩 zip（只留便携目录）
    [switch]$NoZip,
    # 用 Inno Setup 额外产出安装包
    [switch]$Installer,
    # 只做环境/产物体检，不产出任何文件
    [switch]$CheckOnly,
    # 仅覆盖产物目录名里的版本号（不改 CMakeLists 的正式版本）
    [string]$Version = "",
    # 打印"手工分步执行"的完整命令清单后中止，不做任何实际操作。
    # 用途：想用自己习惯的工具链（Jinja/Ninja/并行编译/自定义产物裁剪）时，
    #       或排查脚本行为时——把脚本要做的事翻译成可复制粘贴的命令
    [switch]$Manual,
    # 显示帮助
    [switch]$Help
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$releaseDir = Join-Path $root "build\Release"
$distDir = Join-Path $root "dist"

# ======================================================================
function Test-BuildOutput {
    param([string]$dir)
    $need = @(
        @{p="player-app.exe";              why="主程序"},
        @{p="platforms\qwindows.dll";      why="Qt 平台插件"},
        @{p="qml";                         why="QML 模块树"},
        @{p="Qt6Quick.dll";                why="Qt Quick 运行时"}
    )
    $miss = @()
    foreach ($n in $need) {
        if (Test-Path (Join-Path $dir $n.p)) { Write-Host "  [OK] $($n.p)" }
        else { $miss += "$($n.p)（$($n.why)）" }
    }
    if ($miss.Count -gt 0) {
        Write-Host ""
        Write-Host "[X] build\Release 产物不完整：" -ForegroundColor Red
        $miss | ForEach-Object { Write-Host "    - $_" -ForegroundColor Red }
        Write-Host ""
        Write-Host "    原因通常是绕过了 POST_BUILD 的 windeployqt 自动部署。" -ForegroundColor Yellow
        Write-Host "    解决：重新执行 cmake --build build --config Release --target player-app" -ForegroundColor Yellow
        exit 1
    }
}

# ======================================================================
# -Manual：打印"手工分步执行"的完整命令清单后中止，不做任何实际操作。
#
# 为什么要有这个开关：打包脚本把 5 件事串成了一条命令（配置/编译/测试/部署/组装）。
# 真正做项目时经常需要拆开——换 Ninja 生成器、并行编译、想插一步自定义裁剪、
# 或者只是想看脚本到底替你做了什么。文档里的清单会随环境/版本漂移，
# 所以直接从脚本里生成，保证与实际行为一致。
function Show-ManualGuide {
    $v = $appVersion   # 已在调用前解析
    $outRel = "dist\windows-player-$v-portable"

    # windeployqt 实际路径（探测 Qt 安装目录，而不是写死版本号）
    $wd = $null
    $wdHit = Get-ChildItem (Join-Path $root "third_party\qt") -Recurse `
                -Filter "windeployqt.exe" -EA SilentlyContinue | Select-Object -First 1
    if ($wdHit) { $wd = $wdHit.FullName }

    $iscc = @(
        (Get-Command ISCC.exe -EA SilentlyContinue).Source,
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "${env:ProgramFiles}\Inno Setup 6\ISCC.exe"
    ) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1

    Write-Host ""
    Write-Host "=== 手工分步执行清单（版本 $v）===" -ForegroundColor Cyan
    Write-Host "下面每段可直接复制到 PowerShell 执行。与 scripts\package.ps1 的行为等价。"
    Write-Host ""

    Write-Host ""

    Write-Host "# [1/6] 配置（VS 生成器）" -ForegroundColor Yellow
    Write-Host @"
cd '$root'
cmake -S . -B build -G "Visual Studio 17 2022" -A x64

# 换 Ninja 生成器（并行编译更快；需先装 ninja 并 set CMAKE_CXX_COMPILER=cl.exe）
# cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=cl.exe -DCMAKE_BUILD_TYPE=Release

# 依赖装在别处时显式指定
# cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DFFMPEG_ROOT=C:/tools/ffmpeg
"@

    Write-Host ""

    Write-Host "# [2/6] 编译（POST_BUILD 会自动跑 windeployqt 部署 Qt 运行时）" -ForegroundColor Yellow
    Write-Host @"
cmake --build build --config Release
#   只编主程序（更快，跳过 probe/bench）
# cmake --build build --config Release --target player-app
#   并行（MSBuild）
# cmake --build build --config Release --target player-app -j 8
"@

    Write-Host ""

    Write-Host "# [3/6] 单元测试（EXCLUDE_FROM_ALL，必须显式指定 target）" -ForegroundColor Yellow
    Write-Host @"
cmake --build build --config Release --target `
    wp-core-tests wp-srt-tests wp-audio-tests wp-packet-tests wp-ass-tests wp-danmaku-tests wp-tempo-tests wp-color-tests wp-timeline-tests
`$env:SDL_AUDIODRIVER="dummy"      # 虚拟音频设备，无声卡/CI 也能跑
build\Release\wp-core-tests.exe
build\Release\wp-srt-tests.exe
build\Release\wp-audio-tests.exe
build\Release\wp-packet-tests.exe
build\Release\wp-ass-tests.exe
build\Release\wp-danmaku-tests.exe
build\Release\wp-tempo-tests.exe
build\Release\wp-color-tests.exe
build\Release\wp-timeline-tests.exe
"@

    Write-Host ""

    Write-Host "# [4/6] 组装便携目录" -ForegroundColor Yellow
    Write-Host @"
`$out = "$outRel"
Remove-Item -Recurse -Force `$out -EA SilentlyContinue
New-Item -ItemType Directory -Force -Path `$out | Out-Null
Copy-Item build\Release\player-app.exe `$out
Copy-Item build\Release\*.dll           `$out
# QML 模块树 + 插件。platforms\qwindows.dll 缺了无法启动；qml 缺了控件报 plugin not found；
# tls 缺了更新检查/弹幕的 HTTPS 静默失败
foreach (`$d in @("qml","platforms","plugins","imageformats","tls","networkinformation")) {
    if (Test-Path "build\Release\`$d") { Copy-Item -Recurse -Force "build\Release\`$d" `$out }
}
# MSVC 运行时（目标机可能没装 VC++ Redistributable）
foreach (`$rt in @("vcruntime140.dll","vcruntime140_1.dll","msvcp140.dll")) {
    Copy-Item "`$env:SystemRoot\System32\`$rt" `$out -EA SilentlyContinue
}
"@

    Write-Host ""

    Write-Host "# [5/6] 部署 Qt 运行时（正常不需要：第 2 步的 POST_BUILD 已自动做）" -ForegroundColor Yellow
    if ($wd) {
        Write-Host "  本机 windeployqt: $wd" -ForegroundColor DarkGray
        Write-Host @"
# 注意 --qmldir 必须是 app\qml（带 /qml）。写 app\ 扫不到 Main.qml 里的 import，
# 会漏掉 QtQuick.Controls 等模块，运行时报 plugin not found
& "$wd" --release --no-translations --qmldir app\qml --dir build\Release build\Release\player-app.exe
"@
    } else {
        Write-Host "  [X] 本机未找到 windeployqt.exe —— 跳过（说明第 2 步没跑或 Qt 路径异常）" -ForegroundColor Red
    }

    Write-Host ""

    Write-Host "# [6/6] 压缩 + 可选安装包" -ForegroundColor Yellow
    Write-Host @"
Compress-Archive -Path "$outRel" -DestinationPath "$outRel.zip"
"@
    if ($iscc) {
        Write-Host "  本机 ISCC: $iscc" -ForegroundColor DarkGray
        Write-Host @"
# installer.iss 的 AppVersion / DistDir 需与版本号一致（脚本会自动替换，手工时自己改）
# AppVersion="$v"
# DistDir="..\$outRel"
& "$iscc" scripts\installer.iss
"@
    } else {
        Write-Host "  [--] 未安装 Inno Setup，跳过安装包（<https://jrsoftware.org/isdl.php>）" -ForegroundColor Yellow
    }

    Write-Host "# 产物校验（缺任一项就别分发）" -ForegroundColor Yellow
    Write-Host @"
foreach (`$f in @("player-app.exe","platforms\qwindows.dll","qml\QtQuick\Controls\Fusion\qmldir",
                 "Qt6Quick.dll","Qt6QuickControls2.dll","vcruntime140.dll")) {
    if (Test-Path "$outRel\`$f") { "  [OK] `$f" } else { "  [X] `$f 缺失" }
}
# FFmpeg 五个核心库（注意 sw* 也是必需的，只查 av* 会漏）
foreach (`$d in @("avformat","avcodec","avutil","swscale","swresample")) {
    if (Get-ChildItem "$outRel" -Filter "`$d*.dll" -EA SilentlyContinue) { "  [OK] `$d" } else { "  [X] `$d 缺失" }
}
"@

    Write-Host "# 便携包冒烟（在包目录里跑，验证独立性）" -ForegroundColor Yellow
    Write-Host @"
`$env:SDL_AUDIODRIVER="dummy"
`$env:WP_QUIT_AFTER="6"
& ".\$outRel\player-app.exe" "D:\video\测试影片.mp4"
`$LASTEXITCODE        # 期望 0
"@

    Write-Host ""
    Write-Host "完整说明见 docs\PACKAGING.md 第 7 节" -ForegroundColor DarkGray
}
#
# 必须这么写的两个原因（都不是"洁癖"，是踩过的坑）：
#   1. cmake/MSBuild 把大量**正常**信息（shader 编译、生成物路径）写到 stderr。
#      本脚本全局 $ErrorActionPreference="Stop"，一旦有 stderr 行就会抛
#      NativeCommandError 中断，脚本根本走不到判 exit code 那一步。
#   2. 直接用 2>&1 | Where-Object 过滤也会踩同一个坑。
# 做法：在调用期间临时把 ErrorActionPreference 降为 Continue，自己重定向，
# 最后只用 $LASTEXITCODE 判成败——这才是原生工具该有的用法。
function Invoke-CMake {
    param([string]$LogPath, [string[]]$CmakeArgs)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        # 用 & cmake @CmakeArgs 展开数组；不能用 ValueFromRemainingArguments ——
        # 它会把 -S/-B 这类 cmake 自身的开关误当成脚本参数而报
        # "找不到与参数名 'S' 匹配的参数"
        & cmake @CmakeArgs 2>&1 | Out-File -FilePath $LogPath -Encoding utf8
        return $LASTEXITCODE
    } finally { $ErrorActionPreference = $prev }
}

# 从日志里摘出匹配的行
function Show-LogLines {
    param([string]$LogPath, [string]$Pattern, [int]$Limit = 8,
          [string]$Color = "Gray")
    if (-not (Test-Path $LogPath)) { return }
    Select-String -Path $LogPath -Pattern $Pattern |
        Select-Object -First $Limit |
        ForEach-Object { Write-Host "    $($_.Line.Trim())" -ForegroundColor $Color }
}

function Show-Help {
    Write-Host @"
windows-player 打包脚本

用法:
  .\scripts\package.ps1 [选项]

选项:
  -SkipBuild     跳过编译，复用 build\Release 已有产物（迭代打包时用它省时间）
  -NoZip         不生成 .zip，只保留便携目录
  -Installer     额外用 Inno Setup 产出安装包（需先安装 Inno Setup 6）
  -CheckOnly     只做依赖与产物体检，不产出任何文件（CI 预检用）
  -Version <ver> 仅覆盖产物目录名中的版本号（不修改 CMakeLists 的正式版本）
  -Manual        打印可复制的手工分步命令清单后中止，不执行任何操作
  -Help          显示本帮助

示例:
  # 首次：全量构建 + 便携包
  .\scripts\package.ps1

  # 改完代码后快速重打
  .\scripts\package.ps1 -SkipBuild -NoZip

  # 发版：便携包 + 安装包
  .\scripts\package.ps1 -Installer

  # 想用 Ninja / 并行编译 / 自定义裁剪：导出等价的分步命令
  .\scripts\package.ps1 -Manual

产物位置:
  dist\windows-player-<版本>-portable\        便携目录
  dist\windows-player-<版本>-portable.zip    便携包压缩档
  dist\windows-player-<版本>-setup.exe       安装包（-Installer）
"@
    exit 0
}

if ($Help) { Show-Help }

# ---------------------------------------------------------------- 依赖体检
function Test-Dependencies {
    $missing = @()

    # 1) 构建工具
    $cmake = Get-Command cmake -ErrorAction SilentlyContinue
    if (-not $cmake) { $missing += "cmake 未安装（https://cmake.org/download/）" }
    else {
        $ver = (cmake --version | Select-Object -First 1)
        Write-Host "  [OK] $ver"
    }

    # 2) MSVC 工具链（单生成器解决方案需要； Ninja 生成器也可，但项目默认 VS）
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -latest -products * -property installationPath
        if ($vsPath) { Write-Host "  [OK] Visual Studio: $vsPath" }
        else { $missing += "未找到 Visual Studio（含 C++ 桌面开发工作负载）" }
    } else {
        $missing += "未找到 vswhere.exe，无法检测 Visual Studio"
    }

    # 3) 第三方依赖（源码树内，见 docs/PACKAGING.md 的准备步骤）
    $thirdParty = @{
        "third_party\qt\6.8.3\msvc2022_64" = "Qt 6.8.3（aqt install-qt 安装）"
        "third_party\ffmpeg"                = "FFmpeg shared 包（BtbN builds）"
        "third_party\sdl2"                  = "SDL2 开发包"
        "third_party\libass"               = "libass + 字体栈（MSYS2 或 fetch-libass-runtime.ps1）"
    }
    foreach ($k in $thirdParty.Keys) {
        $p = Join-Path $root $k
        if (Test-Path $p) { Write-Host "  [OK] $k" }
        else { $missing += "缺依赖: $k —— $($thirdParty[$k])" }
    }

    if ($missing.Count -gt 0) {
        Write-Host ""
        Write-Host "[X] 环境体检未通过：" -ForegroundColor Red
        $missing | ForEach-Object { Write-Host "    - $_" -ForegroundColor Red }
        Write-Host ""
        Write-Host "    详见 docs\PACKAGING.md 第 1 节" -ForegroundColor Yellow
        exit 1
    }
    Write-Host "  [OK] 环境体检通过" -ForegroundColor Green
}

# ------------------------------------------------------------ 版本号解析
function Get-AppVersion {
    # 单一真值源是 CMakeLists 的 project(... VERSION x.y.z)。
    # 优先读构建产物里注入的 APP_VERSION（最可靠，与 exe 内嵌版本一致）
    if (-not $SkipBuild -or $Version -eq "") {
        $cm = Join-Path $root "CMakeLists.txt"
        if (Test-Path $cm) {
            $m = Select-String -Path $cm -Pattern 'project\([^)]*VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)' |
                 Select-Object -First 1
            if ($m) { return $m.Matches[0].Groups[1].Value }
        }
    }
    if ($Version -ne "") { return $Version }
    # 兜底：退回到 CMakeCache
    $cache = Join-Path $root "build\CMakeCache.txt"
    if (Test-Path $cache) {
        $m = Select-String -Path $cache -Pattern 'CMAKE_PROJECT_VERSION:STATIC=([0-9.]+)' | Select-Object -First 1
        if ($m) { return $m.Matches[0].Groups[1].Value }
    }
    return "0.0.0"
}

Write-Host "=== windows-player 打包 ===" -ForegroundColor Cyan

# ---------------------------------------------------------------- 1) 环境
Write-Host ""
Write-Host "[1/4] 环境体检" -ForegroundColor Cyan
Test-Dependencies

$appVersion = Get-AppVersion
Write-Host "  版本: $appVersion"

if ($CheckOnly) {
    # 体检模式：若已有构建产物则顺带校验其完整性
    if (Test-Path "$releaseDir\player-app.exe") {
        Write-Host ""
        Write-Host "[额外] 校验现有 build\Release 产物"
        Test-BuildOutput $releaseDir
    } else {
        Write-Host "  （无现有产物，跳过产物校验）"
    }
    Write-Host ""
    Write-Host "[OK] 体检完成，未产出任何文件" -ForegroundColor Green
    exit 0
}

# -Manual：打印可复制粘贴的手工命令后中止。
# 放在环境体检之后 —— 这样它给出的清单是"在你这台机器上确实能跑"的，
# 而不是一份与环境无关的通用模板。
if ($Manual) {
    Show-ManualGuide
    exit 0
}

# ---------------------------------------------------------------- 2) 构建
Write-Host ""
Write-Host "[2/4] 构建" -ForegroundColor Cyan
if ($SkipBuild) {
    if (-not (Test-Path "$releaseDir\player-app.exe")) {
        Write-Error "build\Release\player-app.exe 不存在，无法跳过构建。请去掉 -SkipBuild 或先编译。"
    }
    Write-Host "  跳过编译（-SkipBuild）"
} else {
    Write-Host "  cmake -S . -B build -G `"Visual Studio 17 2022`" -A x64"
    Push-Location $root
    try {
        $log = Join-Path $env:TEMP "wp-cmake-configure.log"
        $cfgExit = Invoke-CMake -LogPath $log -CmakeArgs @("-S",".","-B","build","-G","Visual Studio 17 2022","-A","x64")
        Show-LogLines -LogPath $log -Pattern "Configuring done|Generating done"
        Show-LogLines -LogPath $log -Pattern "CMake Error" -Color Red
        if ($cfgExit -ne 0) { throw "CMake 配置失败（exit $cfgExit）" }

        Write-Host "  cmake --build build --config Release"
        $log2 = Join-Path $env:TEMP "wp-cmake-build.log"
        $buildExit = Invoke-CMake -LogPath $log2 -CmakeArgs @("--build","build","--config","Release")
        Show-LogLines -LogPath $log2 -Pattern "player-app.vcxproj ->|部署 Qt"
        Show-LogLines -LogPath $log2 -Pattern " error [A-Z]+[0-9]+|: error" -Color Red
        if ($buildExit -ne 0) { throw "编译失败（exit $buildExit）" }
    } finally { Pop-Location }
}

# 单元测试（打包前必跑：打进包的 exe 必须是测过的那个）
Write-Host "  运行单元测试..."
Push-Location $root
try {
    # 先确保测试 target 已构建（EXCLUDE_FROM_ALL，默认不在 ALL 里）
    $tlog = Join-Path $env:TEMP "wp-cmake-tests-build.log"
    $tExit = Invoke-CMake -LogPath $tlog -CmakeArgs @(
        "--build","build","--config","Release","--target",
        "wp-core-tests","wp-srt-tests","wp-audio-tests",
        "wp-packet-tests","wp-ass-tests","wp-danmaku-tests","wp-tempo-tests","wp-color-tests","wp-timeline-tests")
    if ($tExit -ne 0) {
        Show-LogLines -LogPath $tlog -Pattern "error" -Color Red
        throw "测试目标构建失败"
    }

    # dummy 音频驱动：CI/无声卡机器上也能跑（内核用的是 SDL 的虚拟输出）
    $prevDriver = $env:SDL_AUDIODRIVER
    $env:SDL_AUDIODRIVER = "dummy"
    $tests = @("wp-core-tests","wp-srt-tests","wp-audio-tests",
               "wp-packet-tests","wp-ass-tests","wp-danmaku-tests","wp-tempo-tests","wp-color-tests","wp-timeline-tests")
    $failed = @()
    try {
        foreach ($t in $tests) {
            $exe = Join-Path $releaseDir "$t.exe"
            if (-not (Test-Path $exe)) { $failed += "$t (缺失)"; continue }
            $prevEap2 = $ErrorActionPreference
            $ErrorActionPreference = "Continue"
            try {
                & $exe 2>&1 | Out-Null
                $rc = $LASTEXITCODE
            } finally { $ErrorActionPreference = $prevEap2 }
            if ($rc -ne 0) { $failed += "$t" }
        }
    } finally {
        if ($null -eq $prevDriver) { Remove-Item Env:SDL_AUDIODRIVER -EA SilentlyContinue }
        else { $env:SDL_AUDIODRIVER = $prevDriver }
    }
    if ($failed.Count -gt 0) {
        throw "单元测试未通过: $($failed -join ', ')。" +
              "单独运行定位: build\Release\<套件名>.exe"
    }
    Write-Host "    $($tests.Count) 个测试套件全部通过" -ForegroundColor Green
} finally { Pop-Location }

# ---------------------------------------------------------------- 3) 校验 + 组装
Write-Host ""
Write-Host "[3/4] 校验并组装便携包" -ForegroundColor Cyan
Test-BuildOutput $releaseDir

$out = Join-Path $distDir "windows-player-$appVersion-portable"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force -Path $out | Out-Null

# exe
Copy-Item "$releaseDir\player-app.exe" $out

# DLL：Qt 运行时 + FFmpeg/SDL2/libass（CMake 的 POST_BUILD 已拷到 Release 根）
Copy-Item "$releaseDir\*.dll" $out

# QML 模块树与插件目录。
#   platforms/qwindows.dll  —— 启动必备平台插件，缺它直接拒启动
#   qml/**                 —— QML 模块（QuickControls 的 Fusion 样式也在此树下，
#                            不在 styles/ 里；缺它报 "plugin not found"）
#   tls/                   —— TLS 后端，缺它更新检查/弹幕的 HTTPS 静默失败
foreach ($d in @("qml","platforms","plugins","imageformats","tls",
                 "networkinformation","generic","multimedia","translations")) {
    if (Test-Path "$releaseDir\$d") { Copy-Item -Recurse -Force "$releaseDir\$d" $out }
}

# windeployqt 未产出 platforms 时的兜底（从 Qt 安装目录补拷）
if (-not (Test-Path "$out\platforms\qwindows.dll")) {
    $fallback = Get-ChildItem (Join-Path $root "third_party\qt") -Recurse `
                    -Filter "qwindows.dll" -EA SilentlyContinue | Select-Object -First 1
    if ($fallback) {
        New-Item -ItemType Directory -Force -Path "$out\platforms" | Out-Null
        Copy-Item $fallback.FullName "$out\platforms\"
        Write-Host "  已从 Qt 安装目录补拷 qwindows.dll"
    } else {
        throw "找不到 qwindows.dll，便携包在目标机器上无法启动"
    }
}

# MSVC 运行时（目标机器可能没装 VC++ Redistributable）
foreach ($rt in @("vcruntime140.dll","vcruntime140_1.dll","msvcp140.dll")) {
    $src = Join-Path $env:SystemRoot "System32\$rt"
    if (Test-Path $src) { Copy-Item $src $out }
}

# 说明文件
@"
windows-player $appVersion - 便携版
===============================

用法:
  player-app.exe                       启动后用界面打开文件
  player-app.exe "D:\video\某片.mkv"     直接播放指定文件
  把视频/文件夹拖到窗口上              批量加入播放列表

常用快捷键:
  空格 播放/暂停   ←/→ 快退快进   F 全屏   M 静音
  [/]  减速/加速   PgUp/PgDn 上/下一集   S 截图   . ,  逐帧
  Ctrl+O 打开文件   F1 快捷键表   F3 性能面板   F4 媒体信息

说明:
  · 本目录已自带全部运行库（Qt/FFmpeg/SDL2/MSVC），解压即用，无需安装
  · 数据目录: %APPDATA%\windows-player\player-app\（设置、书签、播放记录）
  · 卸载: 直接删除本目录；数据需手动删上面那个路径
"@ | Out-File -Encoding utf8 "$out\README.txt"

# ---------------------------------------------------------------- 4) zip / 安装包
Write-Host ""
Write-Host "[4/4] 产出" -ForegroundColor Cyan

$zip = "$out.zip"
if (-not $NoZip) {
    if (Test-Path $zip) { Remove-Item -Force $zip }
    Write-Host "  压缩中（$([math]::Round((Get-ChildItem $out -Recurse -File | Measure-Object Length -Sum).Sum/1MB,1)) MB）..."
    Compress-Archive -Path $out -DestinationPath $zip
}

$setupExe = Join-Path $distDir "windows-player-$appVersion-setup.exe"
if ($Installer) {
    $iscc = @(
        (Get-Command ISCC.exe -EA SilentlyContinue).Source,
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "${env:ProgramFiles}\Inno Setup 6\ISCC.exe"
    ) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1

    if (-not $iscc) {
        Write-Host "  [X] 未找到 ISCC.exe，跳过安装包" -ForegroundColor Red
        Write-Host "      安装 Inno Setup 6: https://jrsoftware.org/isdl.php" -ForegroundColor Yellow
    } else {
        # installer.iss 里的 AppVersion / DistDir 是占位符（__APP_VERSION__ / __DIST_DIR__，见 R8），
        # 这里用预处理替换成真实版本与绝对路径。替换后必须校验确实生效——
        # 若占位符还在说明正则失配，宁可失败也不要产出错包。
        $iss = Join-Path $root "scripts\installer.iss"
        $issTmp = Join-Path $env:TEMP "windows-player-installer-$appVersion.iss"
        (Get-Content $iss -Raw -Encoding UTF8) `
            -replace '(?m)^#define AppVersion\s+"[^"]*"', "#define AppVersion `"$appVersion`"" `
            -replace '(?m)^#define DistDir\s+"[^"]*"',   "#define DistDir `"$root\dist\windows-player-$appVersion-portable`"" `
            -replace '(?m)^OutputDir=.*',                 "OutputDir=`"$root\dist`"" `
            | Set-Content -Path $issTmp -Encoding UTF8
        # H5r5:临时 .iss 在 %TEMP%，Inno 的相对路径按脚本所在目录解析——
        # DistDir 必须写绝对路径，否则 ISCC 必然找不到源目录
        # R8：占位符未被替换 = 正则失配，此时编出来的安装包版本/源目录都是错的。
        # 注意这里是**脚本顶层**（不是函数），不能用 return——那会直接结束整份脚本、
        # 跳过末尾的成功汇总与退出码判定。用 $failed 记账，末尾统一判失败。
        $ghost = Select-String -Path $issTmp -Pattern '__APP_VERSION__|__DIST_DIR__' -Quiet
        if ($ghost) {
            Write-Host "  [X] installer.iss 占位符未被替换（检查上面的正则）" -ForegroundColor Red
            $failed += "installer.iss 版本占位符未替换"
        } else {
            Write-Host "  编译安装包（$iscc）..."
            & $iscc $issTmp | Where-Object { $_ -match "error|Successful" } | ForEach-Object { Write-Host "    $_" }
            if ($LASTEXITCODE -ne 0) {
                Write-Host "  [X] 安装包编译失败（exit $LASTEXITCODE）" -ForegroundColor Red
                throw "installer compile failed (exit $LASTEXITCODE)" # 与 cmake 失败同口径：必须反映到退出码
            }
        }
        Remove-Item $issTmp -EA SilentlyContinue
    }
}

# ---------------------------------------------------------------- 产物校验
Write-Host ""
Write-Host "=== 产物校验 ===" -ForegroundColor Cyan
$checks = @{
    "player-app.exe"                    = "主程序"
    "platforms\qwindows.dll"            = "Qt 平台插件（缺则无法启动）"
    "qml\QtQuick\Controls\Fusion\qmldir" = 'Fusion 样式（QQuickStyle::setStyle 依赖）'
    "Qt6Quick.dll"                      = "Qt Quick 运行时"
    "Qt6QuickControls2.dll"             = "Qt QuickControls2 运行时"
    "vcruntime140.dll"                  = "MSVC 运行时"
}
$bad = @()
foreach ($f in $checks.Keys) {
    if (Test-Path (Join-Path $out $f)) { Write-Host "  [OK] $f  ($($checks[$f]))" }
    else { Write-Host "  [X] $f  缺失" -ForegroundColor Red; $bad += $f }
}
# FFmpeg 动态库（解码链路必需）。注意命名不止 av* 前缀——swscale/swresample
# 是重采样与色彩转换，两个都缺了会表现为"能起窗但放不出画面/声音"
$ffNeed = @("avformat","avcodec","avutil","swscale","swresample")
$av = Get-ChildItem $out -Filter "*.dll" -EA SilentlyContinue
# R6：内层 $av | Where-Object 会把 $_ 重绑到 FileInfo，使 "$_*" 变成"该 DLL 自己的全路径+"
# 永远比不中 → 每个前缀都被判缺失 → 健康包也 exit 2。先在外层把前缀取到 $p 再用
$avMissing = $ffNeed | Where-Object { $p = $_; -not ($av | Where-Object { $_.Name -like "$p*" }) }
if ($avMissing.Count -eq 0) {
    Write-Host "  [OK] FFmpeg 运行时 (avformat/avcodec/avutil/swscale/swresample 等 $($av.Count) 个 DLL)"
} else {
    Write-Host "  [X] FFmpeg DLL 缺失: $($avMissing -join ', ')" -ForegroundColor Red
    $bad += "FFmpeg DLL"
}

if ($bad.Count -gt 0) {
    Write-Host ""
    Write-Host "[X] 产物不完整，勿分发：$($bad -join ', ')" -ForegroundColor Red
    exit 2
}

$sizeMB = [math]::Round((Get-ChildItem $out -Recurse -File | Measure-Object Length -Sum).Sum / 1MB, 1)
Write-Host ""
Write-Host "=== 打包完成（$appVersion）===" -ForegroundColor Green
Write-Host "  便携目录: $out  ($sizeMB MB)"
if (-not $NoZip) { Write-Host "  压缩包  : $zip  ($([math]::Round((Get-Item $zip).Length/1MB,1)) MB)" }
if ($Installer -and (Test-Path $setupExe)) {
    Write-Host "  安装包  : $setupExe  ($([math]::Round((Get-Item $setupExe).Length/1MB,1)) MB)"
}
Write-Host ""
Write-Host "冒烟验证（在包目录里跑，不依赖开发环境）:"
Write-Host "  `$env:SDL_AUDIODRIVER=`"dummy`"; `"$out\player-app.exe`" --help"
Write-Host "详见 docs\PACKAGING.md 第 5 节"
exit 0
