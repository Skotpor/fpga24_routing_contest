#!/bin/bash
set -e

# =============================================================================
# Topo Configuration Sweep Benchmark
# Measures speedup vs quality (wirelength) tradeoff across different topo settings.
# Tests a representative subset of circuits (small/medium/large).
# =============================================================================

ROUTER_DIR="/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest/routers/etroute_all"
CONTEST_DIR="/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
DEVICE="$CONTEST_DIR/xcvu3p.device"
ETROUTE="$ROUTER_DIR/build-release/etroute"
TOPO_EMB="$ROUTER_DIR/xcvu3p_v3_infonce.topo_emb"

OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/topo_sweep_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$OUTDIR"

# DBB + GV base config (same as etroute_all default)
DBB_ARGS="--pf-dbb-enabled 1 --pf-dbb-margin-x 2 --pf-dbb-margin-y 5 \
  --pf-dbb-relax-per-iter 1 --pf-dbb-max-active-iter 8 --pf-dbb-fanout-limit 64"

GV_ARGS="--pf-gv-enabled 1 --pf-gv-sigma 3.0 --pf-gv-edge-weight 2.0 \
  --pf-gv-pred-weight 0.08 --pf-gv-min-discount 0.85 \
  --pf-gv-max-sinks 30 --pf-gv-min-sinks 3 \
  --pf-gv-max-active-iter 4 --pf-gv-field-iter-decay 0.25 \
  --pf-gv-fanout-limit 128"

BASE_ARGS="$DBB_ARGS $GV_ARGS --pf-max-iters 150"

# Representative circuits: 1 small, 2 medium, 2 large
# (~12 configs × 5 circuits, targeting completion in reasonable time)
CIRCUITS=(
  "logicnets_jscl"          # small  (~64s baseline)
  "boom_med_pb"             # medium (~155s baseline)
  "corundum_25g"            # medium
  "rosetta_fd"              # large
  "koios_dla_like_large"    # large
)

# CSV header
RESULTS="$OUTDIR/results.csv"
echo "circuit,config,iters,wirelength,astar_sec,total_sec,topo_filter_total,topo_pass_total" > "$RESULTS"

echo "=========================================================="
echo "  Topo Configuration Sweep Benchmark"
echo "  Output: $OUTDIR"
echo "  Topo EMB: $TOPO_EMB"
echo "  Circuits: ${#CIRCUITS[@]}"
echo "=========================================================="
echo ""

run_config() {
  local circuit="$1"
  local config_name="$2"
  local extra_args="$3"
  
  local PHYS="$CONTEST_DIR/${circuit}_unrouted.phys"
  local RWGRAPH="$RWGRAPH_DIR/rwgraph_${circuit}.bin"
  local CONNS="$RWGRAPH_DIR/rwgraph_${circuit}_conns.csv"
  local LOG="$OUTDIR/${circuit}_${config_name}.log"
  local OUT_PHYS="$OUTDIR/${circuit}_${config_name}.phys"
  local ROUTE_PHYS="$OUTDIR/${circuit}_${config_name}.route"
  
  echo -n "  [$config_name] ... "
  
  $ETROUTE \
    --device "$DEVICE" \
    --in "$PHYS" \
    --out "$OUT_PHYS" \
    --pathfinder 1 --stats 1 \
    --pf-rwgraph "$RWGRAPH" \
    --pf-rwgraph-conns "$CONNS" \
    --pf-route-out "$ROUTE_PHYS" \
    $BASE_ARGS \
    $extra_args \
    > "$LOG" 2>&1 || true
  
  # Extract metrics
  local wl=$(grep "Total wirelength:" "$LOG" 2>/dev/null | head -1 | grep -oP 'wirelength: \K[0-9]+' || echo "0")
  local astar_sec=$(grep "pf-astar total_sec" "$LOG" 2>/dev/null | grep -oP 'total_sec=\K[0-9.]+' || echo "0")
  local total_sec=$(grep "pf runtime sec" "$LOG" 2>/dev/null | grep -oP 'sec=\K[0-9.]+' || echo "0")
  local iters=$(grep -c "pf-astar iter=" "$LOG" 2>/dev/null || echo "0")
  local topo_filter_total=$(grep "pf-astar iter=" "$LOG" 2>/dev/null | grep -oP 'topo_filter=\K[0-9]+' | paste -sd+ | bc 2>/dev/null || echo "0")
  local topo_pass_total=$(grep "pf-astar iter=" "$LOG" 2>/dev/null | grep -oP 'topo_pass=\K[0-9]+' | paste -sd+ | bc 2>/dev/null || echo "0")
  
  if [ "$wl" = "0" ] || [ -z "$wl" ]; then
    wl=$(grep "pf done" "$LOG" 2>/dev/null | grep -oP 'total_pips=\K[0-9]+' || echo "0")
  fi
  
  echo "iters=$iters WL=$wl A*=${astar_sec}s total=${total_sec}s filter=$topo_filter_total"
  echo "$circuit,$config_name,$iters,$wl,$astar_sec,$total_sec,$topo_filter_total,$topo_pass_total" >> "$RESULTS"
  
  # Remove .phys and .route to save space, keep logs
  rm -f "$OUT_PHYS" "$ROUTE_PHYS"
}

for circuit in "${CIRCUITS[@]}"; do
  PHYS="$CONTEST_DIR/${circuit}_unrouted.phys"
  RWGRAPH="$RWGRAPH_DIR/rwgraph_${circuit}.bin"
  CONNS="$RWGRAPH_DIR/rwgraph_${circuit}_conns.csv"
  
  if [ ! -f "$PHYS" ] || [ ! -f "$RWGRAPH" ] || [ ! -f "$CONNS" ]; then
    echo "SKIP $circuit: missing files"
    continue
  fi

  echo "=== Circuit: $circuit ==="
  
  # Config 0: NO TOPO (baseline with DBB+GV only)
  run_config "$circuit" "no_topo" ""
  
  # --- Sweep: topo_max_active_iter (how long topo stays active) ---
  # Config 1: default topo (max_iter=15, threshold=-0.50, penalty=0.15)
  run_config "$circuit" "topo_default" \
    "--topo-emb $TOPO_EMB"

  # Config 2: aggressive - more iters active (max_iter=25)
  run_config "$circuit" "topo_maxiter25" \
    "--topo-emb $TOPO_EMB --topo-max-active-iter 25"

  # Config 3: conservative - fewer active iters (max_iter=5)
  run_config "$circuit" "topo_maxiter5" \
    "--topo-emb $TOPO_EMB --topo-max-active-iter 5"

  # --- Sweep: topo_hard_threshold (pruning aggressiveness) ---
  # Config 4: loose threshold (less pruning, safer quality)
  run_config "$circuit" "topo_thresh_loose" \
    "--topo-emb $TOPO_EMB --topo-hard-threshold -0.70"

  # Config 5: tight threshold (more pruning, more speedup, risk quality)
  run_config "$circuit" "topo_thresh_tight" \
    "--topo-emb $TOPO_EMB --topo-hard-threshold -0.30"

  # Config 6: very tight threshold
  run_config "$circuit" "topo_thresh_vtight" \
    "--topo-emb $TOPO_EMB --topo-hard-threshold -0.15"

  # --- Sweep: topo_lambda (direction vs structural weight) ---
  # Config 7: low lambda (less direction influence)
  run_config "$circuit" "topo_lambda_low" \
    "--topo-emb $TOPO_EMB --topo-lambda 0.15"

  # Config 8: high lambda (more direction influence)
  run_config "$circuit" "topo_lambda_high" \
    "--topo-emb $TOPO_EMB --topo-lambda 0.50"

  # --- Sweep: corridor filter (spatial pruning) ---
  # Config 9: corridor active first 3 iters
  run_config "$circuit" "topo_corr3" \
    "--topo-emb $TOPO_EMB --topo-corridor-max-iter 3"

  # Config 10: corridor active first 10 iters
  run_config "$circuit" "topo_corr10" \
    "--topo-emb $TOPO_EMB --topo-corridor-max-iter 10"

  # --- Combined: best aggressive combo ---
  # Config 11: corridor + tight threshold + many iters
  run_config "$circuit" "topo_aggressive" \
    "--topo-emb $TOPO_EMB --topo-corridor-max-iter 5 --topo-hard-threshold -0.30 --topo-max-active-iter 25"

  # Config 12: corridor + default threshold + moderate settings
  run_config "$circuit" "topo_balanced" \
    "--topo-emb $TOPO_EMB --topo-corridor-max-iter 3 --topo-hard-threshold -0.50 --topo-max-active-iter 15"

  echo ""
done

echo "=========================================================="
echo "  RESULTS SUMMARY"
echo "=========================================================="
echo ""
cat "$RESULTS"
echo ""
echo "Results file: $RESULTS"
echo "Logs: $OUTDIR/"
echo ""
echo "Run analysis: python3 $ROUTER_DIR/scripts/analyze_topo_sweep.py $RESULTS"
