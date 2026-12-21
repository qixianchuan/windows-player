# fetch-libass-runtime.ps1 — 重建 third_party/libass 的完整运行时（R25 特效字幕）
#
# 为什么需要这个脚本：libass 是 MSYS2(mingw64) 构建，静态导入 fontconfig / freetype /
# harfbuzz / fribidi / glib / iconv / unibreak 等 30+ 个 DLL。Windows 在进程启动时就要
# 解析完整个导入链，缺任何一个都**直接启动失败**，而且只报"找不到指定模块"，不说是哪一个。
# 跨快照混用不同来源的 DLL 也不行（freetype ↔ harfbuzz 互相依赖，版本不齐就双双加载失败）。
#
# 脚本做三件事：
#   1) 从 MSYS2 镜像取**同一快照**的核心包 + 叶子依赖，解出 mingw64/bin/*.dll
#   2) 用 pefile 递归解析导入表，报告"缺失的非系统依赖"（应为 0）
#   3) 从 libass-9.dll 的导出表重建 MSVC 导入库 ass.lib
#      （.def 首行必须写 LIBRARY libass-9.dll，否则 lib.exe 会按 def 文件名推测出 ass.dll，
#        而 bin/ 里根本没有 ass.dll —— 半成品就是踩在这个坑上，exe 启动即 127）
#
# 用法：powershell -ExecutionPolicy Bypass -File scripts/fetch-libass-runtime.ps1
# 前置：可访问 MSYS2 镜像；有 python3 + pefile；有 MSVC 的 lib.exe
#
# 产物：third_party/libass/{include/ass/*.h, lib/ass.{def,lib}, bin/*.dll}
# 注意：third_party/ 被 .gitignore 忽略，这些二进制不入库，需要时用本脚本重建。

[CmdletBinding()]
param(
    # 第八轮 review：补 param 块。fetch-deps.ps1 一直在传 -DestDir，而本脚本原先没有 param，
    # PowerShell 对无 param 脚本的 -XXX 参数是**静默丢弃**（实测 exit 0 但参数无效）。
    [string]$DestDir = ''
)

$ErrorActionPreference = 'Stop'

$Mirror  = 'https://mirrors.tuna.tsinghua.edu.cn/msys2/mingw/mingw64'
$Root    = Split-Path -Parent $PSScriptRoot          # 仓库根
$Libass  = if ($DestDir) { $DestDir } else { Join-Path $Root 'third_party\libass' }
$Stage   = Join-Path $Root 'build\libass-stage'

# 第八轮 review：最终安装目录必须先建。原实现只建了 $Stage 下的三个目录，而
#   · "$Libass\lib\ass.def"（python 写）
#   · lib.exe /out:"$Libass\lib\ass.lib"
#   · Copy-Item "...\*.dll" "$Libass\bin\"
#   · Copy-Item $h "...\include\ass\"
# 全部指向从未创建的目录 → 3/3 步必崩（实测 "未能找到路径…的一部分" /
# "The directory name is invalid"）。仓库里现有 third_party/libass 是历史产物，
# 所以这个问题在干净机器/CI 上才会暴露。
foreach ($d in @("$Libass\lib", "$Libass\bin", "$Libass\include\ass")) {
    if (-not (Test-Path $d)) { New-Item -ItemType Directory -Path $d -Force | Out-Null }
}

# 核心包（必须与 libass 同快照）
$CorePackages = @(
    'libass', 'fontconfig', 'freetype', 'fribidi', 'harfbuzz'
)
# 叶子依赖（libass 导入链上的传递依赖）
$LeafPackages = @(
    'zlib', 'bzip2', 'libpng', 'brotli', 'expat', 'gettext-runtime', 'libiconv',
    'graphite2', 'libunibreak', 'glib2', 'pcre2', 'libffi'
)

function Get-MsysPackageName([string]$Name) {
    # 抓取目录列表，取该包最新版本的完整文件名
    $list = Invoke-WebRequest -UseBasicParsing "$Mirror/" | Select-Object -ExpandProperty Content
    $pat  = "mingw-w64-x86_64-$([regex]::Escape($Name))-[0-9][^`"<]*\.pkg\.tar\.zst"
    $hits = [regex]::Matches($list, $pat) | ForEach-Object { $_.Value } | Sort-Object -Unique
    if (-not $hits) { throw "找不到包：mingw-w64-x86_64-$Name" }
    return $hits[-1]
}

Write-Host "== 1/3 拉取 MSYS2 包（统一快照）==" -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path "$Stage\pkgs", "$Stage\x", "$Stage\bin" | Out-Null
foreach ($name in ($CorePackages + $LeafPackages)) {
    $file = Get-MsysPackageName $name
    $dest = Join-Path "$Stage\pkgs" $file
    if (-not (Test-Path $dest)) {
        Write-Host "  下载 $file"
        Invoke-WebRequest -UseBasicParsing -Uri "$Mirror/$file" -OutFile $dest
    }
    # .pkg.tar.zst 用 Windows 自带 bsdtar 解（它认 zstd）
    & "$env:SystemRoot\System32\tar.exe" -xf $dest -C "$Stage\x\$file"
}

Write-Host "== 2/3 汇总 DLL 并校验依赖闭环 ==" -ForegroundColor Cyan
Get-ChildItem -Path "$Stage\x" -Recurse -Filter *.dll |
    Where-Object { $_.FullName -match 'mingw64\\bin\\' } |
    ForEach-Object { Copy-Item $_.FullName "$Stage\bin\" -Force }

$pyCheck = @'
import pefile, os, sys, glob
d = sys.argv[1]
have = {os.path.basename(p).lower() for p in glob.glob(os.path.join(d, "*.dll"))}
sysdir = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32")
system = {f.lower() for f in os.listdir(sysdir)} if os.path.isdir(sysdir) else set()
seen, missing, q = set(), {}, ["libass-9.dll"]
while q:
    n = q.pop()
    if n in seen or n not in have: continue
    seen.add(n)
    pe = pefile.PE(os.path.join(d, n), fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"],
                                           pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT"]])
    for attr in ("DIRECTORY_ENTRY_IMPORT", "DIRECTORY_ENTRY_DELAY_IMPORT"):
        for e in getattr(pe, attr, []) or []:
            if not e.dll: continue
            dl = e.dll.decode().lower()
            if dl in have: q.append(dl)
            elif dl not in system: missing.setdefault(dl, set()).add(n)
    pe.close()
print("缺失的非系统依赖:", dict(missing) if missing else "无")
sys.exit(1 if missing else 0)
'@
$pyCheck | Out-File -Encoding utf8 "$Stage\check.py"
python "$Stage\check.py" "$Stage\bin"
if ($LASTEXITCODE -ne 0) { throw "依赖链未闭环，见上面的缺失列表" }

Write-Host "== 3/3 重建导入库 ass.lib ==" -ForegroundColor Cyan
$pyDef = @'
import pefile, sys
dll, out = sys.argv[1], sys.argv[2]
pe = pefile.PE(dll)
names = sorted({e.name.decode() for e in pe.DIRECTORY_ENTRY_EXPORT.symbols if e.name})
import os
with open(out, "w", newline="\n") as f:
    f.write("LIBRARY libass-9.dll\nEXPORTS\n")
    for n in names: f.write(n + "\n")
print(f"导出符号 {len(names)} 个 -> {out}")
'@
$pyDef | Out-File -Encoding utf8 "$Stage\def.py"
python "$Stage\def.py" "$Stage\bin\libass-9.dll" "$Libass\lib\ass.def"

$libExe = Get-ChildItem "C:\Program Files*\Microsoft Visual Studio\2022\*\VC\Tools\MSVC\*\bin\Hostx64\x64\lib.exe" |
          Select-Object -First 1 -ExpandProperty FullName
if (-not $libExe) { throw "找不到 MSVC 的 lib.exe" }
# MSYS_NO_PATHCONV：Git Bash 下 /nologo 会被当成路径改写
$env:MSYS_NO_PATHCONV = '1'
& $libExe /nologo "/def:$Libass\lib\ass.def" /machine:x64 "/out:$Libass\lib\ass.lib"

Write-Host "== 安装到 third_party/libass ==" -ForegroundColor Cyan
Copy-Item "$Stage\bin\*.dll" "$Libass\bin\" -Force
# 头文件用同快照的 0.17.5（与 DLL 完全匹配）
$hdr = Get-ChildItem "$Stage\x" -Recurse -Filter ass*.h | Where-Object { $_.FullName -match 'include\\ass\\' }
foreach ($h in $hdr) { Copy-Item $h.FullName "$Libass\include\ass\" -Force }

Write-Host "完成。DLL 数：$((Get-ChildItem "$Libass\bin\*.dll").Count)" -ForegroundColor Green
Write-Host "构建前记得剔除代理变量：env -u https_proxy -u http_proxy -u all_proxy cmake --build build ..."
