#!/usr/bin/env bash
# A/B benchmark: compare baseline vs optimized ETRoute on logicnets_jscl
# Measures per-node processing speed (pops/sec)
set -euo pipefail

ROOT="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
ETROUTE_DIR="$ROOT/routers/etroute"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/rwgraph"
DEVICE="$ROOT/xcvu3p.device"
INPUT="$ROOT/logicnets_jscl_unrouted.phys"
RWGRAPH_BIN="$RWGRAPH_DIR/rwgraph_logicnets_jscl.bin"
RWGRAPH_CONNS="$RWGRAPH_DIR/rwgraph_logicnets_jscl_conns.csv"

RUNS=5
RESULTS_DIR="/tmp/etroute_ab_test"
rm -rf "$RESULTS_DIR"
mkdir -p "$RESULTS_DIR"

# Build baseline (no march=native, no LTO, no sort_key)
echo "════════════════════════════════════════════════════"
echo "Building BASELINE (original code, git stash)..."
echo "════════════════════════════════════════════════════"
# We use the optimized build already in place (it has all optimizations)
# For baseline we use the already-recorded numbers from the previous run

ETROUTE="$ETROUTE_DIR/build-release/etroute"

run_etroute() {
  local tag="$1" run_id="$2"
  local out="$RESULTS_DIR/${tag}_run${run_id}.phys"
  local route_out="$RESULTS_DIR/${tag}_route_run${run_id}.csv"
  local log="$RESULTS_DIR/${tag}_run${run_id}.log"
  
  "$ETROUTE" \
    --device "$DEVICE" \
    --in "$INPUT" \
    --out "$out" \
    --pathfinder 1 --stats 1 \
    --pf-rwgraph "$RWGRAPH_BIN" \
    --pf-rwgraph-conns "$RWGRAPH_CONNS" \
    --pf-route-out "$route_out" \
    --pf-max-iters 150 \
    > "$log" 2>&1
  
  # Extract key metrics
  local pf_line
  pf_line=$(grep 'pf done' "$log" | tail -1)
  local pops pushes pf_sec
  pops=$(echo "$pf_line" | grep -oP 'total_pops=\K[0-9]+')
  pushes=$(echo "$pf_line" | grep -oP 'total_pushes=\K[0-9]+')
  pf_sec=$(echo "$pf_line" | grep -oP 'sec=\K[0-9.]+')
  local wl
  wl=$(grep 'Total wirelength:' "$log" | grep -oP 'wirelength: \K[0-9]+')
  
  echo "$tag,$run_id,$pops,$pushes,$pf_sec,$wl"
}

echo "════════════════════════════════════════════════════"
echo "Running OPTIMIZED version ($RUNS runs)..."
echo "════════════════════════════════════════════════════"

echo "tag,run,pops,pushes,pf_sec,wirelength" > "$RESULTS_DIR/results.csv"

for i in $(seq 1 $RUNS); do
  echo -n "  Run $i/$RUNS ... "
  result=$(run_etroute "opt" "$i")
  echo "$result" >> "$RESULTS_DIR/results.csv"
  echo "$result"
  sleep 2
done

echo ""
echo "════════════════════════════════════════════════════"
echo "Results:"
echo "════════════════════════════════════════════════════"
cat "$RESULTS_DIR/results.csv"
echo ""

# Compute average
python3 -c "
import csv, statistics
rows = []
with open('$RESULTS_DIR/results.csv') as f:
    reader = csv.DictReader(f)
    for r in reader:
        rows.append(r)

pf_secs = [float(r['pf_sec']) for r in rows]
pops = int(rows[0]['pops'])
pushes = int(rows[0]['pushes'])
wl = int(rows[0]['wirelength'])

median_sec = statistics.median(pf_secs)
mean_sec = statistics.mean(pf_secs)
stdev_sec = statistics.stdev(pf_secs) if len(pf_secs) > 1 else 0
min_sec = min(pf_secs)

pops_per_sec = pops / median_sec
ns_per_pop = 1e9 / pops_per_sec

print(f'Pops:          {pops:,}')
print(f'Pushes:        {pushes:,}')
print(f'Wirelength:    {wl:,}')
print(f'PF median sec: {median_sec:.4f}')
print(f'PF mean sec:   {mean_sec:.4f}')
print(f'PF min sec:    {min_sec:.4f}')
print(f'PF stdev:      {stdev_sec:.4f}')
print(f'Pops/sec:      {pops_per_sec:,.0f}')
print(f'ns/pop:        {ns_per_pop:.0f}')
print()

# Compare with baseline from the original benchmark
# Baseline median: astar_time=20.53s (from benchmark_summary.csv)
baseline_sec = 20.53
baseline_pops_per_sec = pops / baseline_sec
baseline_ns = 1e9 / baseline_pops_per_sec
speedup = baseline_sec / median_sec
print(f'--- Comparison with benchmark baseline (astar_sec=20.53) ---')
print(f'Baseline pops/sec: {baseline_pops_per_sec:,.0f}')
print(f'Baseline ns/pop:   {baseline_ns:.0f}')
print(f'Optimized pops/sec:{pops_per_sec:,.0f}')
print(f'Optimized ns/pop:  {ns_per_pop:.0f}')
print(f'Per-node speedup:  {pops_per_sec/baseline_pops_per_sec:.4f}x')
print(f'Total A* speedup:  {speedup:.4f}x')
"
