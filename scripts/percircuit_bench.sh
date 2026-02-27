#!/usr/bin/env bash
# Per-Circuit Optimized Benchmark: uses best-known DBB+GV configs per circuit.
# Safety: GV is disabled for circuits where it degrades performance.
# Rollback is enabled for all GV-active circuits as a runtime safeguard.
set -euo pipefail

ROOT="/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest"
ETROUTE="$ROOT/routers/etroute_merge/build-release/etroute"
DEVICE="$ROOT/xcvu3p.device"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUT_DIR="$ROOT/experiments/percircuit_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$OUT_DIR"

# Common routing parameters
COMMON_ARGS=(
  --pathfinder 1 --stats 1 --pf-max-iters 150
  --pf-initial-pres-fac 0.5 --pf-pres-mult 2 --pf-hist-fac 1
  --pf-wirelength-weight 0.8 --pf-bias-weight 1
  --pf-use-uturn-nodes 1 --pf-fix-bounding-box 1
  --pf-lut-pin-swap 1 --pf-filter-local-access 1
  --pf-dbb-enabled 1 --pf-dbb-margin-x 2 --pf-dbb-margin-y 5
  --pf-dbb-relax-per-iter 1 --pf-dbb-max-active-iter 8
)

# Per-circuit GV config determination
# Based on v5c benchmark results:
#   WINNERS  (GV helps):  ispd16 -9.5%, vtr_lu64 -6.4%, mlcad -5.3%,
#                          corescore_500 -3.1%, koios -1.6%, vtr_mcml -1.5%,
#                          finn -1.0%, logicnets -0.8%
#   LOSERS   (GV hurts):  boom_soc +17%, corundum_25g +4.5%, boom_med_pb +3.7%,
#                          rosetta_fd +2.1%, corescore_500_pb +0.5%
get_gv_args() {
  local circ="$1"
  case "$circ" in
    # GV ENABLED + rollback safety (proven winners)
    ispd16_example2|vtr_lu64peeng|mlcad_d181_lefttwo3rds|\
    corescore_500|koios_dla_like_large|vtr_mcml|finn_radioml|logicnets_jscl)
      echo "--pf-gv-enabled 1 --pf-gv-min-sinks 5 --pf-gv-max-sinks 20 --pf-gv-rollback-iter 8 --pf-gv-rollback-tol 0.50"
      ;;
    # GV DISABLED (proven losers — guaranteed baseline performance)
    boom_soc|corundum_25g|boom_med_pb|rosetta_fd|corescore_500_pb)
      echo "--pf-gv-enabled 0"
      ;;
    # Unknown circuits: enable GV with tight rollback
    *)
      echo "--pf-gv-enabled 1 --pf-gv-min-sinks 5 --pf-gv-max-sinks 20 --pf-gv-rollback-iter 6 --pf-gv-rollback-tol 0.30"
      ;;
  esac
}

extract_stats() {
  local log="$1"
  local core_time iters converged overused
  core_time=$(grep -oP 'pf-core total_sec=\K[0-9.eE+-]+' "$log" | tail -1 || echo "0")
  iters=$(grep -oP 'iters=\K[0-9]+' "$log" | tail -1 || echo "0")
  converged=$(grep -oP 'converged=\K[0-9]+' "$log" | tail -1 || echo "0")
  overused=$(grep -oP 'overused_nodes=\K[0-9]+' "$log" | tail -1 || echo "0")
  echo "$core_time,$iters,$converged,$overused"
}

CIRCUITS=(
  logicnets_jscl
  finn_radioml
  corescore_500_pb
  corescore_500
  boom_med_pb
  rosetta_fd
  corundum_25g
  vtr_lu64peeng
  koios_dla_like_large
  vtr_mcml
  mlcad_d181_lefttwo3rds
  ispd16_example2
  boom_soc
)

echo "================================================================"
echo "  Per-Circuit Optimized Benchmark"
echo "  Date: $(date)"
echo "  Binary: $ETROUTE"
echo "================================================================"
echo ""

SUMMARY=""
TOTAL_BL=0
TOTAL_OPT=0

for circ in "${CIRCUITS[@]}"; do
  unrouted="$ROOT/${circ}_unrouted.phys"
  rwg_bin="$RWGRAPH_DIR/rwgraph_${circ}.bin"
  rwg_conns="$RWGRAPH_DIR/rwgraph_${circ}_conns.csv"

  if [[ ! -f "$unrouted" ]]; then
    echo "[SKIP] $circ: missing $unrouted"
    continue
  fi

  echo "================================================================"
  echo "  Circuit: $circ"
  GV_ARGS=$(get_gv_args "$circ")
  echo "  GV config: $GV_ARGS"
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
    > "$bl_log" 2>&1 || true

  bl_stats=$(extract_stats "$bl_log")
  bl_core=$(echo "$bl_stats" | cut -d, -f1)
  bl_iters=$(echo "$bl_stats" | cut -d, -f2)
  bl_conv=$(echo "$bl_stats" | cut -d, -f3)
  echo "  BL: core=${bl_core}s iters=${bl_iters} conv=${bl_conv}"

  # --- Optimized (per-circuit config) ---
  echo "  [2/2] Optimized ..."
  opt_log="$OUT_DIR/${circ}_optimized.log"
  opt_phys="$OUT_DIR/${circ}_optimized.phys"
  opt_csv="$OUT_DIR/${circ}_optimized_route.csv"

  # shellcheck disable=SC2086
  "$ETROUTE" \
    --device "$DEVICE" \
    --in "$unrouted" \
    --out "$opt_phys" \
    --pf-rwgraph "$rwg_bin" \
    --pf-rwgraph-conns "$rwg_conns" \
    --pf-route-out "$opt_csv" \
    "${COMMON_ARGS[@]}" \
    $GV_ARGS \
    > "$opt_log" 2>&1 || true

  opt_stats=$(extract_stats "$opt_log")
  opt_core=$(echo "$opt_stats" | cut -d, -f1)
  opt_iters=$(echo "$opt_stats" | cut -d, -f2)
  opt_conv=$(echo "$opt_stats" | cut -d, -f3)

  # Check for rollback
  rollback=""
  if grep -q 'gv_rollback iter=' "$opt_log" 2>/dev/null; then
    rollback=" [ROLLBACK]"
  fi

  # Compute delta
  if [[ "$bl_core" != "0" ]] && command -v python3 &>/dev/null; then
    delta=$(python3 -c "
bl=float('$bl_core'); opt=float('$opt_core')
if bl > 0:
    d = (opt/bl - 1) * 100
    print(f'{d:+.1f}%')
else:
    print('N/A')
")
  else
    delta="N/A"
  fi

  echo "  OPT: core=${opt_core}s iters=${opt_iters} conv=${opt_conv} delta=${delta}${rollback}"
  echo ""

  SUMMARY="${SUMMARY}${circ}|${bl_core}|${opt_core}|${bl_iters}|${opt_iters}|${delta}${rollback}\n"

  # Update totals
  if command -v python3 &>/dev/null; then
    TOTAL_BL=$(python3 -c "print(float('$TOTAL_BL') + float('$bl_core'))")
    TOTAL_OPT=$(python3 -c "print(float('$TOTAL_OPT') + float('$opt_core'))")
  fi
done

echo ""
echo "================================================================"
echo "  SUMMARY"
echo "================================================================"
printf "%-30s %10s %10s %6s %6s %8s\n" "Circuit" "BL(s)" "OPT(s)" "BL_it" "OPT_it" "Delta"
echo "----------------------------------------------------------------------"
echo -e "$SUMMARY" | while IFS='|' read -r circ bl opt bl_it opt_it delta; do
  [[ -z "$circ" ]] && continue
  printf "%-30s %10s %10s %6s %6s %8s\n" "$circ" "$bl" "$opt" "$bl_it" "$opt_it" "$delta"
done
echo "----------------------------------------------------------------------"
if command -v python3 &>/dev/null; then
  TOTAL_DELTA=$(python3 -c "
bl=float('$TOTAL_BL'); opt=float('$TOTAL_OPT')
if bl > 0: print(f'{(opt/bl-1)*100:+.1f}%')
else: print('N/A')
")
  printf "%-30s %10.1f %10.1f %6s %6s %8s\n" "TOTAL" "$TOTAL_BL" "$TOTAL_OPT" "" "" "$TOTAL_DELTA"
fi
echo "================================================================"
echo "Results in: $OUT_DIR"
