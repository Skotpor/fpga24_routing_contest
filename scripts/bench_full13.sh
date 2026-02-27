#!/bin/bash
set -e

# Full 13-circuit benchmark: smart per-circuit mode selection + baseline
# Based on 6-circuit results:
#   GV benefits: rosetta_fd (-14.9%), vtr_lu64peeng (-7.1%), ispd16 (-1.6%)
#   GV hurts: boom_soc (+7.1%), vtr_mcml (+4.6%)
#   DBB+GV best: vtr_lu64peeng (-9.1%), vtr_mcml (-2.8%), finn (-1.3%)
#   
# Strategy for "smart" mode:
#   - boom_soc: DBB-only (GV hurts)
#   - All others: DBB+GV (best combo for most circuits)

CONTEST="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/ETRoute_merge_ex/gv_field_v1_full"
ETROUTE="$CONTEST/routers/etroute_merge/build-release/etroute"
DEVICE="$CONTEST/xcvu3p.device"
mkdir -p "$OUTDIR"

ALL_CIRCUITS="logicnets_jscl ispd16_example2 boom_med_pb corescore_500_pb corescore_500 finn_radioml corundum_25g mlcad_d181_lefttwo3rds rosetta_fd vtr_lu64peeng vtr_mcml koios_dla_like_large boom_soc"

MAX_ITERS=150

GV_ARGS="--pf-gv-enabled 1 --pf-gv-sigma 3.0 --pf-gv-edge-weight 2.0 \
  --pf-gv-pred-weight 0.08 --pf-gv-min-discount 0.85 \
  --pf-gv-max-sinks 30 --pf-gv-min-sinks 3 \
  --pf-gv-max-active-iter 4 --pf-gv-field-iter-decay 0.25 \
  --pf-gv-fanout-limit 128"

DBB_ARGS="--pf-dbb-enabled 1 --pf-dbb-margin-x 2 --pf-dbb-margin-y 5 \
  --pf-dbb-relax-per-iter 1 --pf-dbb-max-active-iter 8 --pf-dbb-fanout-limit 64"

run_one() {
  local circ=$1
  local mode=$2
  local label="${circ}_${mode}"
  local outfile="$OUTDIR/${label}.phys"
  local logfile="$OUTDIR/${label}.log"
  
  local extra_args=""
  case $mode in
    baseline)
      extra_args="--pf-dbb-enabled 0 --pf-gv-enabled 0"
      ;;
    gv_only)
      extra_args="--pf-dbb-enabled 0 $GV_ARGS"
      ;;
    dbb_only)
      extra_args="$DBB_ARGS --pf-gv-enabled 0"
      ;;
    dbb_gv)
      extra_args="$DBB_ARGS $GV_ARGS"
      ;;
  esac

  echo "[bench] START $label $(date +%H:%M:%S)"
  $ETROUTE --device "$DEVICE" \
    --in "$CONTEST/${circ}_unrouted.phys" \
    --out "$outfile" \
    --pf-rwgraph "$RWGRAPH_DIR/rwgraph_${circ}.bin" \
    --pf-rwgraph-conns "$RWGRAPH_DIR/rwgraph_${circ}_conns.csv" \
    --pf-route-out "${outfile}.route" \
    --pathfinder 1 --stats 1 --pf-max-iters $MAX_ITERS \
    $extra_args > "$logfile" 2>&1
    
  local runtime=$(grep "pf runtime sec=" "$logfile" | sed 's/.*sec=//')
  local wl=$(grep "Total wirelength:" "$logfile" | sed 's/.*wirelength: //' | awk '{print $1}')
  local conv=$(grep "pf done" "$logfile" | sed 's/.*converged=//' | awk '{print $1}')
  local iters=$(grep "pf done" "$logfile" | sed 's/.*iters=//' | awk '{print $1}')
  echo "[bench] DONE  $label  sec=$runtime  wl=$wl  conv=$conv  iters=$iters"
}

RESULTS_FILE="$OUTDIR/results_summary.csv"
echo "circuit,mode,runtime_sec,wirelength" > "$RESULTS_FILE"

echo "============================================"
echo "  Full 13-Circuit Benchmark"
echo "  Modes: baseline + dbb_gv (+ dbb_only for boom_soc)"
echo "  Output: $OUTDIR"
echo "============================================"

for circ in $ALL_CIRCUITS; do
  # Run baseline
  run_one "$circ" "baseline"
  logfile="$OUTDIR/${circ}_baseline.log"
  runtime=$(grep "pf runtime sec=" "$logfile" 2>/dev/null | sed 's/.*sec=//')
  wl=$(grep "Total wirelength:" "$logfile" 2>/dev/null | sed 's/.*wirelength: //' | awk '{print $1}')
  echo "${circ},baseline,${runtime},${wl}" >> "$RESULTS_FILE"
  
  # Run optimized mode
  if [ "$circ" = "boom_soc" ]; then
    # boom_soc: GV hurts, use dbb_only
    run_one "$circ" "dbb_only"
    logfile="$OUTDIR/${circ}_dbb_only.log"
    runtime=$(grep "pf runtime sec=" "$logfile" 2>/dev/null | sed 's/.*sec=//')
    wl=$(grep "Total wirelength:" "$logfile" 2>/dev/null | sed 's/.*wirelength: //' | awk '{print $1}')
    echo "${circ},dbb_only,${runtime},${wl}" >> "$RESULTS_FILE"
  else
    # All others: DBB+GV combined
    run_one "$circ" "dbb_gv"
    logfile="$OUTDIR/${circ}_dbb_gv.log"
    runtime=$(grep "pf runtime sec=" "$logfile" 2>/dev/null | sed 's/.*sec=//')
    wl=$(grep "Total wirelength:" "$logfile" 2>/dev/null | sed 's/.*wirelength: //' | awk '{print $1}')
    echo "${circ},dbb_gv,${runtime},${wl}" >> "$RESULTS_FILE"
  fi
  echo "---"
done

echo ""
echo "=== RESULTS SUMMARY ==="
column -t -s',' "$RESULTS_FILE"
echo ""
echo "Full results in: $RESULTS_FILE"
