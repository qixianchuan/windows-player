# crashinfo.ps1 - query Application event log for player-app crashes
Get-WinEvent -FilterHashtable @{LogName='Application'; Id=1000} -MaxEvents 20 -ErrorAction SilentlyContinue |
  Where-Object { $_.Message -match 'player-app' } |
  ForEach-Object {
    $lines = $_.Message -split "`r?`n"
    $lines | Where-Object { $_ -match '故障模块|错误模块|faulting|Exception|异常' } | Select-Object -First 4
    Write-Host '---'
  } | Select-Object -First 20
