# soak.ps1 — 长跑稳定性验证 runner（R23 定型；原为 Temp 下的一次性脚本，2026-09-13 抢救入库）
#
# 做什么：循环播放 N 分钟 → 外部每 SampleSec 秒采样工作集/句柄到 CSV → 到点强杀 → 事后用
#         scripts\soak-analyze.sh 出判据（drift/underruns/内存句柄首尾）。
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File scripts\soak.ps1 -Minutes 60
#   powershell -ExecutionPolicy Bypass -File scripts\soak.ps1 -Minutes 1 -SampleSec 5   # 快速自检
#
# ⚠️ 长跑必须**脱离会话**拉起，否则 runner 会随终端/会话被回收（R23 实测 nohup/Start-Process
#    的子进程会被回收，必须走 WMI）：
#   Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{
#       CommandLine = 'powershell -ExecutionPolicy Bypass -File <repo>\scripts\soak.ps1 -Minutes 60' }
#
# 判据与报告格式见 docs\DEBUGGING.md §5、结果样例见 docs\SOAK-R23.md
param(
    [int]$Minutes = 60,
    [double]$Speed = 2.0,
    [int]$SampleSec = 10,
    [string]$Playlist = '',          # 逗号分隔，留空则用 third_party\testmedia 的 t1/t2/t3
    [string]$Exe = '',               # 留空则用 build\Release\player-app.exe
    [string]$OutDir = $env:TEMP,
    [string]$Tag = 'soak'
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

$env:WP_LOOP = '1'
$env:WP_SPEED = "$Speed"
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
"t_epoch,ws_mb,handles" | Out-File -Encoding ascii $csv
Write-Host "[soak] 启动 pid=$($p.Id) 时长=${Minutes}min 采样=${SampleSec}s -> $csv"

$deadline = (Get-Date).AddMinutes($Minutes)
while ((Get-Date) -lt $deadline -and -not $p.HasExited) {
    Start-Sleep -Seconds $SampleSec
    $p.Refresh()
    if (-not $p.HasExited) {
        '{0},{1},{2}' -f [int][double]::Parse((Get-Date -UFormat %s)), `
            [math]::Round($p.WorkingSet64 / 1MB, 1), $p.HandleCount |
            Out-File -Append -Encoding ascii $csv
    }
}
if (-not $p.HasExited) { $p.Kill(); $exit = 'killed_at_deadline' } else { $exit = "exited=$($p.ExitCode)" }
"DONE $exit" | Out-File -Encoding ascii $done
Write-Host "[soak] 结束: $exit  (log=$log csv=$csv)"

# 第八轮 review：原实现全文没有 exit 语句——被测 exe 秒崩（缺 DLL / QML 插件缺失 / 0xC0000374）
# 也只打一行 "结束: exited=..." 然后 exit 0，CSV 只有表头，看起来"跑完了、没增长"。
# 判据补两条：① 进程非正常退出 → 失败；② 采样点数 < 2 → 失败（没活到能对比的长度）。
$samples = 0
if (Test-Path $csv) {
    $samples = @(Get-Content $csv | Select-Object -Skip 1 | Where-Object { $_.Trim() -ne "" }).Count
}
if ($p.HasExited -and $p.ExitCode -ne 0) {
    Write-Host "[soak] 失败：被测进程异常退出（exit=$($p.ExitCode)），soak 结论无效" -ForegroundColor Red
    exit 1
}
if ($samples -lt 2) {
    Write-Host "[soak] 失败：只采到 $samples 个样本（进程没活下来或采样间隔过长），无法给出稳定性结论" -ForegroundColor Red
    exit 1
}
Write-Host "[soak] 完成：$samples 个样本"
exit 0
