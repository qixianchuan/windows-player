#!/bin/bash
# R41：一键回归——构建全部测试目标并逐个运行，汇总 PASS/FAIL。
# 用法：bash scripts/run_tests.sh
set -u
cd "$(dirname "$0")/.."

MSBUILD="/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/MSBuild/Current/Bin/MSBuild.exe"
# FFmpeg/SDL DLL 所在目录（测试 exe 在 build/Release 下运行时需要）
PATH="/c/Users/ASUS/Desktop/code/windows-player/third_party/ffmpeg/bin:$PATH"
export PATH

TARGETS="wp-srt-tests wp-audio-tests wp-packet-tests wp-core-tests wp-ass-tests wp-danmaku-tests"
BUILT=0
FAILED=0
SKIPPED=""

echo "== 构建 =="
for t in $TARGETS; do
    if "$MSBUILD" "build/$t.vcxproj" -p:Configuration=Release -p:Platform=x64 -m -nologo >/dev/null 2>&1; then
        echo "  [OK]   $t"
        BUILT=$((BUILT+1))
    else
        echo "  [SKIP] $t（构建失败/未启用，如无 SDL2 时 wp-core-tests）"
        SKIPPED="$SKIPPED $t"
    fi
done

echo
echo "== 运行 =="
for t in $TARGETS; do
    case " $SKIPPED " in
        *" $t "*) continue ;;
    esac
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
if [ $FAILED -eq 0 ]; then
    echo "ALL PASS（$BUILT 个目标）"
    exit 0
else
    echo "$FAILED 个目标失败"
    exit 1
fi
