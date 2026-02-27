#!/bin/bash
# Fair A/B benchmark: baseline vs optimized on logicnets_jscl
# Usage: bash ab_bench_fair.sh <binary_path> <tag> <num_runs>
set -euo pipefail

BINARY="$1"
TAG="$2"
NRUNS="${3:-5}"

WS="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
DEVICE="$WS/xcvu3p.device"
INFILE="$WS/logicnets_jscl_unrouted.phys"
RWGRAPH="/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/rwgraph/rwgraph_logicnets_jscl.bin"
RWGRAPH_CONNS="/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/rwgraph/rwgraph_logicnets_jscl_conns.csv"
OUTDIR="/tmp/ab_bench_${TAG}"
mkdir -p "$OUTDIR"

echo "=== A/B Benchmark: $TAG ==="
echo "Binary: $BINARY"
echo "Runs: $NRUNS"
echo ""

for i in $(seq 1 "$NRUNS"); do
    OUTFILE="$OUTDIR/out_${i}.phys"
    LOGFILE="$OUTDIR/log_${i}.txt"
    echo "--- Run $i/$NRUNS ---"
    "$BINARY" \
        --device "$DEVICE" \
        --in "$INFILE" \
        --out "$OUTFILE" \
        --pathfinder 1 \
        --stats 1 \
        --pf-rwgraph "$RWGRAPH" \
        --pf-rwgraph-conns "$RWGRAPH_CONNS" \
        --pf-route-out "$OUTDIR/route_${i}.csv" \
        --pf-max-iters 150 \
        2>&1 | tee "$LOGFILE"
    
    # Extract astar time
    astar_sec=$(grep -oP 'pf-astar total_sec=\K[0-9.]+' "$LOGFILE" || echo "N/A")
    pf_sec=$(grep -oP 'pf done.*sec=\K[0-9.]+' "$LOGFILE" || echo "N/A")
    pops=$(grep -oP 'total_pops=\K[0-9]+' "$LOGFILE" || echo "N/A")
    pushes=$(grep -oP 'total_pushes=\K[0-9]+' "$LOGFILE" || echo "N/A")
    wl=$(grep -oP 'wirelength=\K[0-9]+' "$LOGFILE" || echo "N/A")
    echo "  astar_sec=$astar_sec  pf_sec=$pf_sec  pops=$pops  pushes=$pushes  wl=$wl"
    echo "$i,$astar_sec,$pf_sec,$pops,$pushes,$wl" >> "$OUTDIR/results.csv"
done

echo ""
echo "=== Summary ($TAG) ==="
echo "run,astar_sec,pf_sec,pops,pushes,wirelength"
cat "$OUTDIR/results.csv"
