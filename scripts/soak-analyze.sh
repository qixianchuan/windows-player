#!/bin/bash
# soak-analyze.sh — 从 runner 的 stderr 日志 + 采样 CSV 出稳定性判据
# （R23 定型；原为 /tmp 下的一次性脚本，2026-09-13 抢救入库并修了下述 bug）
#
# 用法：
#   bash scripts/soak-analyze.sh [stderr日志] [采样CSV]
#   默认读临时目录下 R23 那次的产物；换成 soak.ps1 / leakcheck.ps1 的 -OutDir 输出即可复用。
#
# 注：自动识别 3 列（soak: t,ws,handles）与 4 列（leak: t,phase,ws,handles）两种 CSV。
# 判据口径见 docs/DEBUGGING.md §5/§6，结论样例见 docs/SOAK-R23.md。
# 默认产物目录从环境派生，不写死任何本机路径：
#   $TEMP（Git Bash / Windows）→ $TMPDIR → $HOME
SOAK_DIR="${TEMP:-${TMPDIR:-$HOME}}"
SOAK_DIR="${SOAK_DIR//\\//}"   # C:\... → C:/...，Git Bash 下可直接使用
LOG="${1:-$SOAK_DIR/soak_r23.log}"
CSV="${2:-$SOAK_DIR/soak_r23_mem.csv}"

[ -f "$LOG" ] || { echo "找不到日志: $LOG"; exit 1; }
[ -f "$CSV" ] || { echo "找不到 CSV: $CSV"; exit 1; }

# CSV 列数自适应：soak=t,ws,handles / leak=t,phase,ws,handles
NFIELD=$(head -1 "$CSV" | awk -F, '{print NF}')
if [ "$NFIELD" -ge 4 ]; then WS=3; HD=4; else WS=2; HD=3; fi

echo "== 稳定性分析 =="
echo "日志: $LOG"
echo "CSV : $CSV  (${NFIELD} 列, 工作集=第${WS}列 句柄=第${HD}列)"
echo ""
echo "-- EOF 换片次数 --"
grep -c "playlist\] EOF" "$LOG"
echo "-- 崩溃/异常（必须为 0）--"
grep -cE "crash\]|Segmentation" "$LOG"
echo "-- 跨线程 QML 警告条数（噪音，应为 0）--"
grep -c "Updates can only be scheduled" "$LOG"
echo ""
echo "-- drift 统计（[sync] 采样：avg / min / max / 样本数）--"
grep -o 'drift=[-0-9.]*' "$LOG" | cut -d= -f2 | awk '
  {s+=$1; n++; if (n==1||$1<mn) mn=$1; if (n==1||$1>mx) mx=$1}
  END { if (n) printf "avg=%.3f  min=%.3f  max=%.3f  n=%d\n", s/n, mn, mx, n; else print "(无 [sync] 行)" }'
echo "-- underruns 末值 / dropped 末值 --"
echo "underruns: $(grep -o 'underruns=[0-9]*' "$LOG" | tail -1 | cut -d= -f2)"
echo "dropped  : $(grep -o 'dropped=[0-9]*' "$LOG" | tail -1 | cut -d= -f2)"
echo "-- underruns 演化（每 ~50 个采样打印一次累计值）--"
grep -o "underruns=[0-9]*" "$LOG" | awk -F= 'NR%50==1 {print "  #"NR": "$2}'
echo ""
echo "-- 内存曲线（首/25%/50%/75%/末样本）--"
N=$(wc -l < "$CSV")
for pct in 2 25 50 75 100; do
  L=$(( N * pct / 100 ))
  [ "$L" -lt 2 ] && L=2
  echo "  pct${pct}%: $(sed -n "${L}p" "$CSV" | cut -d, -f2-)"
done
echo "-- 内存/句柄首尾增长（判据：句柄不增长、工作集后半段走平）--"
if [ "$NFIELD" -ge 4 ]; then
  # leakcheck 4 列（t,phase,ws,handles）：
  # 基线取 **run 段前 5 样本均值**（R23 报告口径）——base 段还在启动预热（句柄 1145→1854），
  # 拿它当基线会假报 +700 增长；末值取最后一个 run 样本。
  awk -F, -v ws="$WS" -v hd="$HD" '
    $2=="base" { next }
    $2=="run"  { n++; if (n<=5) { bw+=$ws; bh+=$hd; bn++ } ; lw=$ws; lh=$hd }
    END {
      if (bn) { bw/=bn; bh/=bn }
      printf "  基线(run 段前 5 均值, n=%d): %.1f MB / %.0f handles\n", bn, bw, bh
      printf "  末值(run 末样本)          : %.1f MB / %.0f handles   (Δ %+.1f MB / %+.0f)\n", lw, lh, lw-bw, lh-bh
    }' "$CSV"
else
  # soak 3 列（t,ws,handles）：首样本 → 末样本
  awk -F, -v ws="$WS" -v hd="$HD" '
    NR==2 { w0=$ws; h0=$hd }
    END   { printf "  首 %.1f -> 末 %.1f MB (%+.1f), 句柄 首 %d -> 末 %d (%+d)\n",
                  w0, $ws, $ws-w0, h0, $hd, $hd-h0 }' "$CSV"
fi
