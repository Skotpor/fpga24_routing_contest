#!/usr/bin/env python3
"""
Analyze topo sweep benchmark results.
Generates summary tables showing speedup vs quality (wirelength) tradeoff.

Usage: python3 analyze_topo_sweep.py <results.csv>
"""

import csv
import math
import sys
import os
from collections import defaultdict

def load_results(path):
    results = {}  # {circuit: {config: row}}
    with open(path) as f:
        reader = csv.DictReader(f)
        for r in reader:
            circuit = r['circuit']
            config = r['config']
            if circuit not in results:
                results[circuit] = {}
            # Parse numeric fields
            row = {
                'iters': int(r.get('iters', 0) or 0),
                'wirelength': int(r.get('wirelength', 0) or 0),
                'astar_sec': float(r.get('astar_sec', 0) or 0),
                'total_sec': float(r.get('total_sec', 0) or 0),
                'topo_filter_total': int(r.get('topo_filter_total', 0) or 0),
                'topo_pass_total': int(r.get('topo_pass_total', 0) or 0),
            }
            results[circuit][config] = row
    return results


def print_per_circuit_table(results):
    """Print detailed per-circuit comparison."""
    configs_seen = set()
    for circ_data in results.values():
        configs_seen.update(circ_data.keys())
    configs_seen.discard('no_topo')
    configs = sorted(configs_seen)
    
    header = f"{'Circuit':<24} {'Config':<20} {'It':>3} {'WL':>9} {'WL Δ%':>8} {'A*sec':>7} {'A* Spd':>7} {'TotSec':>7} {'Tot Spd':>7} {'Filter%':>8}"
    print(header)
    print("=" * len(header))
    
    for circuit in sorted(results.keys()):
        bl = results[circuit].get('no_topo')
        if not bl:
            continue
        bl_wl = bl['wirelength']
        bl_astar = bl['astar_sec']
        bl_total = bl['total_sec']
        
        # Print baseline
        print(f"{circuit:<24} {'no_topo':<20} {bl['iters']:>3} {bl_wl:>9} {'---':>8} {bl_astar:>7.1f} {'---':>7} {bl_total:>7.1f} {'---':>7} {'---':>8}")
        
        for config in configs:
            r = results[circuit].get(config)
            if not r:
                continue
            wl = r['wirelength']
            astar = r['astar_sec']
            total = r['total_sec']
            
            wl_delta = (wl - bl_wl) / bl_wl * 100 if bl_wl > 0 else 0
            astar_spd = bl_astar / astar if astar > 0 else 0
            total_spd = bl_total / total if total > 0 else 0
            
            filt = r['topo_filter_total']
            passed = r['topo_pass_total']
            filt_pct = filt / (filt + passed) * 100 if (filt + passed) > 0 else 0
            
            # Mark quality
            if abs(wl_delta) < 0.1:
                marker = "✓✓"
            elif abs(wl_delta) < 0.5:
                marker = "✓ "
            elif wl_delta > 0.5:
                marker = "⚠ "
            else:
                marker = "↓ "  # WL improved
            
            print(f"{'':24} {config:<20} {r['iters']:>3} {wl:>9} {wl_delta:>+7.3f}% {astar:>7.1f} {astar_spd:>6.3f}x {total:>7.1f} {total_spd:>6.3f}x {filt_pct:>7.1f}% {marker}")
        print()


def print_aggregate_table(results):
    """Print aggregate summary across all circuits for each config."""
    configs_seen = set()
    for circ_data in results.values():
        configs_seen.update(circ_data.keys())
    configs_seen.discard('no_topo')
    configs = sorted(configs_seen)
    
    print()
    print("=" * 100)
    print("AGGREGATE SUMMARY (across all circuits)")
    print("=" * 100)
    print()
    
    header = f"{'Config':<22} {'N':>2} {'GeoSpd(A*)':>11} {'GeoSpd(Tot)':>12} {'AvgWLΔ%':>9} {'MaxWLΔ%':>9} {'Quality':>8}"
    print(header)
    print("-" * len(header))
    
    config_stats = []
    
    for config in configs:
        astar_speedups = []
        total_speedups = []
        wl_deltas = []
        
        for circuit in results:
            bl = results[circuit].get('no_topo')
            r = results[circuit].get(config)
            if not bl or not r:
                continue
            bl_wl = bl['wirelength']
            bl_astar = bl['astar_sec']
            bl_total = bl['total_sec']
            wl = r['wirelength']
            astar = r['astar_sec']
            total = r['total_sec']
            
            if bl_wl > 0 and bl_astar > 0 and astar > 0 and bl_total > 0 and total > 0:
                astar_speedups.append(bl_astar / astar)
                total_speedups.append(bl_total / total)
                wl_deltas.append((wl - bl_wl) / bl_wl * 100)
        
        if not astar_speedups:
            continue
        
        geo_astar = math.exp(sum(math.log(s) for s in astar_speedups) / len(astar_speedups))
        geo_total = math.exp(sum(math.log(s) for s in total_speedups) / len(total_speedups))
        avg_wl = sum(wl_deltas) / len(wl_deltas)
        max_wl = max(wl_deltas)
        
        if max_wl < 0.5:
            quality = "✓ SAFE"
        elif avg_wl < 0.5:
            quality = "~ OK"
        else:
            quality = "⚠ RISK"
        
        config_stats.append((config, len(astar_speedups), geo_astar, geo_total, avg_wl, max_wl, quality))
        print(f"{config:<22} {len(astar_speedups):>2} {geo_astar:>10.4f}x {geo_total:>11.4f}x {avg_wl:>+8.3f}% {max_wl:>+8.3f}% {quality:>8}")
    
    print()
    
    # Pareto front: configs with best speedup for given quality level
    print("=" * 70)
    print("PARETO ANALYSIS: Best speedup within quality bounds")
    print("=" * 70)
    print()
    
    thresholds = [0.1, 0.2, 0.3, 0.5, 1.0]
    for thresh in thresholds:
        candidates = [(c, geo_a, geo_t, avg, mx) for c, n, geo_a, geo_t, avg, mx, q in config_stats if mx < thresh]
        if candidates:
            best = max(candidates, key=lambda x: x[2])  # by total speedup
            print(f"  Max WL Δ < {thresh:.1f}%: {best[0]:<22} → A* {best[1]:.4f}x  Total {best[2]:.4f}x  (avg={best[3]:+.3f}% max={best[4]:+.3f}%)")
        else:
            print(f"  Max WL Δ < {thresh:.1f}%: NO CONFIG QUALIFIES")
    
    print()
    
    # Recommendation
    print("=" * 70)
    print("RECOMMENDATION")
    print("=" * 70)
    safe = [(c, geo_a, geo_t, avg, mx) for c, n, geo_a, geo_t, avg, mx, q in config_stats if mx < 0.5]
    if safe:
        best = max(safe, key=lambda x: x[2])
        print(f"  Best config within 0.5% quality: {best[0]}")
        print(f"    A* speedup:    {best[1]:.4f}x")
        print(f"    Total speedup: {best[2]:.4f}x")
        print(f"    Avg WL delta:  {best[3]:+.3f}%")
        print(f"    Max WL delta:  {best[4]:+.3f}%")
    else:
        ok = [(c, geo_a, geo_t, avg, mx) for c, n, geo_a, geo_t, avg, mx, q in config_stats if avg < 0.5]
        if ok:
            best = max(ok, key=lambda x: x[2])
            print(f"  No config is safe on ALL circuits within 0.5%, but best average: {best[0]}")
            print(f"    A* speedup:    {best[1]:.4f}x")
            print(f"    Total speedup: {best[2]:.4f}x")
            print(f"    Avg WL delta:  {best[3]:+.3f}%")
            print(f"    Max WL delta:  {best[4]:+.3f}%")
        else:
            print("  WARNING: All configs show >0.5% average WL degradation")


def main():
    if len(sys.argv) < 2:
        # Try to find the latest results
        import glob
        patterns = [
            "/media/lyz/DataDisk/FPGA24_base/experiments/topo_sweep_*/results.csv",
            "/tmp/topo_benchmark_*/results.csv"
        ]
        found = []
        for pat in patterns:
            found.extend(glob.glob(pat))
        if found:
            path = sorted(found)[-1]
            print(f"Using latest results: {path}\n")
        else:
            print(f"Usage: {sys.argv[0]} <results.csv>")
            sys.exit(1)
    else:
        path = sys.argv[1]
    
    results = load_results(path)
    
    if not results:
        print("No results found!")
        sys.exit(1)
    
    print(f"Loaded {sum(len(v) for v in results.values())} runs across {len(results)} circuits\n")
    
    print_per_circuit_table(results)
    print_aggregate_table(results)


if __name__ == "__main__":
    main()
