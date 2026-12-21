# crashinfo.ps1 - query Application event log for player-app crashes
#
# 第八轮 review: 本文件原先是 UTF-8 无 BOM + 中文正则字面量。PS 5.1 对无 BOM 脚本按本地码页
#     (简中 Windows = 936) 解码，中文正则会变成乱码、永远不命中 -> 一条摘要都不输出，
#     看起来像"没有崩溃"。实测：对真实日志行 "故障模块名称: avcodec-61.dll" 返回
#     NOMATCH；同一文件带 BOM 时 MATCH。改用 \u 转义（不依赖文件编码解析）并保留 ASCII 分支。
$pattern = '\u6545\u969c\u6a21\u5757|\u9519\u8bef\u6a21\u5757|faulting|Exception'
Get-WinEvent -FilterHashtable @{LogName='Application'; Id=1000} -MaxEvents 20 -ErrorAction SilentlyContinue |
  Where-Object { $_.Message -match 'player-app' } |
  ForEach-Object {
    $lines = $_.Message -split "`r?`n"
    $lines | Where-Object { $_ -match $pattern } | Select-Object -First 4
    Write-Host '---'
  } | Select-Object -First 20
