# install-hooks.ps1 — 安装 / 卸载版本化的 git hooks
#
# 为什么需要它：.git/hooks/ 不受版本控制，新克隆或换机器就失效。所以 hook
# 放在仓库内的 .githooks/（随代码走），再用 git config core.hooksPath 指向它。
# 这样每个人 clone 一次就自动拥有同一套门禁 —— 不依赖谁记得手工配。
#
# 用法:
#   powershell -ExecutionPolicy Bypass -File scripts\install-hooks.ps1            # 安装
#   powershell -ExecutionPolicy Bypass -File scripts\install-hooks.ps1 -Uninstall # 卸载
#   powershell -ExecutionPolicy Bypass -File scripts\install-hooks.ps1 -Status    # 查看状态
#
# 装完：每次 git commit 自动跑 scripts\ci-check.ps1 -Fast（约 1 分钟）
# 跳过单次：git commit --no-verify

[CmdletBinding()]
param(
    [switch]$Uninstall,
    [switch]$Status
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$hooksDir = Join-Path $root '.githooks'
$hookFile = Join-Path $hooksDir 'pre-commit'

function Info { param($m) Write-Host "  $m" -ForegroundColor Gray }
function Ok   { param($m) Write-Host "  [OK] $m" -ForegroundColor Green }
function Bad  { param($m) Write-Host "  [X]  $m" -ForegroundColor Red }
function Warn { param($m) Write-Host "  [--] $m" -ForegroundColor Yellow }

Write-Host "=== install-hooks ===" -ForegroundColor Cyan

# ---------------------------------------------------------------- 状态
if ($Status) {
    $cur = git config --get core.hooksPath 2>$null
    if (-not $cur) {
        Write-Host "  当前: 未安装（core.hooksPath 未设置，用默认 .git/hooks）" -ForegroundColor Yellow
    } elseif ($cur -eq '.githooks') {
        Write-Host "  当前: 已安装 ✓" -ForegroundColor Green
        Info "钩子文件: .githooks/pre-commit $(if (Test-Path $hookFile) {'(存在)'} else {'(缺失!)'})"
    } else {
        Write-Host "  当前: 指向自定义路径 '$cur'（非本项目配置）" -ForegroundColor Yellow
    }
    exit 0
}

# ---------------------------------------------------------------- 卸载
if ($Uninstall) {
    $cur = git config --get core.hooksPath 2>$null
    if ($cur -eq '.githooks') {
        git config --unset core.hooksPath
        Ok "已卸载（core.hooksPath 已清除）"
        Info ".githooks/ 目录保留在仓库里 —— 它是代码，重新安装随时:"
        Info "  scripts\install-hooks.ps1"
    } elseif (-not $cur) {
        Info "本来就未安装"
    } else {
        Warn "core.hooksPath 当前是 '$cur'，不是本项目配的，未做改动"
    }
    exit 0
}

# ---------------------------------------------------------------- 安装
if (-not (Test-Path $hookFile)) {
    Bad "找不到 .githooks\pre-commit —— 仓库可能不完整（请 git pull）"
    exit 1
}

# Git for Windows 通过 sh 执行 .githooks 里的脚本。文件必须是 LF 换行 ——
# CRLF 会让 sh 在 shebang 后看到 \r 而报 "bad interpreter"。
# 这里顺手自愈：检测到 CRLF 就就地转成 LF。
$raw = [System.IO.File]::ReadAllBytes($hookFile)
$crlf = 0
for ($i = 0; $i -lt $raw.Length - 1; $i++) {
    if ($raw[$i] -eq 13 -and $raw[$i + 1] -eq 10) { $crlf++ }
}
if ($crlf -gt 0) {
    $text = [System.IO.File]::ReadAllText($hookFile, [System.Text.Encoding]::UTF8)
    $text = $text -replace "`r`n", "`n"
    [System.IO.File]::WriteAllText($hookFile, $text, (New-Object System.Text.UTF8Encoding($false)))
    Ok "已把 pre-commit 的 $crlf 处 CRLF 转成 LF（否则 sh 无法执行）"
}

# 检查是否已有别的 hooksPath —— 覆盖别人（或你自己）的配置要先说一声
$cur = git config --get core.hooksPath 2>$null
if ($cur -and $cur -ne '.githooks') {
    Warn "core.hooksPath 当前指向 '$cur'，将被本项目的 '.githooks' 覆盖"
    Warn "如需还原：git config core.hooksPath '$cur'"
}

git config core.hooksPath '.githooks'
if ($LASTEXITCODE -ne 0) { Bad "git config 失败"; exit 1 }
Ok "core.hooksPath = .githooks"

# Windows 上 sh 能否执行该文件：不可执行位在 NTFS 上不生效，但 Git Bash
# 会自行调 sh 读取，所以只要换行对就够。这里做一次真实存在性验证。
if (Get-Command sh -EA SilentlyContinue) {
    Info "检测到 sh，可执行验证通过"
} else {
    Warn "PATH 里没有 sh（Git for Windows 未在 PATH）；hook 仍会由 git 自身调用"
}

Write-Host ""
Write-Host "=== 已安装 ===" -ForegroundColor Green
Write-Host "  每次 git commit 会自动跑 scripts\ci-check.ps1 -Fast（约 1 分钟）" -ForegroundColor Gray
Write-Host ""
Write-Host "  试一下：" -ForegroundColor Cyan
Write-Host "    git commit --allow-empty -m 'test hook'" -ForegroundColor Gray
Write-Host ""
Write-Host "  单次跳过：git commit --no-verify" -ForegroundColor Gray
Write-Host "  完全卸载：scripts\install-hooks.ps1 -Uninstall" -ForegroundColor Gray
Write-Host ""
exit 0