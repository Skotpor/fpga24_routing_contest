#!/bin/bash
set -e

# Paths
CONTEST="/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/ETRoute_merge_ex"
ETROUTE="$CONTEST/routers/etroute_merge/build-release/etroute"
SUMMARY="$OUTDIR/sweep_v2b_summary.txt"
cd "$CONTEST"

CIRCUITS=(
  corescore_500
  corescore_500_pb
  ispd16_example2
  logicnets_jscl
  rosetta_fd
  finn_radioml
  boom_med_pb
  koios_dla_like_large
  vtr_lu64peeng
  corundum_25g
  vtr_mcml
  boom_soc
  mlcad_d181_lefttwo3rds
)

COMMON_ARGS="--pathfinder 1 --stats 1 --pf-max-iters 150 --pf-initial-pres-fac 0.5 --pf-pres-mult 2 --pf-hist-fac 1 --pf-wirelength-weight 0.8 --pf-bias-weight 1 --pf-use-uturn-nodes 1 --pf-fix-bounding-box 1 --pf-lut-pin-swap 1 --pf-filter-local-access 1"

# v2b: Conservative DBB params (margin_x=2, margin_y=5, relax=1, max_iter=8)
DBB_ARGS="--pf-dbb-enabled 1 --pf-dbb-margin-x 2 --pf-dbb-margin-y 5 --pf-dbb-relax-per-iter 1 --pf-dbb-max-active-iter 8 --pf-dbb-fanout-limit 64"

echo "=== DBB v2b Conservative Sweep ===" > "$SUMMARY"
echo "params: margin_x=2, margin_y=5, relax=1, max_iter=8" >> "$SUMMARY"
echo "" >> "$SUMMARY"
printf "%-25s %10s %10s %8s %12s %12s %8s %5s %5s\n" "circuit" "BL_core" "DBB_core" "ΔT(%)" "BL_wl" "DBB_wl" "ΔWL(%)" "BLit" "Dit" >> "$SUMMARY"
echo "-----------------------------------------------------------------------------------------------------------" >> "$SUMMARY"

for CIRC in "${CIRCUITS[@]}"; do
  echo "=== $CIRC ==="
  
  BL_LOG="$OUTDIR/${CIRC}_merge_baseline.log"
  DBB_LOG="$OUTDIR/${CIRC}_merge_dbb_v2b.log"
  
  # Baseline already exists from previous sweep
  if [ ! -f "$BL_LOG" ]; then
    echo "  ERROR: No baseline for $CIRC"
    continue
  fi
  
  # Run DBB v2b if not exists
  if [ ! -f "$DBB_LOG" ]; then
    echo "  Running DBB v2b..."
    $ETROUTE \
      --device xcvu3p.device \
      --in ${CIRC}_unrouted.phys \
      --out ${OUTDIR}/${CIRC}_merge_dbb_v2b.phys \
      $COMMON_ARGS \
      --pf-rwgraph ${RWGRAPH_DIR}/rwgraph_${CIRC}.bin \
      --pf-rwgraph-conns ${RWGRAPH_DIR}/rwgraph_${CIRC}_conns.csv \
      --pf-route-out ${OUTDIR}/${CIRC}_merge_dbb_v2b_route.csv \
      $DBB_ARGS \
      2>&1 | tee "$DBB_LOG" | grep -E "pf-core total|Total wirelength|pf done"
  else
    echo "  v2b exists, skipping."
  fi
  
  # Extract results  
  bl_core=$(grep "pf-core total_sec=" "$BL_LOG" | awk -F'=' '{print $2}')
  db_core=$(grep "pf-core total_sec=" "$DBB_LOG" | awk -F'=' '{print $2}')
  bl_wl=$(grep "Total wirelength:" "$BL_LOG" | awk -F': ' '{print $2}' | awk '{print $1}')
  db_wl=$(grep "Total wirelength:" "$DBB_LOG" | awk -F': ' '{print $2}' | awk '{print $1}')
  bl_it=$(grep "pf done" "$BL_LOG" | grep -oP 'iters=\K[0-9]+')
  db_it=$(grep "pf done" "$DBB_LOG" | grep -oP 'iters=\K[0-9]+')
  dt=$(echo "scale=1; ($db_core - $bl_core) * 100 / $bl_core" | bc)
  dwl=$(echo "scale=2; ($db_wl - $bl_wl) * 100 / $bl_wl" | bc)
  printf "%-25s %10s %10s %8s%% %12s %12s %8s%% %5s %5s\n" "$CIRC" "$bl_core" "$db_core" "$dt" "$bl_wl" "$db_wl" "$dwl" "$bl_it" "$db_it" >> "$SUMMARY"
  printf "%-25s %10s %10s %8s%% %12s %12s %8s%% %5s %5s\n" "$CIRC" "$bl_core" "$db_core" "$dt" "$bl_wl" "$db_wl" "$dwl" "$bl_it" "$db_it"
done

echo ""
echo "Summary saved to: $SUMMARY"
cat "$SUMMARY"
