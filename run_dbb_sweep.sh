#!/bin/bash
set -e

# Paths
CONTEST="/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/ETRoute_merge_ex"
ETROUTE="$CONTEST/routers/etroute_merge/build-release/etroute"
SUMMARY="$OUTDIR/sweep_summary.csv"

cd "$CONTEST"

# All 13 circuits (sorted roughly by size)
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

# Common routing args
COMMON_ARGS="--pathfinder 1 --stats 1 --pf-max-iters 150 --pf-initial-pres-fac 0.5 --pf-pres-mult 2 --pf-hist-fac 1 --pf-wirelength-weight 0.8 --pf-bias-weight 1 --pf-use-uturn-nodes 1 --pf-fix-bounding-box 1 --pf-lut-pin-swap 1 --pf-filter-local-access 1"

# DBB v2 args
DBB_ARGS="--pf-dbb-enabled 1 --pf-dbb-margin-x 1 --pf-dbb-margin-y 2 --pf-dbb-relax-per-iter 1 --pf-dbb-max-active-iter 10 --pf-dbb-fanout-limit 64"

# Write header
echo "circuit,mode,core_sec,wirelength,iters,total_pops,total_pushes,converged" > "$SUMMARY"

extract_results() {
  local logfile="$1"
  local circ="$2"
  local mode="$3"
  
  local core=$(grep "pf-core total_sec=" "$logfile" | awk -F'=' '{print $2}')
  local wl=$(grep "Total wirelength:" "$logfile" | awk '{print $3}')
  local iters=$(grep "pf done" "$logfile" | grep -oP 'iters=\K[0-9]+')
  local converged=$(grep "pf done" "$logfile" | grep -oP 'converged=\K[0-9]+')
  local pops=$(grep "pf done" "$logfile" | grep -oP 'total_pops=\K[0-9]+')
  local pushes=$(grep "pf done" "$logfile" | grep -oP 'total_pushes=\K[0-9]+')
  
  echo "$circ,$mode,$core,$wl,$iters,$pops,$pushes,$converged" >> "$SUMMARY"
}

for CIRC in "${CIRCUITS[@]}"; do
  echo "=========================================="
  echo "Circuit: $CIRC"
  echo "=========================================="
  
  # Skip if both baseline and dbb_v2 already exist
  BL_LOG="$OUTDIR/${CIRC}_merge_baseline.log"
  DBB_LOG="$OUTDIR/${CIRC}_merge_dbb_v2.log"
  
  # Run baseline if not exists
  if [ ! -f "$BL_LOG" ]; then
    echo "  Running baseline..."
    $ETROUTE \
      --device xcvu3p.device \
      --in ${CIRC}_unrouted.phys \
      --out ${OUTDIR}/${CIRC}_merge_baseline.phys \
      $COMMON_ARGS \
      --pf-rwgraph ${RWGRAPH_DIR}/rwgraph_${CIRC}.bin \
      --pf-rwgraph-conns ${RWGRAPH_DIR}/rwgraph_${CIRC}_conns.csv \
      --pf-route-out ${OUTDIR}/${CIRC}_merge_baseline_route.csv \
      --pf-dbb-enabled 0 \
      2>&1 | tee "$BL_LOG" | grep -E "pf-core total|Total wirelength|pf done"
  else
    echo "  Baseline exists, skipping."
  fi
  extract_results "$BL_LOG" "$CIRC" "baseline"
  
  # Run DBB v2 if not exists
  if [ ! -f "$DBB_LOG" ]; then
    echo "  Running DBB v2..."
    $ETROUTE \
      --device xcvu3p.device \
      --in ${CIRC}_unrouted.phys \
      --out ${OUTDIR}/${CIRC}_merge_dbb_v2.phys \
      $COMMON_ARGS \
      --pf-rwgraph ${RWGRAPH_DIR}/rwgraph_${CIRC}.bin \
      --pf-rwgraph-conns ${RWGRAPH_DIR}/rwgraph_${CIRC}_conns.csv \
      --pf-route-out ${OUTDIR}/${CIRC}_merge_dbb_v2_route.csv \
      $DBB_ARGS \
      2>&1 | tee "$DBB_LOG" | grep -E "pf-core total|Total wirelength|pf done"
  else
    echo "  DBB v2 exists, skipping."
  fi
  extract_results "$DBB_LOG" "$CIRC" "dbb_v2"
  
  echo ""
done

echo "=========================================="
echo "Summary saved to: $SUMMARY"
echo "=========================================="
cat "$SUMMARY"
