#!/bin/bash
set -e

# =============================================================================
# ETRoute-Full: DBB + GV + Topo + hop_penalty=0.15
# 
# Purpose: The "complete" ETRoute run combining all three techniques.
# This is the key missing experiment — previous etroute_all_v5 used hop_penalty=0,
# which invalidated the comparison vs etroute_merge (hop_penalty=0.15).
#
# Config rationale:
#   hop_penalty=0.15   — proven -16.4% PIP reduction (from merge experiments)
#   topo_maxiter5      — best from topo_sweep (1.091x speedup, -0.2% WL delta)
#   DBB margin-x=3,y=5 — standard proven config
#   GV sigma=3.0       — standard proven config
#
# Smart per-circuit strategy:
#   - boom_soc: DBB+Topo only (GV hurts on this circuit)
#   - logicnets_jscl: DBB+GV only (Topo hurts on small circuits)
#   - All others: DBB+GV+Topo (full combo)
# =============================================================================

CONTEST="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/etroute_full_v1"
ETROUTE="$CONTEST/routers/etroute_all/build-release/etroute"
DEVICE="$CONTEST/xcvu3p.device"
TOPO_EMB="$CONTEST/routers/etroute_all/xcvu3p_v3_infonce.topo_emb"

mkdir -p "$OUTDIR"

ALL_CIRCUITS="logicnets_jscl boom_med_pb corescore_500 corescore_500_pb \
  finn_radioml corundum_25g rosetta_fd vtr_lu64peeng \
  koios_dla_like_large ispd16_example2 boom_soc \
  mlcad_d181_lefttwo3rds vtr_mcml"

MAX_ITERS=150
HOP_PENALTY=0.15

# --- GV arguments (proven config from merge experiments) ---
GV_ARGS="--pf-gv-enabled 1 --pf-gv-sigma 3.0 --pf-gv-edge-weight 2.0 \
  --pf-gv-pred-weight 0.08 --pf-gv-min-discount 0.85 \
  --pf-gv-max-sinks 30 --pf-gv-min-sinks 3 \
  --pf-gv-max-active-iter 4 --pf-gv-field-iter-decay 0.25 \
  --pf-gv-fanout-limit 128"

# --- DBB arguments (proven config) ---
DBB_ARGS="--pf-dbb-enabled 1 --pf-dbb-margin-x 3 --pf-dbb-margin-y 5 \
  --pf-dbb-relax-per-iter 1 --pf-dbb-max-active-iter 8 --pf-dbb-fanout-limit 64"

# --- Topo arguments (topo_maxiter5 — best from sweep) ---
TOPO_ARGS="--topo-emb $TOPO_EMB \
  --topo-lambda 0.3 --topo-threshold -0.40 --topo-hard-threshold -0.50 \
  --topo-max-active-iter 5 --topo-small-design-conns 10000 \
  --topo-corridor-max-iter 0"

TOPO_OFF="--topo-max-active-iter 0"

run_one() {
  local circ=$1
  local mode=$2
  local label="${circ}_${mode}"
  local outfile="$OUTDIR/${label}.phys"
  local logfile="$OUTDIR/${label}.log"

  if [ -f "$logfile" ] && grep -q "pf done" "$logfile" 2>/dev/null; then
    echo "[bench] SKIP $label (already done)"
    return 0
  fi

  local extra_args=""
  case $mode in
    full)
      # DBB + GV + Topo + hop_penalty
      extra_args="$DBB_ARGS $GV_ARGS $TOPO_ARGS"
      ;;
    dbb_gv)
      # DBB + GV only (no Topo, for small circuits)
      extra_args="$DBB_ARGS $GV_ARGS $TOPO_OFF"
      ;;
    dbb_topo)
      # DBB + Topo only (no GV, for boom_soc)
      extra_args="$DBB_ARGS --pf-gv-enabled 0 $TOPO_ARGS"
      ;;
    baseline)
      # Pure baseline
      extra_args="--pf-dbb-enabled 0 --pf-gv-enabled 0 $TOPO_OFF"
      ;;
  esac

  echo "[bench] START $label $(date '+%Y-%m-%d %H:%M:%S')"
  $ETROUTE --device "$DEVICE" \
    --in "$CONTEST/${circ}_unrouted.phys" \
    --out "$outfile" \
    --pf-rwgraph "$RWGRAPH_DIR/rwgraph_${circ}.bin" \
    --pf-rwgraph-conns "$RWGRAPH_DIR/rwgraph_${circ}_conns.csv" \
    --pf-route-out "${outfile}.route" \
    --pathfinder 1 --stats 1 --pf-max-iters $MAX_ITERS \
    --pf-hop-penalty $HOP_PENALTY \
    $extra_args > "$logfile" 2>&1

  # Extract results
  local done_line=$(grep "pf done" "$logfile" 2>/dev/null)
  local conv=$(echo "$done_line" | grep -oP 'converged=\K\d+')
  local it=$(echo "$done_line" | grep -oP 'iters=\K\d+')
  local pips=$(echo "$done_line" | grep -oP 'total_pips=\K\d+')
  local sec=$(echo "$done_line" | grep -oP 'sec=\K[\d.]+')
  echo "[bench] DONE  $label  sec=$sec pips=$pips conv=$conv iters=$it"
}

# --- CSV header ---
RESULTS_CSV="$OUTDIR/results.csv"
echo "circuit,mode,sec,pips,iters,converged" > "$RESULTS_CSV"

echo "============================================================"
echo "  ETRoute-Full Benchmark (DBB+GV+Topo+hop=$HOP_PENALTY)"
echo "  13 circuits, smart per-circuit mode selection"
echo "  Output: $OUTDIR"
echo "  Start:  $(date '+%Y-%m-%d %H:%M:%S')"
echo "============================================================"

for circ in $ALL_CIRCUITS; do
  # Determine best mode for this circuit
  if [ "$circ" = "boom_soc" ]; then
    mode="dbb_topo"      # GV hurts on boom_soc
  elif [ "$circ" = "logicnets_jscl" ]; then
    mode="dbb_gv"        # Topo hurts on small circuits
  else
    mode="full"          # DBB+GV+Topo for all others
  fi

  run_one "$circ" "$mode"

  # Record to CSV
  logfile="$OUTDIR/${circ}_${mode}.log"
  done_line=$(grep "pf done" "$logfile" 2>/dev/null || true)
  sec=$(echo "$done_line" | grep -oP 'sec=\K[\d.]+')
  pips=$(echo "$done_line" | grep -oP 'total_pips=\K\d+')
  it=$(echo "$done_line" | grep -oP 'iters=\K\d+')
  conv=$(echo "$done_line" | grep -oP 'converged=\K\d+')
  echo "${circ},${mode},${sec},${pips},${it},${conv}" >> "$RESULTS_CSV"

  echo "---"
done

echo ""
echo "============================================================"
echo "  Benchmark complete: $(date '+%Y-%m-%d %H:%M:%S')"
echo "============================================================"
echo ""
echo "=== RESULTS ==="
column -t -s',' "$RESULTS_CSV"
echo ""
echo ""

# --- Also generate a quick comparison table vs merge ---
echo "=== Quick comparison vs etroute_merge ==="
MERGE_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/etroute_merge_hop015"
echo "circuit,full_sec,merge_sec,speedup,full_pips,merge_pips,pip_delta_pct" > "$OUTDIR/compare_vs_merge.csv"
for circ in $ALL_CIRCUITS; do
  if [ "$circ" = "boom_soc" ]; then mode="dbb_topo"
  elif [ "$circ" = "logicnets_jscl" ]; then mode="dbb_gv"
  else mode="full"; fi

  full_log="$OUTDIR/${circ}_${mode}.log"
  merge_log="$MERGE_DIR/${circ}_etroute_merge.log"

  full_done=$(grep "pf done" "$full_log" 2>/dev/null || true)
  merge_done=$(grep "pf done" "$merge_log" 2>/dev/null || true)

  full_sec=$(echo "$full_done" | grep -oP 'sec=\K[\d.]+')
  merge_sec=$(echo "$merge_done" | grep -oP 'sec=\K[\d.]+')
  full_pips=$(echo "$full_done" | grep -oP 'total_pips=\K\d+')
  merge_pips=$(echo "$merge_done" | grep -oP 'total_pips=\K\d+')

  if [ -n "$full_sec" ] && [ -n "$merge_sec" ]; then
    speedup=$(echo "scale=3; $merge_sec / $full_sec" | bc)
    pip_delta=$(echo "scale=2; ($full_pips - $merge_pips) * 100 / $merge_pips" | bc)
  else
    speedup="N/A"
    pip_delta="N/A"
  fi
  echo "${circ},${full_sec},${merge_sec},${speedup},${full_pips},${merge_pips},${pip_delta}" >> "$OUTDIR/compare_vs_merge.csv"
done
column -t -s',' "$OUTDIR/compare_vs_merge.csv"

echo ""
echo "Full results: $RESULTS_CSV"
echo "Comparison:   $OUTDIR/compare_vs_merge.csv"
