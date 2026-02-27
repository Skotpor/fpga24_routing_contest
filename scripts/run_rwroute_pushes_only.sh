#!/usr/bin/env bash
# run_rwroute_pushes_only.sh — 只跑 RWRoute 一次获取 pushes/pops/iters 数据
# pushes/pops/iters 是确定性的，不需要多次运行
#
# 用法: sudo bash scripts/run_rwroute_pushes_only.sh

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEVICE="xcvu3p.device"
BIND_CORE=4

OUT_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/rwroute_pushes"
mkdir -p "$OUT_DIR"

# Java classpath
JAVA_CP_FILE="$ROOT/java-classpath-main.txt"
if [[ -f "$JAVA_CP_FILE" ]]; then
  JAVA_CP=$(cat "$JAVA_CP_FILE")
else
  JAVA_CP="$(find "$ROOT" -name 'build' -type d -path '*/java/build')/classes/java/main:$(cat "$ROOT/java-classpath.txt" 2>/dev/null || echo '')"
fi
JAVA_OPTS="-Xmx16g -Xms4g"

# CPU 绑定 (可选)
RUN_PREFIX=""
if [[ -n "$BIND_CORE" ]]; then
  RUN_PREFIX="taskset -c $BIND_CORE"
fi

CIRCUITS=(
  logicnets_jscl
  ispd16_example2
  boom_med_pb
  corescore_500_pb
  corescore_500
  finn_radioml
  corundum_25g
  mlcad_d181_lefttwo3rds
  rosetta_fd
  vtr_lu64peeng
  vtr_mcml
  koios_dla_like_large
  boom_soc
)

RESULT_CSV="$OUT_DIR/rwroute_pushes.csv"
echo "circuit,total_pushes,total_pops,total_iterations" > "$RESULT_CSV"

echo "=============================================="
echo "  RWRoute Pushes 数据补全"
echo "  输出目录: $OUT_DIR"
echo "  电路数: ${#CIRCUITS[@]}"
echo "=============================================="
echo ""

for circ in "${CIRCUITS[@]}"; do
  UNROUTED="$ROOT/${circ}_unrouted.phys"
  PHYS="$OUT_DIR/${circ}_rwroute.phys"
  LOG="$OUT_DIR/${circ}_rwroute.log"

  if [[ ! -f "$UNROUTED" ]]; then
    echo "[SKIP] $circ: $UNROUTED not found"
    continue
  fi

  # 检查是否已有结果
  if [[ -f "$LOG" ]] && grep -q '\[rwroute\] total_pushes=' "$LOG" 2>/dev/null; then
    echo "[CACHED] $circ — 已有结果:"
    grep '\[rwroute\] total_pushes=' "$LOG"
    pushes=$(grep -oP '\[rwroute\] total_pushes=\K[0-9]+' "$LOG" | tail -1)
    pops=$(grep -oP '\[rwroute\].*total_pops=\K[0-9]+' "$LOG" | tail -1)
    iters=$(grep -oP '\[rwroute\].*total_iterations=\K[0-9]+' "$LOG" | tail -1)
    echo "$circ,$pushes,$pops,$iters" >> "$RESULT_CSV"
    continue
  fi

  echo "[RUN] $circ..."
  echo "  input: $UNROUTED"
  echo "  output: $PHYS"

  # Drop caches
  sync
  echo 3 > /proc/sys/vm/drop_caches 2>/dev/null || true

  # Run RWRoute
  START=$(date +%s)
  $RUN_PREFIX java $JAVA_OPTS -cp "$JAVA_CP" \
    com.xilinx.fpga24_routing_contest.PartialRouterPhysNetlist \
    "$UNROUTED" "$PHYS" \
    2>&1 | tee "$LOG" | tail -5
  END=$(date +%s)
  ELAPSED=$((END - START))
  echo "  elapsed: ${ELAPSED}s"

  # Extract results
  if grep -q '\[rwroute\] total_pushes=' "$LOG"; then
    pushes=$(grep -oP '\[rwroute\] total_pushes=\K[0-9]+' "$LOG" | tail -1)
    pops=$(grep -oP '\[rwroute\].*total_pops=\K[0-9]+' "$LOG" | tail -1)
    iters=$(grep -oP '\[rwroute\].*total_iterations=\K[0-9]+' "$LOG" | tail -1)
    echo "  pushes=$pushes pops=$pops iters=$iters"
    echo "$circ,$pushes,$pops,$iters" >> "$RESULT_CSV"
  else
    echo "  WARNING: [rwroute] total_pushes line NOT found in log! Patched RWRoute not built?"
    echo "$circ,0,0,0" >> "$RESULT_CSV"
  fi

  echo ""
done

echo "=============================================="
echo "  完成! 结果:"
echo "=============================================="
cat "$RESULT_CSV"
echo ""
echo "CSV: $RESULT_CSV"
