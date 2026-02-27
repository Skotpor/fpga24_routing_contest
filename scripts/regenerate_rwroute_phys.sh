#!/usr/bin/env bash
# regenerate_rwroute_phys.sh — 重新生成 RWRoute .phys 文件
# .phys 是确定性的，只需每电路跑 1 次
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIND_CORE=4
OUT_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/rwroute"

JAVA_CP=$(cat "$ROOT/java-classpath-main.txt")
JAVA_OPTS="-Xmx16g -Xms4g"
RUN_PREFIX="taskset -c $BIND_CORE"

CIRCUITS=(
  logicnets_jscl ispd16_example2 boom_med_pb corescore_500_pb
  corescore_500 finn_radioml corundum_25g mlcad_d181_lefttwo3rds
  rosetta_fd vtr_lu64peeng vtr_mcml koios_dla_like_large boom_soc
)

echo "==============================="
echo "  RWRoute .phys 补全 (${#CIRCUITS[@]} circuits)"
echo "==============================="

for circ in "${CIRCUITS[@]}"; do
  UNROUTED="$ROOT/${circ}_unrouted.phys"
  PHYS="$OUT_DIR/${circ}_rwroute.phys"

  if [[ -f "$PHYS" ]]; then
    echo "[SKIP] $circ — .phys already exists"
    continue
  fi

  if [[ ! -f "$UNROUTED" ]]; then
    echo "[SKIP] $circ — unrouted not found"
    continue
  fi

  echo "[RUN] $circ ..."
  sync; echo 3 > /proc/sys/vm/drop_caches 2>/dev/null || true

  START=$(date +%s)
  $RUN_PREFIX java $JAVA_OPTS -cp "$JAVA_CP" \
    com.xilinx.fpga24_routing_contest.PartialRouterPhysNetlist \
    "$UNROUTED" "$PHYS" \
    2>&1 | tail -3
  END=$(date +%s)
  echo "  done (${circ}) $((END-START))s"

  # 删除本次运行可能产生的多余文件（只保留 .phys）
  sleep 2
done

echo ""
echo "==============================="
echo "  完成! .phys files:"
ls -lh "$OUT_DIR"/*.phys 2>/dev/null || echo "  (none)"
echo "==============================="
