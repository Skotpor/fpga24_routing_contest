#!/bin/bash
# Benchmark different topo configurations across multiple circuits
# Compares: baseline (no topo) vs direction-only vs corridor variants

ROUTER_DIR="/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest/routers/etroute_all"
CONTEST_DIR="/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest"
RWGRAPH_DIR="/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph"
DEVICE="$CONTEST_DIR/xcvu3p.device"
ETROUTE="$ROUTER_DIR/build-release/etroute"
TOPO_EMB="$ROUTER_DIR/xcvu3p_v3_infonce.topo_emb"
OUTDIR="/tmp/topo_benchmark_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$OUTDIR"

# Circuits to test
CIRCUITS=(
  "logicnets_jscl"
  "boom_med_pb"
  "koios_dla_like_large"
  "corundum_25g"
  "finn_radioml"
  "rosetta_fd"
  "mlcad_d181_lefttwo3rds"
)

# CSV header
RESULTS="$OUTDIR/results.csv"
echo "circuit,config,iters,wirelength,astar_sec,total_sec,topo_filter_total,topo_pass_total" > "$RESULTS"

echo "=== Topo Configuration Benchmark ==="
echo "Output dir: $OUTDIR"
echo ""

run_config() {
  local circuit="$1"
  local config_name="$2"
  local extra_args="$3"
  
  local PHYS="$CONTEST_DIR/${circuit}_unrouted.phys"
  local RWGRAPH="$RWGRAPH_DIR/rwgraph_${circuit}.bin"
  local CONNS="$RWGRAPH_DIR/rwgraph_${circuit}_conns.csv"
  local LOG="$OUTDIR/${circuit}_${config_name}.log"
  local OUT_PHYS="/tmp/_bench_out.phys"
  local ROUTE_PHYS="/tmp/_bench_route.phys"
  
  echo -n "  $config_name ... "
  
  $ETROUTE \
    --device "$DEVICE" \
    --in "$PHYS" \
    --out "$OUT_PHYS" \
    --pathfinder 1 \
    --pf-rwgraph "$RWGRAPH" \
    --pf-rwgraph-conns "$CONNS" \
    --pf-route-out "$ROUTE_PHYS" \
    $extra_args \
    > "$LOG" 2>&1 || true
  
  # Extract metrics
  local wl=$(grep "Total wirelength:" "$LOG" 2>/dev/null | head -1 | grep -oP 'wirelength: \K[0-9]+' || echo "0")
  local astar_sec=$(grep "pf-astar total_sec" "$LOG" 2>/dev/null | grep -oP 'total_sec=\K[0-9.]+' || echo "0")
  local total_sec=$(grep "pf runtime sec" "$LOG" 2>/dev/null | grep -oP 'sec=\K[0-9.]+' || echo "0")
  local iters=$(grep -c "pf-astar iter=" "$LOG" 2>/dev/null || echo "0")
  local topo_filter_total=$(grep "pf-astar iter=" "$LOG" 2>/dev/null | grep -oP 'topo_filter=\K[0-9]+' | paste -sd+ | bc 2>/dev/null || echo "0")
  local topo_pass_total=$(grep "pf-astar iter=" "$LOG" 2>/dev/null | grep -oP 'topo_pass=\K[0-9]+' | paste -sd+ | bc 2>/dev/null || echo "0")
  
  # If WL is still 0, try extracting total_pips from pf done line
  if [ "$wl" = "0" ] || [ -z "$wl" ]; then
    wl=$(grep "pf done" "$LOG" 2>/dev/null | grep -oP 'total_pips=\K[0-9]+' || echo "0")
  fi
  
  echo "iters=$iters WL=$wl astar=${astar_sec}s total=${total_sec}s filter=$topo_filter_total"
  echo "$circuit,$config_name,$iters,$wl,$astar_sec,$total_sec,$topo_filter_total,$topo_pass_total" >> "$RESULTS"
  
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

  echo "--- Circuit: $circuit ---"
  
  # Config 1: baseline (no topo)
  run_config "$circuit" "baseline" ""
  
  # Config 2: direction-only (default topo, no corridor)
  run_config "$circuit" "dir_only" "--topo-emb $TOPO_EMB"
  
  # Config 3: corridor active iters 1-3
  run_config "$circuit" "corridor_i3" "--topo-emb $TOPO_EMB --topo-corridor-max-iter 3"
  
  # Config 4: corridor all iters
  run_config "$circuit" "corridor_all" "--topo-emb $TOPO_EMB --topo-corridor-max-iter 40"
  
  echo ""
done

echo "=== Results ==="
echo ""

# Print summary table
python3 << 'PYEOF'
import csv, math, sys, os

outdir = os.environ.get("OUTDIR", "/tmp")
results_file = os.path.join(outdir, "results.csv") if os.path.isdir(outdir) else outdir

# Find the CSV
import glob
csvs = glob.glob("/tmp/topo_benchmark_*/results.csv")
if csvs:
    results_file = sorted(csvs)[-1]  # latest

results = {}
with open(results_file) as f:
    reader = csv.DictReader(f)
    for r in reader:
        circuit = r['circuit']
        config = r['config']
        if circuit not in results:
            results[circuit] = {}
        results[circuit][config] = r

configs = ['baseline', 'dir_only', 'corridor_i3', 'corridor_all']
config_labels = {'baseline': 'Baseline', 'dir_only': 'Dir Only', 'corridor_i3': 'Corr i1-3', 'corridor_all': 'Corr All'}
print(f"{'Circuit':<26} {'Config':<12} {'Iters':>5} {'WL':>9} {'WL delta%':>9} {'A*sec':>7} {'Speedup':>8} {'Filtered':>10}")
print("-" * 97)

for circuit in sorted(results.keys()):
    bl = results[circuit].get('baseline')
    if not bl:
        continue
    bl_wl = int(bl['wirelength']) if bl['wirelength'] else 0
    bl_astar = float(bl['astar_sec']) if bl['astar_sec'] else 0
    for config in configs:
        r = results[circuit].get(config)
        if not r:
            continue
        wl = int(r['wirelength']) if r['wirelength'] else 0
        astar = float(r['astar_sec']) if r['astar_sec'] else 0
        wl_delta = (wl - bl_wl) / bl_wl * 100 if bl_wl > 0 else 0
        speedup = bl_astar / astar if astar > 0 else 0
        filtered = r.get('topo_filter_total', '0')
        
        marker = ""
        if config != 'baseline':
            if abs(wl_delta) < 0.5:
                marker = " OK"
            else:
                marker = " !!"
        
        print(f"{circuit:<26} {config_labels.get(config, config):<12} {r['iters']:>5} {wl:>9} {wl_delta:>+9.3f} {astar:>7.1f} {speedup:>7.3f}x {filtered:>10}{marker}")
    print()

# Aggregate
print("=" * 97)
print("AGGREGATE (geometric mean speedup, arithmetic mean WL delta)")
print()
for config in configs[1:]:
    speedups = []
    wl_deltas = []
    for circuit in results:
        bl = results[circuit].get('baseline')
        r = results[circuit].get(config)
        if not bl or not r:
            continue
        bl_wl = int(bl['wirelength']) if bl['wirelength'] else 0
        bl_astar = float(bl['astar_sec']) if bl['astar_sec'] else 0
        wl = int(r['wirelength']) if r['wirelength'] else 0
        astar = float(r['astar_sec']) if r['astar_sec'] else 0
        if bl_astar > 0 and astar > 0 and bl_wl > 0:
            speedups.append(bl_astar / astar)
            wl_deltas.append((wl - bl_wl) / bl_wl * 100)
    
    if speedups:
        geo_sp = math.exp(sum(math.log(s) for s in speedups) / len(speedups))
        avg_wl = sum(wl_deltas) / len(wl_deltas)
        ok = "OK (<0.5%)" if abs(avg_wl) < 0.5 else "!!"
        print(f"  {config_labels.get(config, config):<12} N={len(speedups):>2}  GeoMean Speedup: {geo_sp:.4f}x  Avg WL delta: {avg_wl:+.3f}%  {ok}")
PYEOF

echo ""
echo "Done. Results: $RESULTS"
echo "Logs in: $OUTDIR/"
