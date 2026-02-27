#!/bin/bash
set -e

# ============================================================================
# GV Parameter Sweep Script for ETRoute_merge
#
# Usage:
#   ./run_gv_sweep.sh                    # Run all experiments
#   ./run_gv_sweep.sh --circuits "rosetta_fd vtr_mcml"  # Subset of circuits
#   ./run_gv_sweep.sh --mode gv_only     # GV only (no DBB)
#   ./run_gv_sweep.sh --mode dbb_gv      # DBB + GV combined
#   ./run_gv_sweep.sh --mode baseline    # Baseline (no DBB, no GV)
#   ./run_gv_sweep.sh --sweep pred_weight # Sweep a specific parameter
# ============================================================================

# Paths
CONTEST="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
OUTDIR="/media/lyz/DataDisk/FPGA24_base/experiments/ETRoute_merge_ex/gv_sweep"
ETROUTE="$CONTEST/routers/etroute_merge/build-release/etroute"
mkdir -p "$OUTDIR"
cd "$CONTEST"

# --- Default parameters ---
MODE="gv_only"
SWEEP_PARAM=""
CIRCUIT_LIST=""

# GV defaults (ETRoute-calibrated)
GV_SIGMA=3.0
GV_EDGE_WEIGHT=2.0
GV_PRED_WEIGHT=0.08
GV_MIN_DISCOUNT=0.85
GV_MAX_SINKS=30
GV_MIN_SINKS=3
GV_MAX_ACTIVE_ITER=4
GV_FIELD_ITER_DECAY=0.25
GV_CONG_PENALTY=0.50
GV_FANOUT_LIMIT=128

# DBB defaults (v2b conservative)
DBB_MARGIN_X=2
DBB_MARGIN_Y=5
DBB_RELAX=1
DBB_MAX_ITER=8
DBB_FANOUT=64

# --- Parse arguments ---
while [[ $# -gt 0 ]]; do
  case $1 in
    --mode) MODE="$2"; shift 2;;
    --sweep) SWEEP_PARAM="$2"; shift 2;;
    --circuits) CIRCUIT_LIST="$2"; shift 2;;
    --sigma) GV_SIGMA="$2"; shift 2;;
    --pred-weight) GV_PRED_WEIGHT="$2"; shift 2;;
    --min-discount) GV_MIN_DISCOUNT="$2"; shift 2;;
    --max-sinks) GV_MAX_SINKS="$2"; shift 2;;
    --max-active-iter) GV_MAX_ACTIVE_ITER="$2"; shift 2;;
    --edge-weight) GV_EDGE_WEIGHT="$2"; shift 2;;
    --field-iter-decay) GV_FIELD_ITER_DECAY="$2"; shift 2;;
    --fanout-limit) GV_FANOUT_LIMIT="$2"; shift 2;;
    --outdir) OUTDIR="$2"; mkdir -p "$OUTDIR"; shift 2;;
    *) echo "Unknown arg: $1"; exit 1;;
  esac
done

# All 13 FPGA24 circuits
ALL_CIRCUITS=(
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

# Quick subset for fast iteration
QUICK_CIRCUITS=(rosetta_fd vtr_mcml boom_soc vtr_lu64peeng boom_med_pb ispd16_example2)

if [ -n "$CIRCUIT_LIST" ]; then
  IFS=' ' read -ra CIRCUITS <<< "$CIRCUIT_LIST"
else
  CIRCUITS=("${ALL_CIRCUITS[@]}")
fi

COMMON_ARGS="--pathfinder 1 --stats 1 --pf-max-iters 150 --pf-initial-pres-fac 0.5 --pf-pres-mult 2 --pf-hist-fac 1 --pf-wirelength-weight 0.8 --pf-bias-weight 1 --pf-use-uturn-nodes 1 --pf-fix-bounding-box 1 --pf-lut-pin-swap 1 --pf-filter-local-access 1"

# --- Build mode-specific args ---
build_args() {
  local gv_args=""
  local dbb_args=""

  case $MODE in
    baseline)
      dbb_args="--pf-dbb-enabled 0"
      gv_args="--pf-gv-enabled 0"
      ;;
    dbb_only)
      dbb_args="--pf-dbb-enabled 1 --pf-dbb-margin-x $DBB_MARGIN_X --pf-dbb-margin-y $DBB_MARGIN_Y --pf-dbb-relax-per-iter $DBB_RELAX --pf-dbb-max-active-iter $DBB_MAX_ITER --pf-dbb-fanout-limit $DBB_FANOUT"
      gv_args="--pf-gv-enabled 0"
      ;;
    gv_only)
      dbb_args="--pf-dbb-enabled 0"
      gv_args="--pf-gv-enabled 1 --pf-gv-sigma $GV_SIGMA --pf-gv-edge-weight $GV_EDGE_WEIGHT --pf-gv-pred-weight $GV_PRED_WEIGHT --pf-gv-min-discount $GV_MIN_DISCOUNT --pf-gv-max-sinks $GV_MAX_SINKS --pf-gv-min-sinks $GV_MIN_SINKS --pf-gv-max-active-iter $GV_MAX_ACTIVE_ITER --pf-gv-field-iter-decay $GV_FIELD_ITER_DECAY --pf-gv-cong-penalty $GV_CONG_PENALTY --pf-gv-fanout-limit $GV_FANOUT_LIMIT"
      ;;
    dbb_gv)
      dbb_args="--pf-dbb-enabled 1 --pf-dbb-margin-x $DBB_MARGIN_X --pf-dbb-margin-y $DBB_MARGIN_Y --pf-dbb-relax-per-iter $DBB_RELAX --pf-dbb-max-active-iter $DBB_MAX_ITER --pf-dbb-fanout-limit $DBB_FANOUT"
      gv_args="--pf-gv-enabled 1 --pf-gv-sigma $GV_SIGMA --pf-gv-edge-weight $GV_EDGE_WEIGHT --pf-gv-pred-weight $GV_PRED_WEIGHT --pf-gv-min-discount $GV_MIN_DISCOUNT --pf-gv-max-sinks $GV_MAX_SINKS --pf-gv-min-sinks $GV_MIN_SINKS --pf-gv-max-active-iter $GV_MAX_ACTIVE_ITER --pf-gv-field-iter-decay $GV_FIELD_ITER_DECAY --pf-gv-cong-penalty $GV_CONG_PENALTY --pf-gv-fanout-limit $GV_FANOUT_LIMIT"
      ;;
    *)
      echo "Unknown mode: $MODE"; exit 1;;
  esac
  echo "$dbb_args $gv_args"
}

# --- Extract results from log ---
extract_results() {
  local log="$1"
  if [ ! -f "$log" ]; then
    echo "N/A N/A N/A N/A N/A"
    return
  fi
  local core_sec=$(grep "pf-core total_sec=" "$log" 2>/dev/null | awk -F'=' '{print $2}' || echo "N/A")
  local wl=$(grep "Total wirelength:" "$log" 2>/dev/null | awk -F': ' '{print $2}' | awk '{print $1}' || echo "N/A")
  local iters=$(grep "pf done" "$log" 2>/dev/null | grep -oP 'iters=\K[0-9]+' || echo "N/A")
  local gv_built=$(grep "gv_built=" "$log" 2>/dev/null | tail -1 | grep -oP 'gv_built=\K[0-9]+' || echo "0")
  local gv_active=$(grep "gv_active=" "$log" 2>/dev/null | head -1 | grep -oP 'gv_active=\K[0-9]+' || echo "0")
  echo "$core_sec $wl $iters $gv_built $gv_active"
}

# --- Run single experiment ---
run_one() {
  local circ="$1"
  local tag="$2"
  local extra_args="$3"
  local log="$OUTDIR/${circ}_${tag}.log"
  local phys="$OUTDIR/${circ}_${tag}.phys"
  local csv="$OUTDIR/${circ}_${tag}_route.csv"

  if [ -f "$log" ]; then
    echo "  [$tag] exists, skipping $circ"
    return
  fi

  echo "  [$tag] running $circ ..."
  $ETROUTE \
    --device xcvu3p.device \
    --in ${circ}_unrouted.phys \
    --out "$phys" \
    $COMMON_ARGS \
    --pf-rwgraph ${RWGRAPH_DIR}/rwgraph_${circ}.bin \
    --pf-rwgraph-conns ${RWGRAPH_DIR}/rwgraph_${circ}_conns.csv \
    --pf-route-out "$csv" \
    $extra_args \
    2>&1 | tee "$log" | grep -E "pf-core total|Total wirelength|pf done|gv_active"
}

# --- Parameter sweep mode ---
run_sweep() {
  local param="$1"
  local values
  case $param in
    pred_weight)     values=(0.03 0.05 0.08 0.10 0.15 0.20 0.30);;
    min_discount)    values=(0.60 0.70 0.80 0.85 0.90 0.95);;
    sigma)           values=(1.5 2.0 3.0 4.0 5.0);;
    max_active_iter) values=(2 3 4 5 8);;
    edge_weight)     values=(1.0 2.0 3.0 4.0);;
    max_sinks)       values=(10 20 30 50);;
    *)               echo "Unknown sweep param: $param"; exit 1;;
  esac

  local summary="$OUTDIR/sweep_${param}_summary.csv"
  echo "circuit,${param},core_sec,wirelength,iters,gv_built" > "$summary"

  for val in "${values[@]}"; do
    case $param in
      pred_weight)     GV_PRED_WEIGHT=$val;;
      min_discount)    GV_MIN_DISCOUNT=$val;;
      sigma)           GV_SIGMA=$val;;
      max_active_iter) GV_MAX_ACTIVE_ITER=$val;;
      edge_weight)     GV_EDGE_WEIGHT=$val;;
      max_sinks)       GV_MAX_SINKS=$val;;
    esac

    local mode_args=$(build_args)
    local tag="${MODE}_${param}${val}"

    for circ in "${CIRCUITS[@]}"; do
      run_one "$circ" "$tag" "$mode_args"
      local log="$OUTDIR/${circ}_${tag}.log"
      read core_sec wl iters gv_built gv_active <<< $(extract_results "$log")
      echo "$circ,$val,$core_sec,$wl,$iters,$gv_built" >> "$summary"
    done
  done

  echo ""
  echo "=== Sweep results: $summary ==="
  column -t -s',' "$summary"
}

# --- Main execution ---
if [ -n "$SWEEP_PARAM" ]; then
  echo "=== Parameter sweep: $SWEEP_PARAM (mode=$MODE) ==="
  run_sweep "$SWEEP_PARAM"
else
  echo "=== Single run: mode=$MODE ==="
  local_args=$(build_args)
  summary="$OUTDIR/${MODE}_summary.csv"
  echo "circuit,mode,core_sec,wirelength,iters,gv_built,gv_active" > "$summary"

  for circ in "${CIRCUITS[@]}"; do
    run_one "$circ" "$MODE" "$local_args"
    log="$OUTDIR/${circ}_${MODE}.log"
    read core_sec wl iters gv_built gv_active <<< $(extract_results "$log")
    echo "$circ,$MODE,$core_sec,$wl,$iters,$gv_built,$gv_active" >> "$summary"
  done

  echo ""
  echo "=== Results: $summary ==="
  column -t -s',' "$summary"

  # Compare with baseline if available
  bl_summary="$OUTDIR/baseline_summary.csv"
  if [ -f "$bl_summary" ] && [ "$MODE" != "baseline" ]; then
    echo ""
    echo "=== Comparison vs baseline ==="
    printf "%-28s %10s %10s %8s %12s %12s %8s\n" \
      "circuit" "BL_sec" "${MODE}_sec" "ΔT(%)" "BL_wl" "${MODE}_wl" "ΔWL(%)"
    echo "--------------------------------------------------------------------------------------------"
    for circ in "${CIRCUITS[@]}"; do
      bl_line=$(grep "^$circ," "$bl_summary" 2>/dev/null || echo "")
      cur_line=$(grep "^$circ," "$summary" 2>/dev/null || echo "")
      if [ -n "$bl_line" ] && [ -n "$cur_line" ]; then
        bl_sec=$(echo "$bl_line" | cut -d',' -f3)
        cur_sec=$(echo "$cur_line" | cut -d',' -f3)
        bl_wl=$(echo "$bl_line" | cut -d',' -f4)
        cur_wl=$(echo "$cur_line" | cut -d',' -f4)
        if [ "$bl_sec" != "N/A" ] && [ "$cur_sec" != "N/A" ]; then
          dt=$(echo "scale=1; ($cur_sec - $bl_sec) * 100 / $bl_sec" | bc 2>/dev/null || echo "N/A")
          dwl=$(echo "scale=2; ($cur_wl - $bl_wl) * 100 / $bl_wl" | bc 2>/dev/null || echo "N/A")
          printf "%-28s %10s %10s %7s%% %12s %12s %7s%%\n" \
            "$circ" "$bl_sec" "$cur_sec" "$dt" "$bl_wl" "$cur_wl" "$dwl"
        fi
      fi
    done
  fi
fi
