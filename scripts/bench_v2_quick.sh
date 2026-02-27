#!/bin/bash
set -e

# Quick A-B test: v1 params vs v2 (conservative) on 5 circuits showing iteration regression
# v1: sigma=3.0, pred_weight=0.08, min_discount=0.85, max_active_iter=4
# v2: sigma=3.0, pred_weight=0.05, min_discount=0.92, max_active_iter=2

CONTEST="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/ETRoute_merge_ex/gv_field_v2_quick"
ETROUTE="$CONTEST/routers/etroute_merge/build-release/etroute"
DEVICE="$CONTEST/xcvu3p.device"
mkdir -p "$OUTDIR"

# Test circuits: those that regressed most + the winners
CIRCUITS="mlcad_d181_lefttwo3rds rosetta_fd corescore_500_pb vtr_lu64peeng vtr_mcml"

MAX_ITERS=150

# DBB params
DBB_ARGS="--pf-dbb-enabled 1 --pf-dbb-margin-x 2 --pf-dbb-margin-y 5 \
  --pf-dbb-relax-per-iter 1 --pf-dbb-max-active-iter 8 --pf-dbb-fanout-limit 64"

run_one() {
  local circ=$1
  local mode=$2
  local extra=$3
  local label="${circ}_${mode}"
  local outfile="$OUTDIR/${label}.phys"
  local logfile="$OUTDIR/${label}.log"

  echo "[bench] START $label $(date +%H:%M:%S)"
  $ETROUTE --device "$DEVICE" \
    --in "$CONTEST/${circ}_unrouted.phys" \
    --out "$outfile" \
    --pf-rwgraph "$RWGRAPH_DIR/rwgraph_${circ}.bin" \
    --pf-rwgraph-conns "$RWGRAPH_DIR/rwgraph_${circ}_conns.csv" \
    --pf-route-out "${outfile}.route" \
    --pathfinder 1 --stats 1 --pf-max-iters $MAX_ITERS \
    $extra > "$logfile" 2>&1
    
  local runtime=$(grep "pf runtime sec=" "$logfile" | sed 's/.*sec=//')
  local wl=$(grep "Total wirelength:" "$logfile" | sed 's/.*wirelength: //' | awk '{print $1}')
  local iters=$(grep "pf done" "$logfile" | sed 's/.*iters=//' | awk '{print $1}')
  echo "[bench] DONE  $label  sec=$runtime  wl=$wl  iters=$iters"
}

RESULTS_FILE="$OUTDIR/results_summary.csv"
echo "circuit,mode,runtime_sec,wirelength,iters" > "$RESULTS_FILE"

echo "============================================"
echo "  v2 Conservative GV params quick test"
echo "  Output: $OUTDIR"
echo "============================================"

for circ in $CIRCUITS; do
  # baseline
  run_one "$circ" "baseline" "--pf-dbb-enabled 0 --pf-gv-enabled 0"

  # gv_only_v2: conservative GV only, no DBB
  run_one "$circ" "gv_only_v2" "--pf-dbb-enabled 0 --pf-gv-enabled 1 \
    --pf-gv-sigma 3.0 --pf-gv-pred-weight 0.05 --pf-gv-min-discount 0.92 \
    --pf-gv-max-active-iter 2 --pf-gv-max-sinks 30 --pf-gv-min-sinks 3 \
    --pf-gv-fanout-limit 128 --pf-gv-edge-weight 2.0 --pf-gv-field-iter-decay 0.25"

  # dbb_gv_v2: DBB + conservative GV
  run_one "$circ" "dbb_gv_v2" "$DBB_ARGS --pf-gv-enabled 1 \
    --pf-gv-sigma 3.0 --pf-gv-pred-weight 0.05 --pf-gv-min-discount 0.92 \
    --pf-gv-max-active-iter 2 --pf-gv-max-sinks 30 --pf-gv-min-sinks 3 \
    --pf-gv-fanout-limit 128 --pf-gv-edge-weight 2.0 --pf-gv-field-iter-decay 0.25"

  for mode in baseline gv_only_v2 dbb_gv_v2; do
    logfile="$OUTDIR/${circ}_${mode}.log"
    runtime=$(grep "pf runtime sec=" "$logfile" 2>/dev/null | sed 's/.*sec=//')
    wl=$(grep "Total wirelength:" "$logfile" 2>/dev/null | sed 's/.*wirelength: //' | awk '{print $1}')
    iters=$(grep "pf done" "$logfile" 2>/dev/null | sed 's/.*iters=//' | awk '{print $1}')
    echo "${circ},${mode},${runtime},${wl},${iters}" >> "$RESULTS_FILE"
  done
  echo "---"
done

echo ""
echo "=== RESULTS ==="
column -t -s',' "$RESULTS_FILE"
