#!/bin/bash
set -e

# 6-circuit representative benchmark: 4 modes × 6 circuits
# Covers DBB-benefit, DBB-degradation, and GV-candidate circuits.

CONTEST="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/ETRoute_merge_ex/gv_field_v1"
ETROUTE="$CONTEST/routers/etroute_merge/build-release/etroute"
DEVICE="$CONTEST/xcvu3p.device"
mkdir -p "$OUTDIR"

# 6 representative circuits:
# - rosetta_fd: medium, DBB benefit, GV should help
# - vtr_mcml: high-iter, DBB benefit, GV candidate
# - boom_soc: huge, DBB was neutral, GV v5c was +17%
# - vtr_lu64peeng: DBB degradation (-16.8%), needs adaptive relax
# - ispd16_example2: medium-fast, GV v5c was -9.5%
# - finn_radioml: DBB benefit, GV v5c was -4.1%
CIRCUITS="rosetta_fd vtr_mcml boom_soc vtr_lu64peeng ispd16_example2 finn_radioml"

# Common params
MAX_ITERS=150

# GV params (ETRoute-calibrated from plan)
GV_ARGS="--pf-gv-enabled 1 --pf-gv-sigma 3.0 --pf-gv-edge-weight 2.0 \
  --pf-gv-pred-weight 0.08 --pf-gv-min-discount 0.85 \
  --pf-gv-max-sinks 30 --pf-gv-min-sinks 3 \
  --pf-gv-max-active-iter 4 --pf-gv-field-iter-decay 0.25 \
  --pf-gv-fanout-limit 128"

# DBB params (v2b conservative)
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
    
  # Extract key metrics
  local runtime=$(grep "pf runtime sec=" "$logfile" | sed 's/.*sec=//')
  local wl=$(grep "Total wirelength:" "$logfile" | sed 's/.*wirelength: //' | awk '{print $1}')
  local iters=$(grep "pf-done" "$logfile" | sed 's/.*iters=//' | awk '{print $1}')
  local overused=$(grep "pf-done" "$logfile" | sed 's/.*overused=//' | awk '{print $1}')
  echo "[bench] DONE  $label  sec=$runtime  wl=$wl  iters=$iters  overused=$overused"
}

RESULTS_FILE="$OUTDIR/results_summary.csv"
echo "circuit,mode,runtime_sec,wirelength,iters,overused" > "$RESULTS_FILE"

echo "============================================"
echo "  6-Circuit Benchmark: 4 modes × 6 circuits"
echo "  Output: $OUTDIR"
echo "============================================"

for circ in $CIRCUITS; do
  for mode in baseline gv_only dbb_only dbb_gv; do
    run_one "$circ" "$mode"
    
    # Append to CSV
    logfile="$OUTDIR/${circ}_${mode}.log"
    runtime=$(grep "pf runtime sec=" "$logfile" 2>/dev/null | sed 's/.*sec=//')
    wl=$(grep "Total wirelength:" "$logfile" 2>/dev/null | sed 's/.*wirelength: //' | awk '{print $1}')
    iters=$(grep "pf-done" "$logfile" 2>/dev/null | sed 's/.*iters=//' | awk '{print $1}')
    overused=$(grep "pf-done" "$logfile" 2>/dev/null | sed 's/.*overused=//' | awk '{print $1}')
    echo "${circ},${mode},${runtime},${wl},${iters},${overused}" >> "$RESULTS_FILE"
  done
  echo "---"
done

echo ""
echo "=== RESULTS SUMMARY ==="
column -t -s',' "$RESULTS_FILE"
echo ""
echo "Full results in: $RESULTS_FILE"
