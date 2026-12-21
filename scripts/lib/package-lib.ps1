# package-lib.ps1 — package.ps1 的纯逻辑（可被单测直接 dot-source）
#
# 只放不依赖构建环境、不产生副作用的函数。package.ps1 与
# scripts\tests\package_checks.tests.ps1 共用这一份实现——第七轮 review 挂账指出
# 旧测试把逻辑抄了一遍，package.ps1 改了（第八轮 review 的 iss 占位符）测试却还在测旧格式。

# 版本解析：显式 -Version 优先；否则读 CMakeLists 单一真值源；
# -SkipBuild 时退回 CMakeCache；都没有给 0.0.0。
function Get-AppVersion {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [switch]$SkipBuild,
        [string]$Version = ""
    )
    # R93：显式覆盖必须最优先。原实现先读 CMakeLists，导致
    # "package.ps1 -Version 1.8.0"（不带 -SkipBuild）被 CMake 版本静默盖掉，
    # 下面 if ($Version -ne "") 分支永远到不了。
    if ($Version -ne "") { return $Version }
    if (-not $SkipBuild) {
        $cm = Join-Path $Root "CMakeLists.txt"
        if (Test-Path $cm) {
            $m = Select-String -Path $cm -Pattern 'project\([^)]*VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)' |
                 Select-Object -First 1
            if ($m) { return $m.Matches[0].Groups[1].Value }
        }
    }
    $cache = Join-Path $Root "build\CMakeCache.txt"
    if (Test-Path $cache) {
        $m = Select-String -Path $cache -Pattern 'CMAKE_PROJECT_VERSION:STATIC=([0-9.]+)' |
             Select-Object -First 1
        if ($m) { return $m.Matches[0].Groups[1].Value }
    }
    return "0.0.0"
}

# FFmpeg DLL 前缀完整性：返回缺失的前缀数组。
# 注意内层必须先把 $_ 取到 $p —— Where-Object 会把 $_ 重绑到 FileInfo，
# "$_*" 会变成"该 DLL 自己的全路径+"永远比不中（第六轮 review 修过一次，健康包曾 exit 2）。
function Get-MissingFFmpegDlls {
    param(
        [Parameter(Mandatory = $true)][string[]]$Names,
        [Parameter(Mandatory = $true)][string[]]$Need
    )
    $missing = @()
    foreach ($p in $Need) {
        $hit = @($Names | Where-Object { $_ -like "$p*" })
        if ($hit.Count -eq 0) { $missing += $p }
    }
    return $missing
}

# installer.iss 预处理：替换 __APP_VERSION__ / __DIST_DIR__，并把 OutputDir 绝对化。
# 返回替换后的全文；调用方负责写临时文件并校验没有残留 __ 占位符。
# 第八轮 review 起 iss 用占位符而不是写死版本，临时文件在 %TEMP% 时相对 OutputDir 会解析错。
function Expand-InstallerIss {
    param(
        [Parameter(Mandatory = $true)][string]$Text,
        [Parameter(Mandatory = $true)][string]$AppVersion,
        [Parameter(Mandatory = $true)][string]$DistDir,
        [Parameter(Mandatory = $true)][string]$OutputDir
    )
    return ($Text `
        -replace '(?m)^#define AppVersion\s+"[^"]*"', "#define AppVersion `"$AppVersion`"" `
        -replace '(?m)^#define DistDir\s+"[^"]*"',   "#define DistDir `"$DistDir`"" `
        -replace '(?m)^OutputDir=.*',                 "OutputDir=`"$OutputDir`"")
}