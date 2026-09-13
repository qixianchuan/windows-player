# crashdetail.ps1 - full latest crash event for player-app
Get-WinEvent -FilterHashtable @{LogName='Application'; Id=1000} -MaxEvents 30 -ErrorAction SilentlyContinue |
  Where-Object { $_.Message -match 'player-app' } |
  Select-Object -First 2 |
  ForEach-Object {
    Write-Host ("TIME: " + $_.TimeCreated)
    $_.Message -split "`r?`n" | Select-Object -First 14
    Write-Host '==================='
  }
