#!/bin/bash
set -e

# Phased DBB/GV strategy benchmark
# Tests adaptive phase switching: probe(1-2) → GV(3-K) → DBB(K+1-)
# Compares: baseline (no DBB, no GV), dbb_only, phased (DBB+GV adaptive)

CONTEST="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/ETRoute_merge_ex/gv_phased_v1"
ETROUTE="$CONTEST/routers/etroute_merge/build-release/etroute"
DEVICE="$CONTEST/xcvu3p.device"
mkdir -p "$OUTDIR"

# 5 key circuits: 2 GV winners + 2 GV losers + 1 neutral
CIRCUITS="rosetta_fd corescore_500_pb vtr_lu64peeng mlcad_d181_lefttwo3rds vtr_mcml"

MAX_ITERS=150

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
  echo "$circ,$mode,$runtime,$wl,$iters" >> "$OUTDIR/results.csv"
}

echo "circuit,mode,runtime_sec,wirelength,iters" > "$OUTDIR/results.csv"

echo "============================================"
echo "  Phased DBB/GV Strategy Benchmark"
echo "  Output: $OUTDIR"
echo "============================================"

# GV phased params (v2 conservative)
GV_PHASED="--pf-gv-enabled 1 \
  --pf-gv-sigma 3.0 --pf-gv-pred-weight 0.05 --pf-gv-min-discount 0.92 \
  --pf-gv-max-active-iter 3 --pf-gv-max-sinks 30 --pf-gv-min-sinks 3 \
  --pf-gv-fanout-limit 128 --pf-gv-field-iter-decay 0.25 \
  --pf-gv-probe-threshold 0.50 --pf-gv-bail-ratio 0.80"

# DBB params
DBB="--pf-dbb-enabled 1 --pf-dbb-margin-x 2 --pf-dbb-margin-y 5 \
  --pf-dbb-relax-per-iter 1 --pf-dbb-max-active-iter 8 --pf-dbb-fanout-limit 64"

for circ in $CIRCUITS; do
  # baseline: no DBB, no GV
  run_one "$circ" "baseline" "--pf-dbb-enabled 0 --pf-gv-enabled 0"

  # dbb_only: DBB on, GV off
  run_one "$circ" "dbb_only" "$DBB --pf-gv-enabled 0"

  # phased: adaptive DBB/GV (the new strategy)
  run_one "$circ" "phased" "$DBB $GV_PHASED"
done

echo ""
echo "============================================"
echo "  Results Summary"
echo "============================================"
cat "$OUTDIR/results.csv"
echo ""
echo "Done! Logs in $OUTDIR/"
