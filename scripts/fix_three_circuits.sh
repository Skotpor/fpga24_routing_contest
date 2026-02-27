#!/bin/bash
set -euo pipefail

# Fix three ETRoute ALL circuits that have routing errors:
# 1. vtr_mcml      — hp=0, maxIter=150 (was converged=0 with default hp=0.15)
# 2. boom_soc      — dbb=off (was converged=0 due to DBB over-constraining)
# 3. mlcad_d181... — re-import only (C++ routing OK, old import had bugs)
#
# Pipeline per circuit:
#   Step 1: C++ ETRoute routing (skip for mlcad — reuse existing route_out.csv)
#   Step 2: Java ImportETRoute .phys → .phys
#   Step 3: Java CheckPhysNetlist → verify 0 errors
#   Step 4: Java ImportETRoute → generate .dcp (for Vivado timing extraction)

CONTEST_DIR="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
ETROUTE_BIN="$CONTEST_DIR/routers/etroute_all/build-release/etroute"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/rwgraph_v5"
TOPO_EMB="$CONTEST_DIR/routers/etroute_all/xcvu3p_v3_infonce.topo_emb"
DEVICE="$CONTEST_DIR/xcvu3p.device"

OUTPUT_DIR="$CONTEST_DIR/fix_three"
mkdir -p "$OUTPUT_DIR"

cd "$CONTEST_DIR"
CLASSPATH="build/classes/java/main:$(cat java-classpath.txt)"

echo "========================================="
echo " Fix Three Circuits — $(date)"
echo "========================================="

###############################################################################
# 1. vtr_mcml — fix: hp=0, maxIter=150
###############################################################################
fix_vtr_mcml() {
    local bench="vtr_mcml"
    local UNROUTED="${bench}_unrouted.phys"
    local NETLIST="${bench}.netlist"
    local RWGRAPH="$RWGRAPH_DIR/rwgraph_${bench}.bin"
    local CONNS="$RWGRAPH_DIR/rwgraph_${bench}_conns.csv"
    local NODEMAP="$RWGRAPH_DIR/rwgraph_${bench}.bin.nodemap"
    local ROUTE_OUT="$OUTPUT_DIR/${bench}_fix_route_out.csv"
    local TMP_PHYS="$OUTPUT_DIR/${bench}_fix_tmp.phys"
    local FINAL_PHYS="$OUTPUT_DIR/${bench}_fix.phys"
    
    echo ""
    echo "========================================="
    echo "[$bench] FIX: hp=0, maxIter=150"
    echo "========================================="
    
    # Step 1: C++ routing with hp=0
    if [ ! -f "$ROUTE_OUT" ]; then
        echo "  [1/3] C++ ETRoute routing (hp=0, maxIter=150)..."
        /usr/bin/time "$ETROUTE_BIN" \
            --device "$DEVICE" \
            --in "$UNROUTED" \
            --out "$TMP_PHYS" \
            --pathfinder 1 \
            --stats 1 \
            --pf-rwgraph "$RWGRAPH" \
            --pf-rwgraph-conns "$CONNS" \
            --pf-route-out "$ROUTE_OUT" \
            --pf-lut-pin-swap 1 \
            --pf-use-uturn-nodes 0 \
            --pf-fix-bounding-box 1 \
            --pf-lazy-graph 1 \
            --pf-hist-fac 0 \
            --pf-max-iters 150 \
            --topo-emb "$TOPO_EMB" \
            2>&1 | tee "$OUTPUT_DIR/${bench}_fix_etroute.log"
        echo "  Done routing."
    else
        echo "  [1/3] Skipping routing (route_out exists: $ROUTE_OUT)"
    fi
    
    # Step 2: ImportETRoute (use lightweight mode if nodemap exists, else full rebuild)
    if [ ! -f "$FINAL_PHYS" ]; then
        echo "  [2/3] ImportETRoute..."
        local IMPORT_ARGS=("$UNROUTED" "$ROUTE_OUT" "$FINAL_PHYS")
        if [ -f "$NODEMAP" ] && [ -f "$CONNS" ]; then
            IMPORT_ARGS+=("--nodemap" "$NODEMAP" "--connscsv" "$CONNS")
            echo "       Using lightweight mode (nodemap found)"
        else
            echo "       Using full graph rebuild mode (no nodemap)"
        fi
        java -Xmx80G -cp "$CLASSPATH" \
            com.xilinx.fpga24_routing_contest.ImportETRoute \
            "${IMPORT_ARGS[@]}" \
            2>&1 | tee "$OUTPUT_DIR/${bench}_fix_import.log"
        echo "  Done import."
    else
        echo "  [2/3] Skipping import (output exists)"
    fi
    
    # Step 3: Check
    echo "  [3/3] CheckPhysNetlist..."
    java -Xmx80G -cp "$CLASSPATH" \
        com.xilinx.fpga24_routing_contest.CheckPhysNetlist \
        "$NETLIST" "$FINAL_PHYS" "$UNROUTED" \
        2>&1 | tee "$OUTPUT_DIR/${bench}_fix_check.log"
    
    local errors=$(grep 'nets with routing errors' "$OUTPUT_DIR/${bench}_fix_check.log" | grep -oP '[0-9]+' | head -1)
    echo "  [$bench] routing_errors=$errors"
}

###############################################################################
# 2. boom_soc — fix: dbb=off (--pf-fix-bounding-box 0)
###############################################################################
fix_boom_soc() {
    local bench="boom_soc"
    local UNROUTED="${bench}_unrouted.phys"
    local NETLIST="${bench}.netlist"
    local RWGRAPH="$RWGRAPH_DIR/rwgraph_${bench}.bin"
    local CONNS="$RWGRAPH_DIR/rwgraph_${bench}_conns.csv"
    local NODEMAP="$RWGRAPH_DIR/rwgraph_${bench}.bin.nodemap"
    local ROUTE_OUT="$OUTPUT_DIR/${bench}_fix_route_out.csv"
    local TMP_PHYS="$OUTPUT_DIR/${bench}_fix_tmp.phys"
    local FINAL_PHYS="$OUTPUT_DIR/${bench}_fix.phys"
    
    echo ""
    echo "========================================="
    echo "[$bench] FIX: dbb=off (--pf-fix-bounding-box 0)"
    echo "========================================="
    
    # Step 1: C++ routing with dbb=off
    if [ ! -f "$ROUTE_OUT" ]; then
        echo "  [1/3] C++ ETRoute routing (dbb=off)..."
        /usr/bin/time "$ETROUTE_BIN" \
            --device "$DEVICE" \
            --in "$UNROUTED" \
            --out "$TMP_PHYS" \
            --pathfinder 1 \
            --stats 1 \
            --pf-rwgraph "$RWGRAPH" \
            --pf-rwgraph-conns "$CONNS" \
            --pf-route-out "$ROUTE_OUT" \
            --pf-lut-pin-swap 1 \
            --pf-use-uturn-nodes 0 \
            --pf-fix-bounding-box 0 \
            --pf-lazy-graph 1 \
            --topo-emb "$TOPO_EMB" \
            2>&1 | tee "$OUTPUT_DIR/${bench}_fix_etroute.log"
        echo "  Done routing."
    else
        echo "  [1/3] Skipping routing (route_out exists: $ROUTE_OUT)"
    fi
    
    # Step 2: ImportETRoute (use lightweight mode if nodemap exists)
    if [ ! -f "$FINAL_PHYS" ]; then
        echo "  [2/3] ImportETRoute..."
        local IMPORT_ARGS=("$UNROUTED" "$ROUTE_OUT" "$FINAL_PHYS")
        if [ -f "$NODEMAP" ] && [ -f "$CONNS" ]; then
            IMPORT_ARGS+=("--nodemap" "$NODEMAP" "--connscsv" "$CONNS")
            echo "       Using lightweight mode (nodemap found)"
        else
            echo "       Using full graph rebuild mode (no nodemap)"
        fi
        java -Xmx80G -cp "$CLASSPATH" \
            com.xilinx.fpga24_routing_contest.ImportETRoute \
            "${IMPORT_ARGS[@]}" \
            2>&1 | tee "$OUTPUT_DIR/${bench}_fix_import.log"
        echo "  Done import."
    else
        echo "  [2/3] Skipping import (output exists)"
    fi
    
    # Step 3: Check
    echo "  [3/3] CheckPhysNetlist..."
    java -Xmx80G -cp "$CLASSPATH" \
        com.xilinx.fpga24_routing_contest.CheckPhysNetlist \
        "$NETLIST" "$FINAL_PHYS" "$UNROUTED" \
        2>&1 | tee "$OUTPUT_DIR/${bench}_fix_check.log"
    
    local errors=$(grep 'nets with routing errors' "$OUTPUT_DIR/${bench}_fix_check.log" | grep -oP '[0-9]+' | head -1)
    echo "  [$bench] routing_errors=$errors"
}

###############################################################################
# 3. mlcad_d181_lefttwo3rds — fix: re-import with fixed ImportETRoute
###############################################################################
fix_mlcad() {
    local bench="mlcad_d181_lefttwo3rds"
    local UNROUTED="${bench}_unrouted.phys"
    local NETLIST="${bench}.netlist"
    local CONNS="$RWGRAPH_DIR/rwgraph_${bench}_conns.csv"
    local NODEMAP="$RWGRAPH_DIR/rwgraph_${bench}.bin.nodemap"
    # Reuse existing route_out from v5 run (C++ routing was fine)
    local ROUTE_OUT="/media/lyz/DataDisk/FPGA24_base/experiments/etroute_all_v5/${bench}_route_out.csv"
    local FINAL_PHYS="$OUTPUT_DIR/${bench}_fix.phys"
    
    echo ""
    echo "========================================="
    echo "[$bench] FIX: re-import with fixed ImportETRoute"
    echo "========================================="
    
    if [ ! -f "$ROUTE_OUT" ]; then
        echo "  ERROR: route_out.csv not found at $ROUTE_OUT"
        echo "  Need to re-run C++ routing first."
        return 1
    fi
    
    echo "  [1/3] Skipping C++ routing (reuse existing route_out.csv)"
    
    # Step 2: Re-import with current (fixed) ImportETRoute
    if [ ! -f "$FINAL_PHYS" ]; then
        echo "  [2/3] ImportETRoute (re-import with fixed code)..."
        java -Xmx80G -cp "$CLASSPATH" \
            com.xilinx.fpga24_routing_contest.ImportETRoute \
            "$UNROUTED" "$ROUTE_OUT" "$FINAL_PHYS" \
            --nodemap "$NODEMAP" \
            --connscsv "$CONNS" \
            2>&1 | tee "$OUTPUT_DIR/${bench}_fix_import.log"
        echo "  Done import."
    else
        echo "  [2/3] Skipping import (output exists)"
    fi
    
    # Step 3: Check
    echo "  [3/3] CheckPhysNetlist..."
    java -Xmx80G -cp "$CLASSPATH" \
        com.xilinx.fpga24_routing_contest.CheckPhysNetlist \
        "$NETLIST" "$FINAL_PHYS" "$UNROUTED" \
        2>&1 | tee "$OUTPUT_DIR/${bench}_fix_check.log"
    
    local errors=$(grep 'nets with routing errors' "$OUTPUT_DIR/${bench}_fix_check.log" | grep -oP '[0-9]+' | head -1)
    echo "  [$bench] routing_errors=$errors"
}

###############################################################################
# Run all three fixes
###############################################################################

# mlcad first (fastest — only re-import)
fix_mlcad

# vtr_mcml next (medium)
fix_vtr_mcml

# boom_soc last (largest)
fix_boom_soc

echo ""
echo "========================================="
echo " ALL DONE — $(date)"
echo "========================================="
echo ""
echo "=== SUMMARY ==="
for bench in mlcad_d181_lefttwo3rds vtr_mcml boom_soc; do
    errors=$(grep 'nets with routing errors' "$OUTPUT_DIR/${bench}_fix_check.log" 2>/dev/null | grep -oP '[0-9]+' | head -1 || echo "N/A")
    runtime=$(grep 'pf runtime' "$OUTPUT_DIR/${bench}_fix_etroute.log" 2>/dev/null | tail -1 | grep -oP 'sec=\K[0-9.]+' || echo "N/A")
    wl=$(grep 'Total wirelength' "$OUTPUT_DIR/${bench}_fix_etroute.log" 2>/dev/null | tail -1 | grep -oP 'wirelength: \K[0-9]+' || echo "N/A")
    echo "  $bench: time=${runtime}s  WL=$wl  errors=$errors"
done
