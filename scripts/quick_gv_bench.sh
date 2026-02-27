#!/usr/bin/env bash
# Quick GV A/B Benchmark: baseline (DBB only) vs GV-enabled
# Tests 4 representative circuits, 1 run each (fast signal)
set -euo pipefail

ROOT="/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest"
ETROUTE="$ROOT/routers/etroute_merge/build-release/etroute"
DEVICE="$ROOT/xcvu3p.device"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUT_DIR="$ROOT/experiments/gv_bench_$(date +%Y%m%d_%H%M%S)"

# All 13 FPGA24 circuits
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

# Common CLI args
COMMON_ARGS=(
  --pathfinder 1
  --stats 1
  --pf-max-iters 150
  --pf-initial-pres-fac 0.5
  --pf-pres-mult 2
  --pf-hist-fac 1
  --pf-wirelength-weight 0.8
  --pf-bias-weight 1
  --pf-use-uturn-nodes 1
  --pf-fix-bounding-box 1
  --pf-lut-pin-swap 1
  --pf-filter-local-access 1
  --pf-dbb-enabled 1
  --pf-dbb-margin-x 2
  --pf-dbb-margin-y 5
  --pf-dbb-relax-per-iter 1
  --pf-dbb-max-active-iter 8
)

extract_stats() {
  local log="$1"
  local core_time astar_time iters total_wl overused converged
  core_time=$(grep -oP 'pf-core total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  astar_time=$(grep -oP 'pf-astar total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  iters=$(grep -oP 'iters=\K[0-9]+' "$log" | tail -1 || echo "0")
  total_wl=$(grep -oP 'Total wirelength: \K[0-9]+' "$log" | tail -1 || echo "0")
  overused=$(grep -oP 'overused_nodes=\K[0-9]+' "$log" | tail -1 || echo "0")
  converged=$(grep -oP 'converged=\K[0-9]+' "$log" | tail -1 || echo "0")
  echo "$core_time,$astar_time,$iters,$total_wl,$overused,$converged"
}

######################################################################
# Setup
######################################################################
mkdir -p "$OUT_DIR"
echo "======================================================================"
echo "  GV A/B Benchmark  —  $(date)"
echo "  Binary: $ETROUTE"
echo "  Circuits: ${#CIRCUITS[@]}"
echo "  Output: $OUT_DIR"
echo "======================================================================"
echo ""

# CSV header
CSV="$OUT_DIR/results.csv"
echo "circuit,config,core_time,astar_time,iters,total_wl,overused,converged" > "$CSV"

# Summary table
SUMMARY="$OUT_DIR/summary.txt"
printf "%-25s | %10s %10s %5s %12s | %10s %10s %5s %12s | %7s\n" \
  "circuit" "BL_core" "BL_astar" "BL_it" "BL_wl" \
  "GV_core" "GV_astar" "GV_it" "GV_wl" "delta" > "$SUMMARY"
printf "%s\n" "$(printf '%.0s-' {1..130})" >> "$SUMMARY"

######################################################################
# Run
######################################################################
for circ in "${CIRCUITS[@]}"; do
  unrouted="$ROOT/${circ}_unrouted.phys"
  rwg_bin="$RWGRAPH_DIR/rwgraph_${circ}.bin"
  rwg_conns="$RWGRAPH_DIR/rwgraph_${circ}_conns.csv"

  if [[ ! -f "$unrouted" ]]; then
    echo "[SKIP] $circ: missing $unrouted"
    continue
  fi
  if [[ ! -f "$rwg_bin" ]]; then
    echo "[SKIP] $circ: missing $rwg_bin"
    continue
  fi

  echo "================================================================"
  echo "  Circuit: $circ"
  echo "================================================================"

  # --- Baseline (DBB only, GV off) ---
  echo "  [1/2] Baseline (DBB only) ..."
  bl_log="$OUT_DIR/${circ}_baseline.log"
  bl_phys="$OUT_DIR/${circ}_baseline.phys"
  bl_csv="$OUT_DIR/${circ}_baseline_route.csv"

  "$ETROUTE" \
    --device "$DEVICE" \
    --in "$unrouted" \
    --out "$bl_phys" \
    --pf-rwgraph "$rwg_bin" \
    --pf-rwgraph-conns "$rwg_conns" \
    --pf-route-out "$bl_csv" \
    "${COMMON_ARGS[@]}" \
    --pf-gv-enabled 0 \
    2>&1 | tee "$bl_log" | grep -E 'pf-core|pf-astar|Total wirelength|converged'

  bl_stats=$(extract_stats "$bl_log")
  echo "$circ,baseline,$bl_stats" >> "$CSV"
  echo ""

  # --- GV-enabled ---
  echo "  [2/2] GV-enabled (DBB + GV) ..."
  gv_log="$OUT_DIR/${circ}_gv.log"
  gv_phys="$OUT_DIR/${circ}_gv.phys"
  gv_csv="$OUT_DIR/${circ}_gv_route.csv"

  "$ETROUTE" \
    --device "$DEVICE" \
    --in "$unrouted" \
    --out "$gv_phys" \
    --pf-rwgraph "$rwg_bin" \
    --pf-rwgraph-conns "$rwg_conns" \
    --pf-route-out "$gv_csv" \
    "${COMMON_ARGS[@]}" \
    --pf-gv-enabled 1 \
    --pf-gv-sigma 2.0 \
    --pf-gv-pred-weight 0.10 \
    --pf-gv-min-discount 0.80 \
    --pf-gv-max-sinks 20 \
    --pf-gv-min-sinks 5 \
    --pf-gv-max-active-iter 5 \
    2>&1 | tee "$gv_log" | grep -E 'pf-core|pf-astar|Total wirelength|converged|gv_active|gv_built'

  gv_stats=$(extract_stats "$gv_log")
  echo "$circ,gv,$gv_stats" >> "$CSV"
  echo ""

  # --- Compute delta ---
  bl_core=$(echo "$bl_stats" | cut -d, -f1)
  gv_core=$(echo "$gv_stats" | cut -d, -f1)
  bl_astar=$(echo "$bl_stats" | cut -d, -f2)
  gv_astar=$(echo "$gv_stats" | cut -d, -f2)
  bl_iters=$(echo "$bl_stats" | cut -d, -f3)
  gv_iters=$(echo "$gv_stats" | cut -d, -f3)
  bl_wl=$(echo "$bl_stats" | cut -d, -f4)
  gv_wl=$(echo "$gv_stats" | cut -d, -f4)

  delta=$(python3 -c "bl=$bl_core; gv=$gv_core; print(f'{(gv-bl)/bl*100:+.1f}%' if bl>0 else 'N/A')" 2>/dev/null || echo "N/A")

  printf "%-25s | %10s %10s %5s %12s | %10s %10s %5s %12s | %7s\n" \
    "$circ" "$bl_core" "$bl_astar" "$bl_iters" "$bl_wl" \
    "$gv_core" "$gv_astar" "$gv_iters" "$gv_wl" "$delta" >> "$SUMMARY"

  echo "  >> $circ: BL=${bl_core}s  GV=${gv_core}s  delta=$delta"
  echo ""
done

echo ""
echo "======================================================================"
echo "  SUMMARY"
echo "======================================================================"
cat "$SUMMARY"
echo ""
echo "Full CSV: $CSV"
echo "Logs: $OUT_DIR/"
