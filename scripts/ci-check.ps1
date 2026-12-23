# ci-check.ps1 — "它还活着吗"守卫（本地与 CI 共用）
#
# 存在的理由：第四轮 review 发现 5 个 P0 级故障，其中 3 个让应用**启动即不可用**，
# 而编译一直"通过"、qmllint 一直零告警。缺的不是静态检查，是一条
# "编完必须真跑一次"的门禁。这个脚本就是那条门禁。
#
# 与 package.ps1 的分工：
#   package.ps1  面向发版（产出可分发的包，步骤重、含压缩）
#   ci-check.ps1 面向守门（快速判定"能不能用"，步骤轻、可只跑局部）
#
# 用法:
#   powershell -File scripts\ci-check.ps1                 # 完整门禁
#   powershell -File scripts\ci-check.ps1 -Fast           # 跳过打包与 GUI 冒烟（<2 分钟）
#   powershell -File scripts\ci-check.ps1 -Only build,test  # 只跑指定阶段
#   powershell -File scripts\ci-check.ps1 -SkipGui       # 显式跳过 GUI 冒烟
#   powershell -File scripts\ci-check.ps1 -Help
#
# 阶段（默认全跑）:
#   check   环境体检（复用 package.ps1 的依赖清单）
#   build   configure + 编译
#   test    12 个单元测试套件
#   package 打包并校验产物完整性
#   smoke   便携包多场景冒烟（含 QML 错误日志扫描）
#
# 退出码: 0=全通过  1=某阶段失败  2=产物不完整  3=用法错误

[CmdletBinding()]
param(
    [switch]$Fast,
    [switch]$SkipGui,
    [string[]]$Only = @(),
    [switch]$Help
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$releaseDir = Join-Path $root "build\Release"

# 无头环境下（多数 CI runner）创建 Qt 窗口可能失败，此时 GUI 冒烟没有意义。
# 显式可用 -SkipGui 关闭；这里再用环境变量做一次自动探测。
if ($env:WP_CI_NO_GUI) { $SkipGui = $true }

function Show-Help {
    Write-Host @"
ci-check.ps1 — "它还活着吗"守卫

用法:
  .\scripts\ci-check.ps1 [选项]

选项:
  -Fast            跳过打包与 GUI 冒烟（快速反馈，适合 pre-commit / 本地）
  -SkipGui         显式跳过 GUI 冒烟（无显示器环境）
  -Only <阶段,...> 只跑指定阶段：check/build/test/package/smoke
  -Help            显示本帮助

示例:
  # 提交前快速自查（约 1 分钟）
  .\scripts\ci-check.ps1 -Fast

  # CI 全量门禁
  .\scripts\ci-check.ps1

  # 只验证编译与单测
  .\scripts\ci-check.ps1 -Only build,test
  # 注：多值传数组需用 -File 的自然分隔或 -Command 包一层：
  #   .\scripts\ci-check.ps1 -Only build,test      # PowerShell 内直接调用 OK
  #   powershell -File .\ci-check.ps1 -Only build,test   # 会当成单个字符串！

环境变量:
  WP_CI_NO_GUI=1     等价于 -SkipGui
  SDL_AUDIODRIVER    单测阶段自动设为 dummy（无声卡环境必需）

退出码: 0 全通过 / 1 某阶段失败 / 2 产物不完整 / 3 用法错误

判定说明（两道独立判据，缺一不可）:
  1. 退出码 —— 崩溃类（0xC0000374 等）与启动即退都在这里现形
  2. stderr 日志 —— 捕捉"退出码 0 但功能不对"，例如配色静默失效、
     控件样式被丢弃这类 QML 层问题
  守卫会强制开启 QT_FORCE_STDERR_LOGGING，否则 Qt 的 QML 诊断不会
  写入 stderr，日志扫描形同虚设（实测踩过）。
"@
    exit 0
}
if ($Help) { Show-Help }

$allStages = @("check", "build", "test", "package", "smoke")
if ($Only.Count -gt 0) {
    foreach ($s in $Only) {
        if ($allStages -notcontains $s) {
            Write-Host "[X] 未知阶段 '$s'，可选: $($allStages -join ', ')" -ForegroundColor Red
            exit 3
        }
    }
    $stages = $Only
} elseif ($Fast) {
    $stages = @("check", "build", "test")
} else {
    $stages = $allStages
}

$script:failed = @()
function Step-Ok   { param($m) Write-Host "  [OK] $m" -ForegroundColor Green }
function Step-Warn { param($m) Write-Host "  [--] $m" -ForegroundColor Yellow }
function Step-Bad  { param($m) Write-Host "  [X] $m" -ForegroundColor Red; $script:failed += $m }

Write-Host "=== ci-check ===" -ForegroundColor Cyan
Write-Host "阶段: $($stages -join ' -> ')"
if ($SkipGui) { Write-Host "GUI 冒烟: 已跳过" -ForegroundColor DarkGray }

# ======================================================================
# [1] 环境体检
# ======================================================================
if ("check" -in $stages) {
    Write-Host ""
    Write-Host "[check] 环境体检" -ForegroundColor Cyan
    if (-not (Get-Command cmake -EA SilentlyContinue)) { Step-Bad "cmake 未安装" }
    else { Step-Ok (cmake --version | Select-Object -First 1) }

    foreach ($d in @("third_party\qt\6.8.3\msvc2022_64",
                     "third_party\ffmpeg", "third_party\sdl2", "third_party\libass")) {
        if (Test-Path (Join-Path $root $d)) { Step-Ok $d }
        else { Step-Bad "缺依赖 $d" }
    }

    # 第八轮 review：脚本编码守卫。PS 5.1 对**无 BOM** 的 .ps1 按本地码页（简中 = 936）解码，
    # 文件里的中文注释/字符串会被拆坏 → 语法错或"正则永远不命中"的语义错。
    # 这个坑第七轮踩过一次（fetch-libass-runtime.ps1），本轮改脚本时又踩了一次，
    # 而当时的体检只做了 ParseInput 语法检查——**用错编码解析出的乱码也能解析通过**。
    # 所以这里判的是字节：含非 ASCII 的 .ps1 必须带 UTF-8 BOM。
    $noBom = @()
    foreach ($f in (Get-ChildItem (Join-Path $root "scripts") -Filter *.ps1 -Recurse -EA SilentlyContinue)) {
        $b = [System.IO.File]::ReadAllBytes($f.FullName)
        $hasBom = ($b.Length -ge 3 -and $b[0] -eq 0xEF -and $b[1] -eq 0xBB -and $b[2] -eq 0xBF)
        $hasNonAscii = $false
        foreach ($x in $b) { if ($x -gt 127) { $hasNonAscii = $true; break } }
        if ($hasNonAscii -and -not $hasBom) { $noBom += $f.Name }
    }
    if ($noBom.Count -gt 0) {
        Step-Bad ("{0} 个 .ps1 缺 UTF-8 BOM（PS 5.1 会按本地码页解码）：{1}" -f $noBom.Count, ($noBom -join ", "))
    } else { Step-Ok "脚本编码（全部带 UTF-8 BOM）" }

    # R91：文档台账守卫——链接/版本/最新 REVIEW/测试套件数/编号连续性，
    # 外加工作轮标题不撞号与 OPEN-ITEMS 的编号/状态词/条数（2026-12-21 追加）。
    # 这些偏差不影响编译，却会让"最新状态"失真（上一轮是人工核出 8 处）。
    $ledger = Join-Path $root "scripts\check-ledger.ps1"
    if (-not (Test-Path -LiteralPath $ledger)) {
        Step-Bad "缺 scripts\check-ledger.ps1（文档台账守卫）"
    } else {
        & powershell -NoProfile -ExecutionPolicy Bypass -File $ledger | Out-Host
        if ($LASTEXITCODE -ne 0) { Step-Bad "文档台账不一致（见上）" }
        else { Step-Ok "文档台账（链接/版本/REVIEW/套件数/编号）" }
    }

    # R93：package.ps1 纯逻辑回归（DLL 前缀匹配 / iss 占位符 / 版本解析）。
    # 第七轮 review 挂账：这份测试一直存在但没 CI 入口，且抄了一份实现——现在跑真实 lib。
    $pkgTest = Join-Path $root "scripts\tests\package_checks.tests.ps1"
    if (-not (Test-Path -LiteralPath $pkgTest)) {
        Step-Bad "缺 scripts\tests\package_checks.tests.ps1（package 纯逻辑回归）"
    } else {
        & powershell -NoProfile -ExecutionPolicy Bypass -File $pkgTest | Out-Host
        if ($LASTEXITCODE -ne 0) { Step-Bad "package 纯逻辑回归失败（见上）" }
        else { Step-Ok "package 纯逻辑（DLL/iss/版本）" }
    }
    if ($script:failed.Count -gt 0) {
        Write-Host ""
        Write-Host "[X] 环境不满足，后续阶段跳过" -ForegroundColor Red
        exit 1
    }
}

# ======================================================================
# [2] 构建
# ======================================================================
if ("build" -in $stages) {
    Write-Host ""
    Write-Host "[build] 配置 + 编译" -ForegroundColor Cyan
    Push-Location $root
    try {
        $log = "$env:TEMP\wp-ci-configure.log"
        $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
        try { & cmake -S . -B build -G "Visual Studio 17 2022" -A x64 2>&1 | Out-File $log -Encoding utf8
              $rc = $LASTEXITCODE } finally { $ErrorActionPreference = $prev }
        Select-String -Path $log -Pattern "Configuring done|Generating done" -EA SilentlyContinue |
            ForEach-Object { Write-Host "  $($_.Line.Trim())" }
        if ($rc -ne 0) {
            Select-String -Path $log -Pattern "CMake Error" -EA SilentlyContinue |
                Select-Object -First 6 | ForEach-Object { Step-Bad $_.Line.Trim() }
            Step-Bad "configure 失败 (exit $rc)"
        } else { Step-Ok "configure" }

        if ($script:failed.Count -eq 0) {
            $log2 = "$env:TEMP\wp-ci-build.log"
            $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
            try { & cmake --build build --config Release 2>&1 | Out-File $log2 -Encoding utf8
                  $rc2 = $LASTEXITCODE } finally { $ErrorActionPreference = $prev }
            $builtLines = Select-String -Path $log2 -Pattern "player-app.vcxproj ->" -EA SilentlyContinue
            $builtLines | ForEach-Object { Write-Host "  $($_.Line.Trim())" }
            if ($rc2 -ne 0) {
                Select-String -Path $log2 -Pattern ": error" -EA SilentlyContinue |
                    Select-Object -First 10 | ForEach-Object { Step-Bad $_.Line.Trim() }
                Step-Bad "编译失败 (exit $rc2)"
            } else {
                # 第八轮 review：退出码 0 不等于"主程序编出来了"。CMakeLists 的守卫是"缺 Qt/FFmpeg 就
                # message(STATUS) 跳过 player-app"，configure 与 build 都返回 0，只产出
                # probe/swr-bench。原实现只把 build 日志里的 "player-app.vcxproj ->" 打印出来、
                # 不当作判据 → pre-commit（-Fast，不含 smoke）会在主程序一行没编时变绿放行。
                # 实测：-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=TRUE → rc=0、player-app.exe 缺失。
                $appExe = Join-Path $releaseDir "player-app.exe"
                if (-not (Test-Path $appExe)) {
                    Step-Bad "编译退出码 0 但未产出 player-app.exe（缺 Qt6 或 FFmpeg？看上面 configure 输出）"
                } elseif (-not $builtLines) {
                    Step-Bad "player-app.exe 存在但不是本次构建产出的（陈旧产物，先删 build\\Release 重试）"
                } else {
                    Step-Ok "编译（含 Qt 运行时自动部署）"
                }
            }
        }
    } finally { Pop-Location }
}

# ======================================================================
# [3] 单元测试
# ======================================================================
if ("test" -in $stages) {
    Write-Host ""
    Write-Host "[test] 单元测试" -ForegroundColor Cyan
    Push-Location $root
    try {
        $tests = @("wp-core-tests","wp-srt-tests","wp-audio-tests",
                   "wp-packet-tests","wp-ass-tests","wp-danmaku-tests","wp-tempo-tests",
                   "wp-color-tests","wp-timeline-tests","wp-process-tests",
                   "wp-bridge-tests","wp-clip-tests")
        $log = "$env:TEMP\wp-ci-testbuild.log"
        $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
        try {
            & cmake --build build --config Release --target @tests 2>&1 | Out-File $log -Encoding utf8
            $rc = $LASTEXITCODE
        } finally { $ErrorActionPreference = $prev }
        if ($rc -ne 0) { Step-Bad "测试目标构建失败" }

        $prevDriver = $env:SDL_AUDIODRIVER
        $env:SDL_AUDIODRIVER = "dummy"     # 无声卡/CI 环境必需
        try {
            foreach ($t in $tests) {
                $exe = Join-Path $releaseDir "$t.exe"
                if (-not (Test-Path $exe)) { Step-Bad "$t 缺失"; continue }
                $p2 = $ErrorActionPreference; $ErrorActionPreference = "Continue"
                try { & $exe 2>&1 | Out-Null; $trc = $LASTEXITCODE } finally { $ErrorActionPreference = $p2 }
                if ($trc -eq 0) { Step-Ok $t } else { Step-Bad "$t (exit $trc)" }
            }
        } finally {
            if ($null -eq $prevDriver) { Remove-Item Env:SDL_AUDIODRIVER -EA SilentlyContinue }
            else { $env:SDL_AUDIODRIVER = $prevDriver }
        }
    } finally { Pop-Location }
}

# ======================================================================
# [4] 打包
# ======================================================================
$portableDir = $null
if ("package" -in $stages) {
    Write-Host ""
    Write-Host "[package] 打包 + 产物校验" -ForegroundColor Cyan
    $pkgLog = "$env:TEMP\wp-ci-package.log"
    $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    try {
        & powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "package.ps1") `
            -SkipBuild -NoZip 2>&1 | Out-File $pkgLog -Encoding utf8
        $rc = $LASTEXITCODE
    } finally { $ErrorActionPreference = $prev }

    if ($rc -eq 0) {
        Select-String -Path $pkgLog -Pattern "便携目录:" -EA SilentlyContinue |
            ForEach-Object { Write-Host "  $($_.Line.Trim())" }
        # 从日志解析产物路径（"便携目录: <path> (N MB)"）
        $line = Select-String -Path $pkgLog -Pattern "便携目录:\s+(.+?)\s+\(" -EA SilentlyContinue |
                Select-Object -First 1
        if ($line) { $portableDir = $line.Matches[0].Groups[1].Value.Trim() }
        Step-Ok "打包与产物完整性校验"
    } elseif ($rc -eq 2) {
        Select-String -Path $pkgLog -Pattern "^\s+\[X\]" -EA SilentlyContinue |
            Select-Object -First 6 | ForEach-Object { Step-Bad $_.Line.Trim() }
        Step-Bad "产物不完整（退出码 2）——勿分发"
    } else {
        Select-String -Path $pkgLog -Pattern "Exception|throw|失败" -EA SilentlyContinue |
            Select-Object -First 5 | ForEach-Object { Step-Bad $_.Line.Trim() }
        Step-Bad "打包失败 (exit $rc)"
    }
}

# ======================================================================
# [5] 便携包多场景冒烟
# ======================================================================
if ("smoke" -in $stages) {
    Write-Host ""
    if ($SkipGui) {
        Write-Host "[smoke] GUI 冒烟已跳过（-SkipGui / WP_CI_NO_GUI）" -ForegroundColor DarkGray
    } else {
        Write-Host "[smoke] 便携包多场景冒烟" -ForegroundColor Cyan
        # 优先用打包产物（真实验证"打包出来的东西能用"）；没有就退回 build\Release
        $exe = if ($portableDir -and (Test-Path "$portableDir\player-app.exe")) {
            Join-Path $portableDir "player-app.exe"
        } else {
            Join-Path $releaseDir "player-app.exe"
        }
        $exeRel = $exe.Replace("$root\", "")
        Write-Host "  被测 exe: $exeRel"

        # 场景矩阵：覆盖各类解码/渲染/字幕路径。文件名相对仓库根
        $cases = @(
            @{ n = "空载启动";   a = @();                                   q = 4  },
            @{ n = "H.264";      a = @("third_party\testmedia\t3.mp4");     q = 9  },
            @{ n = "内嵌 ASS";   a = @("third_party\testmedia\t3ass.mkv");  q = 9  },
            @{ n = "无音轨";     a = @("third_party\testmedia\v_only.avi"); q = 8  },
            @{ n = "4K";         a = @("third_party\testmedia\uhd4k.mp4");   q = 10 }
        )

        # ---- 按需生成派生素材 --------------------------------------------
        # t3ass.mkv（t3.mp4 + 内嵌 ASS 轨）不入库：7.3 MB 二进制，仓库里
        # 已有 46 MB 测试素材，不值得为一个样本翻倍。
        # 改为按需合成 —— 输入（t3.mp4 + fancy.ass）都是已追踪的小文件，
        # 任何 CI/本地都能重建出完全一致的样本。
        # 不这么做的话 CI 上这个场景会"素材缺失→跳过"，而 ASS 渲染恰恰是
        # 最该守的路径（libass 特效、样式预设、GPU 叠加层都在这条路上）。
        # —— 这个洞正是本脚本自己引入的，靠"素材缺失就跳过"掩盖过去了。
        $assMkv = Join-Path $root "third_party\testmedia\t3ass.mkv"
        if (-not (Test-Path $assMkv)) {
            $src = Join-Path $root "third_party\testmedia\t3.mp4"
            $ass = Join-Path $root "third_party\testmedia\fancy.ass"
            $ffmpeg = Join-Path $root "third_party\ffmpeg\bin\ffmpeg.exe"
            if ((Test-Path $src) -and (Test-Path $ass) -and (Test-Path $ffmpeg)) {
                $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
                try {
                    # -c copy 不重编码（快，几秒）；-map 0/1 保留原视频音频轨
                    & $ffmpeg -y -loglevel error -i $src -i $ass -map 0 -map 1 `
                        -c copy $assMkv 2>&1 | Out-Null
                    $genRc = $LASTEXITCODE
                } finally { $ErrorActionPreference = $prev }
                if ($genRc -eq 0 -and (Test-Path $assMkv)) {
                    Step-Ok "已合成派生素材 t3ass.mkv（$([math]::Round((Get-Item $assMkv).Length/1MB,1)) MB）"
                } else {
                    Step-Warn "t3ass.mkv 合成失败（exit $genRc），该场景将跳过"
                }
            } else {
                Step-Warn "无法合成 t3ass.mkv（缺 t3.mp4 / fancy.ass / ffmpeg），该场景将跳过"
            }
        }

        # 素材缺失的场景直接跳过（CI 上精简克隆是常见的）。
        # 但要显式告警 —— 静默跳过等于场景没跑，不能和"跑过了"混为一谈。
        $skipped = 0
        foreach ($c in $cases) {
            $missing = $false
            foreach ($a in $c.a) {
                if (-not (Test-Path (Join-Path $root $a))) { $missing = $true }
            }
            if ($missing) { $skipped++; Step-Warn "$($c.n)：测试素材缺失，跳过"; continue }
            if (-not (Test-Path $exe)) { Step-Bad "找不到 $exeRel"; break }

            $logName = "wp-ci-smoke-$($c.n).log"
            $logPath = Join-Path $env:TEMP $logName
            $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
            try {
                $env:SDL_AUDIODRIVER = "dummy"
                $env:WP_QUIT_AFTER = "$($c.q)"
                # 必须显式开启：Qt 的 qDebug/qWarning（含全部 QML 引擎诊断）
                # 默认只进 Windows 调试器，不写 stderr。没有这一行，QML 报错
                # 对本脚本完全不可见 —— 实测如此（第四轮 P0 时日志里一条
                # "Cannot assign to non-existent property" 都没有）。
                # 另注：QML 的 console.warn/log.info 不受此变量控制，仍然
                # 不可靠，不要依赖它们做判据。
                $env:QT_FORCE_STDERR_LOGGING = "1"
                $args = @()
                if ($c.a.Count) { $args = $c.a }
                if ($args.Count) {
                    $p = Start-Process $exe -ArgumentList $args -NoNewWindow -Wait -PassThru `
                            -RedirectStandardError $logPath
                } else {
                    $p = Start-Process $exe -NoNewWindow -Wait -PassThru `
                            -RedirectStandardError $logPath
                }
            } finally { $ErrorActionPreference = $prev }

            # 退出码与日志是两道独立判据，必须都查。
            # 早期版本这里写成"退出码非 0 就 continue"，结果最该看日志的
            # 时刻（崩溃）恰恰跳过了扫描 —— 只报一句"退出码 -1"，
            # 排查者还得自己重跑一遍手工捞 stderr。崩溃现场必须留在输出里。
            $errs = @()
            if (Test-Path $logPath) {
                $errs = Select-String -Path $logPath -EA SilentlyContinue -Pattern @(
                    "Cannot assign to non-existent",
                    "not a function",
                    "not a type",
                    "Unable to assign",
                    "plugin .* not found",
                    "does not support customization",
                    "failed to load component",
                    "TypeError",
                    "ReferenceError",
                    "is not a Item",
                    "Could not attach",
                    "Detected function '.*' created during"
                )
            }

            $exitBad = ($p.ExitCode -ne 0)
            if ($exitBad -and $errs.Count -gt 0) {
                Step-Bad "$($c.n) 退出码 $($p.ExitCode) + $($errs.Count) 条 QML 错误"
                Step-Bad "  首条: $($errs[0].Line.Trim())"
            } elseif ($exitBad) {
                Step-Bad "$($c.n) 退出码 $($p.ExitCode)（日志无 QML 错误，疑似崩溃而非 QML 问题）"
                if (Test-Path $logPath) {
                    $tail = Get-Content $logPath -Tail 3 -EA SilentlyContinue
                    if ($tail) { Step-Bad "  日志末三行: $($tail -join ' | ')" }
                }
            } elseif ($errs.Count -gt 0) {
                # 退出码 0 但日志报错 —— "跑起来了但功能不对"，正是本轮
                # review 那类静默失效（配色全乱、控制栏丢底色）的形态
                Step-Bad "$($c.n) 日志报 $($errs.Count) 条 QML 错误（首条: $($errs[0].Line.Trim())）"
            } else {
                Step-Ok "$($c.n) (exit 0，日志干净)"
            }
        }

        # 跳过的场景不能算通过：门禁的价值在于"跑过了"，没跑就是没跑。
        # 这里只对"素材缺失"导致的跳过判失败（因为它可修：素材或生成逻辑），
        # 且明确告知是哪些场景 —— 否则 CI 绿灯会给出虚假的安全感。
        if ($skipped -gt 0) {
            Step-Bad "$skipped 个场景因素材缺失被跳过 —— 视为未覆盖"
        }

        Remove-Item Env:WP_QUIT_AFTER -EA SilentlyContinue
    }
}

# ======================================================================
Write-Host ""
if ($script:failed.Count -eq 0) {
    Write-Host "=== ci-check 通过 ===" -ForegroundColor Green
    exit 0
}
Write-Host "=== ci-check 失败（$($script:failed.Count) 项）===" -ForegroundColor Red
$script:failed | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
Write-Host ""
Write-Host "排查指引：docs\PACKAGING.md 第 6 节" -ForegroundColor Yellow
exit 1
