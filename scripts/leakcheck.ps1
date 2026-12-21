# leakcheck.ps1 — open/close 泄漏体检 runner（R23 定型；原为 Temp 下的一次性脚本，2026-09-13 抢救入库）
#
# 做什么：用 WP_OPENCLOSE 反复 open/close（借 controller.open 内部"先 stop/close 上一个"
#         压 reopen 全路径），期间每 10s 采样工作集/句柄；先取 5 个基线样本再进循环段。
#         判据：**句柄首尾零增长**即判定无 FFmpeg/SDL 资源泄漏（见 docs\DEBUGGING.md §6）。
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File scripts\leakcheck.ps1 -Loops 200
#   powershell -ExecutionPolicy Bypass -File scripts\leakcheck.ps1 -Loops 2 -SecPerOpen 2   # 快速自检
#
# ⚠️ 长跑同样要走 WMI 脱离会话拉起（同 soak.ps1 头部说明）
param(
    [int]$Loops = 200,
    [double]$SecPerOpen = 3.5,       # 单次 open 的占用秒数，用来推算优雅退出的时刻
    [int]$MarginSec = 80,            # 退出余量
    [string]$Playlist = '',
    [string]$Exe = '',
    [string]$OutDir = $env:TEMP,
    [string]$Tag = 'leak'
)
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot

if (-not $Exe) { $Exe = Join-Path $root 'build\Release\player-app.exe' }
if (-not (Test-Path $Exe)) {
    throw "找不到 exe: $Exe —— 先 cmake --build build --config Release --target player-app"
}
if (-not $Playlist) {
    $files = @('t1.mp4', 't2.mp4', 't3.mp4') |
        ForEach-Object { Join-Path $root "third_party\testmedia\$_" } |
        Where-Object { Test-Path $_ }
    if ($files.Count -eq 0) { throw "没有可播的测试片，请用 -Playlist a.mp4,b.mp4,c.mp4" }
    $Playlist = ($files -join ',') -replace '\\', '/'
}

$env:WP_OPENCLOSE = "$Loops"
$env:WP_QUIT_AFTER = "$([int]($Loops * $SecPerOpen + $MarginSec))"
$env:WP_PLAYLIST = $Playlist
$env:PATH = (Split-Path -Parent $Exe) + ';' + $env:PATH

$log = Join-Path $OutDir "$Tag.log"
$csv = Join-Path $OutDir "${Tag}_mem.csv"
$done = Join-Path $OutDir "${Tag}_done.txt"

try {
    $p = Start-Process -FilePath $Exe -WorkingDirectory $root -RedirectStandardError $log -PassThru -ErrorAction Stop
} catch {
    throw ("Start-Process 失败：" + $_.Exception.Message + "`n" +
           "常见原因：进程环境里存在大小写重名的变量（Path/PATH、HTTP_PROXY/http_proxy）。" +
           "Start-Process 内部用大小写敏感表装载 env，遇到重名会抛『已添加项』。清理重名后重试。")
}
if (-not $p) { throw "Start-Process 未返回进程对象：$Exe" }
"t_epoch,phase,ws_mb,handles" | Out-File -Encoding ascii $csv
Write-Host "[leak] 启动 pid=$($p.Id) open/close=$Loops 次 WP_QUIT_AFTER=$($env:WP_QUIT_AFTER)s -> $csv"

# 基线：循环真正转起来前采 5 个样本（循环约 2s 后开始）
for ($i = 0; $i -lt 5; $i++) {
    Start-Sleep -Seconds 1
    $p.Refresh()
    if (-not $p.HasExited) {
        '{0},base,{1},{2}' -f [int][double]::Parse((Get-Date -UFormat %s)), `
            [math]::Round($p.WorkingSet64 / 1MB, 1), $p.HandleCount |
            Out-File -Append -Encoding ascii $csv
    }
}

while (-not $p.HasExited) {
    Start-Sleep -Seconds 10
    $p.Refresh()
    if (-not $p.HasExited) {
        '{0},run,{1},{2}' -f [int][double]::Parse((Get-Date -UFormat %s)), `
            [math]::Round($p.WorkingSet64 / 1MB, 1), $p.HandleCount |
            Out-File -Append -Encoding ascii $csv
    }
}
"EXITCODE $($p.ExitCode)" | Out-File -Encoding ascii $done
Write-Host "[leak] 结束: exit=$($p.ExitCode)  (log=$log csv=$csv)"

# 第八轮 review：与 soak.ps1 同问题——原实现不判退出码、不判样本数，崩溃退出也 exit 0。
# 本脚本自称的判据是"句柄首尾零增长"，而样本只有 1 个时它同样"成立"。
$rows = 0
if (Test-Path $csv) {
    $rows = @(Get-Content $csv | Select-Object -Skip 1 | Where-Object { $_.Trim() -ne "" }).Count
}
if ($p.ExitCode -ne 0) {
    Write-Host "[leak] 失败：被测进程异常退出（exit=$($p.ExitCode)），泄漏结论无效" -ForegroundColor Red
    exit 1
}
if ($rows -lt 2) {
    Write-Host "[leak] 失败：只采到 $rows 个样本，无法比较首尾（进程没活到采样）" -ForegroundColor Red
    exit 1
}
exit 0
