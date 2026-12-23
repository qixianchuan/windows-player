#!/bin/bash
# R41：一键回归——构建全部测试目标并逐个运行，汇总 PASS/FAIL。
# 用法：bash scripts/run_tests.sh
#
# 第七轮 review 修掉三处"假绿"（原实现换台机器会输出 ALL PASS（0 个目标）并 exit 0）：
#   1) MSBUILD 曾写死 BuildTools 绝对路径、PATH 写死作者机器的仓库位置
#      → 任何非作者机器每个 target 都落到 else 分支，一个都没编译
#   2) 构建失败只记 SKIP、不计入退出码 → 测试代码编译不过也照样绿
#   3) BUILT==0（一个都没建成）仍走成功分支
set -u
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

if [ ! -d build ]; then
    echo "build/ 不存在：先执行 cmake -S . -B build -G \"Visual Studio 17 2022\""
    exit 1
fi

# FFmpeg DLL：测试 exe 运行期需要（用仓库自带的，不依赖机器环境变量）
PATH="$ROOT/third_party/ffmpeg/bin:$PATH"
export PATH

TARGETS="wp-srt-tests wp-audio-tests wp-packet-tests wp-core-tests wp-ass-tests wp-danmaku-tests wp-tempo-tests wp-color-tests wp-timeline-tests wp-process-tests wp-bridge-tests wp-clip-tests"
BUILT=0
FAILED=0
BUILDFAIL=0

echo "== 构建 =="
BUILD_LOG="${TMPDIR:-/tmp}/wp-run-tests-build.log"
for t in $TARGETS; do
    if cmake --build build --config Release --target "$t" >"$BUILD_LOG" 2>&1; then
        echo "  [OK]   $t"
        BUILT=$((BUILT+1))
    else
        # 构建失败必须计入退出码：它是"测试代码写坏了"，不是"环境缺依赖"。
        # 同时把日志尾巴打出来——只看一行 [BUILD-FAIL] 无法排查（曾因文件锁偶发失败）
        echo "  [BUILD-FAIL] $t"
        tail -12 "$BUILD_LOG" | sed 's/^/         /'
        BUILDFAIL=$((BUILDFAIL+1))
    fi
done

echo
echo "== 运行 =="
for t in $TARGETS; do
    [ -f "build/Release/$t.exe" ] || continue
    out=$(cd build/Release && timeout 60 "./$t.exe" 2>&1)
    rc=$?
    if [ $rc -eq 0 ]; then
        echo "  [PASS] $t"
    else
        echo "  [FAIL] $t (exit=$rc)"
        echo "$out" | sed 's/^/         /' | tail -8
        FAILED=$((FAILED+1))
    fi
done

echo
if [ $BUILDFAIL -gt 0 ] || [ $FAILED -gt 0 ]; then
    echo "失败：$FAILED 个运行失败，$BUILDFAIL 个构建失败"
    exit 1
fi
if [ $BUILT -eq 0 ]; then
    echo "一个测试目标都没构建成功（检查 build/ 的 CMake 配置与依赖）"
    exit 1
fi
echo "ALL PASS（$BUILT 个目标）"
exit 0
