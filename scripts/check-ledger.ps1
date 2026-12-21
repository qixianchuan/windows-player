# check-ledger.ps1 — 文档台账一致性守卫（R91 起；2026-12-21 扩到 7 项）
#
# 由来：第八轮 review 之后的"口径对齐"是人工做的——README 停在第五轮、CHANGELOG 的
# 第七轮 review 标题混装批次 1/2/R90/第六轮 review、REVIEW-R8 的 P2/P3 计数与提交信息差 2 条、PACKAGING
# 还写着"6 个测试套件"。这些不影响编译，却让"最新状态"失真，而且每轮都要重查一遍。
# 本脚本把它们变成可执行判据，由 ci-check 的 check 阶段调用（秒级、零依赖）。
#
# 判据：
#   1. 所有 .md 的相对链接可达
#   2. README 的版本号 = CMakeLists 的 project(VERSION)
#   3. README 覆盖 docs/REVIEW-R*.md 的每一份（最新一轮不能漏）
#   4. 当前态文档里的"测试套件数" = CMake 的 wp-*-tests 目标数
#   5. 每份 REVIEW 的表格编号在本小节内连续、不重复
#   6. PLAN 的工作轮标题（### R<N> —）不撞号
#   7. OPEN-ITEMS 的编号连续、状态词合法、"标题条数 = 表格行数"（2026-12-21 追加）
#
# 口径全文见 docs/PLAN.md §7「轮次索引与台账口径」。
#
# 退出码：0 全通过；1 有偏差

[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$issues = @()

function Ok([string]$m)  { Write-Host "  [OK] $m" -ForegroundColor Green }
function Bad([string]$m) { Write-Host "  [X] $m" -ForegroundColor Red; $script:issues += $m }

Write-Host "=== check-ledger（文档台账） ===" -ForegroundColor Cyan

# ---- 1. Markdown 相对链接 ----
$mdFiles = @(Get-ChildItem -Path $root -Recurse -Filter *.md -File |
    Where-Object { $_.FullName -notmatch '\\(build|dist|third_party|\.git)\\' })
$broken = @()
foreach ($f in $mdFiles) {
    $text = [System.IO.File]::ReadAllText($f.FullName)
    foreach ($m in [regex]::Matches($text, '\]\(([^)]+)\)')) {
        $target = $m.Groups[1].Value.Trim()
        if ($target -match '^(https?:|mailto:|#)') { continue }
        $target = ($target -split '#')[0]
        if ([string]::IsNullOrWhiteSpace($target)) { continue }
        $target = [uri]::UnescapeDataString($target)
        $full = Join-Path $f.DirectoryName $target
        if (-not (Test-Path -LiteralPath $full)) { $broken += "$($f.Name) -> $target" }
    }
}
if ($broken.Count -eq 0) { Ok "$($mdFiles.Count) 份 Markdown 相对链接全部可达" }
else { foreach ($b in $broken) { Bad "坏链：$b" } }

# ---- 2. 版本单一真值源 ----
$cmakePath = Join-Path $root "CMakeLists.txt"
$cmakeText = [System.IO.File]::ReadAllText($cmakePath)
$version = $null
if ($cmakeText -match 'project\s*\(\s*windows-player\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)') {
    $version = $Matches[1]
}
$readmePath = Join-Path $root "README.md"
$readmeText = [System.IO.File]::ReadAllText($readmePath)
if (-not $version) {
    Bad "CMakeLists 未找到 project(windows-player VERSION x.y.z)"
} elseif ($readmeText -match '当前版本\s*([0-9]+\.[0-9]+\.[0-9]+)') {
    if ($Matches[1] -eq $version) { Ok "README 版本 = CMake $version" }
    else { Bad "README 版本 $($Matches[1]) ≠ CMake $version" }
} else {
    Bad "README 未写『当前版本 x.y.z』"
}

# ---- 2b. 打包文档的产物示例版本 ----
$pkgPath = Join-Path $root "docs\PACKAGING.md"
if (Test-Path -LiteralPath $pkgPath) {
    $pkgText = [System.IO.File]::ReadAllText($pkgPath)
    $stale = @()
    foreach ($m in [regex]::Matches($pkgText, 'windows-player-(\d+\.\d+\.\d+)-')) {
        if ($m.Groups[1].Value -ne $version) { $stale += $m.Value }
    }
    foreach ($m in [regex]::Matches($pkgText, '(?m)^\s*版本[:：]\s*(\d+\.\d+\.\d+)')) {
        if ($m.Groups[1].Value -ne $version) { $stale += "版本: $($m.Groups[1].Value)" }
    }
    if ($stale.Count -eq 0) { Ok "PACKAGING 产物示例版本 = $version" }
    else { Bad "PACKAGING 示例版本落后：$(($stale | Sort-Object -Unique) -join ', ')" }
}

# ---- 3. README 覆盖每一份 REVIEW ----
$docsDir = Join-Path $root "docs"
$reviews = @(Get-ChildItem -Path $docsDir -Filter "REVIEW-R*.md" -File |
    Where-Object { $_.Name -match '^REVIEW-R(\d+)\.md$' } |
    Sort-Object { [int]([regex]::Match($_.Name, '\d+').Value) })
$missing = @()
foreach ($r in $reviews) {
    if ($readmeText -notmatch [regex]::Escape($r.Name)) { $missing += $r.Name }
}
if ($missing.Count -eq 0) {
    Ok "README 覆盖 $($reviews.Count) 份 REVIEW（最新 $($reviews[-1].Name)）"
} else {
    Bad "README 缺 REVIEW 链接：$($missing -join ', ')"
}

# ---- 4. 测试套件数 ----
$targets = @([regex]::Matches($cmakeText, 'add_executable\(\s*(wp-[a-z]+-tests)') |
    ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
$suiteCount = $targets.Count
$currentDocs = @("README.md", "docs\PACKAGING.md", "scripts\ci-check.ps1")
$countBad = @()
foreach ($rel in $currentDocs) {
    $p = Join-Path $root $rel
    if (-not (Test-Path -LiteralPath $p)) { continue }
    $t = [System.IO.File]::ReadAllText($p)
    foreach ($m in [regex]::Matches($t, '(\d+)\s*(?:个|套)\s*(?:单元测试套件|测试套件|单元测试)')) {
        if ([int]$m.Groups[1].Value -ne $suiteCount) {
            $countBad += "$rel 写 $($m.Groups[1].Value)"
        }
    }
}
if ($countBad.Count -eq 0) {
    Ok "测试套件数 = $suiteCount（README / PACKAGING / ci-check 一致）"
} else {
    Bad "测试套件数应为 $suiteCount：$($countBad -join '；')"
}

# ---- 5. REVIEW 编号连续性（按 ### 小节） ----
$numBad = @()
foreach ($r in $reviews) {
    $text = [System.IO.File]::ReadAllText($r.FullName)
    $chunks = [regex]::Split($text, '(?m)^###\s+')
    for ($ci = 1; $ci -lt $chunks.Count; $ci++) {
        $chunk = $chunks[$ci]
        $title = ($chunk -split "`n")[0].Trim()
        $nums = @([regex]::Matches($chunk, '(?m)^\|\s*(\d+)\s*\|') |
            ForEach-Object { [int]$_.Groups[1].Value })
        if ($nums.Count -le 1) { continue }
        $sorted = @($nums | Sort-Object)
        $unique = @($sorted | Sort-Object -Unique)
        if ($unique.Count -ne $sorted.Count) {
            $numBad += "$($r.Name) [$title] 编号重复"
        }
        for ($i = 1; $i -lt $sorted.Count; $i++) {
            if ($sorted[$i] -ne $sorted[$i - 1] + 1) {
                $numBad += "$($r.Name) [$title] 编号断档 $($sorted[$i-1])→$($sorted[$i])"
            }
        }
    }
}
if ($numBad.Count -eq 0) {
    Ok "REVIEW 表格编号连续（$($reviews.Count) 份）"
} else {
    foreach ($b in $numBad) { Bad $b }
}

# ---- 6. PLAN 的工作轮标题不撞号 ----
# 由来：2026-12-18 的三个清偿 / 加固轮被编成 R9/R10/R11，与路线图的 R9~R11 撞号——
# 同一份 PLAN 里"R11"指两件事。口径：`R#` 是全局单序列、不复用（PLAN §7）。
$planText = [System.IO.File]::ReadAllText((Join-Path $root "docs\PLAN.md"))
$roundHeads = @([regex]::Matches($planText, '(?m)^###\s+R(\d+)\s+—') |
    ForEach-Object { [int]$_.Groups[1].Value })
$dupRounds = @($roundHeads | Group-Object | Where-Object { $_.Count -gt 1 } |
    ForEach-Object { "R$($_.Name)" })
if ($roundHeads.Count -eq 0) {
    Bad "PLAN.md 未找到任何 '### R<N> —' 工作轮标题"
} elseif ($dupRounds.Count -eq 0) {
    $maxRound = ($roundHeads | Measure-Object -Maximum).Maximum
    Ok "PLAN $($roundHeads.Count) 个工作轮标题不撞号（最大 R$maxRound）"
} else {
    Bad "PLAN.md 工作轮标题撞号：$($dupRounds -join '、')（R# 全局不复用，见 PLAN §7）"
}

# ---- 7. OPEN-ITEMS：编号 / 状态词 / 标题条数 ----
# 挂账唯一来源。小节名只能是状态词（另允许"怎么读"这种说明段）；编号 O-NN 全文不重复、
# 小节内连续；标题写了"（N 条）"就必须等于该节表格行数——汇总数由条目行加总得出。
$openPath = Join-Path $root "docs\OPEN-ITEMS.md"
if (-not (Test-Path -LiteralPath $openPath)) {
    Bad "缺 docs\OPEN-ITEMS.md（挂账唯一来源）"
} else {
    if ($readmeText -match [regex]::Escape("OPEN-ITEMS.md")) { Ok "README 已链接 OPEN-ITEMS.md" }
    else { Bad "README 未链接 docs\OPEN-ITEMS.md" }
    $openText = [System.IO.File]::ReadAllText($openPath)
    $allowedHeads = @('未动', '部分', '已修·待实测', '观察', '已关闭', '发版', '怎么读')
    $sections = [regex]::Split($openText, '(?m)^##\s+')
    $allIds = @()
    $openBad = @()
    for ($si = 1; $si -lt $sections.Count; $si++) {
        $sec = $sections[$si]
        $title = ($sec -split "`n")[0].Trim()
        $name = ($title -replace '^[一二三四五六七八九十]+、', '') -replace '（.*$', ''
        if ($allowedHeads -notcontains $name) {
            $openBad += "未知小节（状态词只能是：$($allowedHeads -join ' / ')）：$title"
            continue
        }
        $ids = @([regex]::Matches($sec, '(?m)^\|\s*O-(\d+)\s*\|') |
            ForEach-Object { [int]$_.Groups[1].Value })
        $allIds += $ids
        if ($title -match '（(\d+)\s*条）') {
            $declared = [int]$Matches[1]
            if ($declared -ne $ids.Count) {
                $openBad += "[$title] 标题写 $declared 条，表格实际 $($ids.Count) 行"
            }
        }
        for ($k = 1; $k -lt $ids.Count; $k++) {
            if ($ids[$k] -ne $ids[$k - 1] + 1) {
                $openBad += "[$title] 编号断档 O-$($ids[$k - 1]) → O-$($ids[$k])"
            }
        }
    }
    $dupIds = @($allIds | Group-Object | Where-Object { $_.Count -gt 1 } |
        ForEach-Object { "O-$($_.Name)" })
    if ($dupIds.Count -gt 0) { $openBad += "编号重复：$($dupIds -join '、')" }
    if ($openBad.Count -eq 0) {
        Ok "OPEN-ITEMS $($allIds.Count) 个编号连续、状态词合法、标题条数 = 表格行数"
    } else {
        foreach ($b in $openBad) { Bad $b }
    }
}

Write-Host ""
if ($issues.Count -gt 0) {
    Write-Host "[X] 台账有 $($issues.Count) 处偏差" -ForegroundColor Red
    exit 1
}
Write-Host "[OK] 台账一致" -ForegroundColor Green
exit 0