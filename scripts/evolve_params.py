#!/usr/bin/env python3
"""
Evolutionary Parameter Tuner for ETRoute_merge (DBB + GV).

Uses scipy.optimize.differential_evolution to find per-circuit optimal
parameters for Dynamic Bounding Box (DBB) and GlobalVision sink reordering (GV).

Design rationale:
  - Differential Evolution is population-based, gradient-free, and handles
    mixed integer/continuous parameters well.
  - Each evaluation runs the full router binary, parses the log for pf-core time.
  - Convergence failure (overused_count > 0) is penalized heavily.
  - Per-circuit tuning: run the tuner on each circuit independently.
  - Results saved as JSON for easy integration.

Usage:
  python3 evolve_params.py --circuit rosetta_fd
  python3 evolve_params.py --circuit rosetta_fd --max-evals 50
  python3 evolve_params.py --circuit all --max-evals 30
"""

import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from scipy.optimize import differential_evolution

# ============================================================================
# Configuration
# ============================================================================

ROOT = Path("/home/lyz/ALL_WORKS/FPGA24_base/fpga_router_project/fpga24_routing_contest")
ETROUTE = ROOT / "routers/etroute_merge/build-release/etroute"
DEVICE = ROOT / "xcvu3p.device"
RWGRAPH_DIR = Path("/media/lyz/DataDisk/FPGA24_base/experiments/baseline/rwgraph")

ALL_CIRCUITS = [
    "logicnets_jscl",
    "ispd16_example2",
    "boom_med_pb",
    "corescore_500_pb",
    "corescore_500",
    "finn_radioml",
    "corundum_25g",
    "mlcad_d181_lefttwo3rds",
    "rosetta_fd",
    "vtr_lu64peeng",
    "vtr_mcml",
    "koios_dla_like_large",
    "boom_soc",
]

# Fixed routing parameters (not being tuned)
FIXED_ARGS = [
    "--pathfinder", "1",
    "--stats", "1",
    "--pf-max-iters", "150",
    "--pf-initial-pres-fac", "0.5",
    "--pf-pres-mult", "2",
    "--pf-hist-fac", "1",
    "--pf-wirelength-weight", "0.8",
    "--pf-bias-weight", "1",
    "--pf-use-uturn-nodes", "1",
    "--pf-fix-bounding-box", "1",
    "--pf-lut-pin-swap", "1",
    "--pf-filter-local-access", "1",
]

# ============================================================================
# Parameter Space Definition
# ============================================================================

# Each parameter: (name, cli_flag, lower, upper, is_integer)
PARAM_SPACE = [
    # DBB parameters
    ("dbb_enabled",         "--pf-dbb-enabled",         0,   1,  True),
    ("dbb_margin_x",        "--pf-dbb-margin-x",        1,  10,  True),
    ("dbb_margin_y",        "--pf-dbb-margin-y",        1,  15,  True),
    ("dbb_relax_per_iter",  "--pf-dbb-relax-per-iter",  0,   3,  True),
    ("dbb_max_active_iter", "--pf-dbb-max-active-iter",  3,  20,  True),
    # GV parameters
    ("gv_enabled",          "--pf-gv-enabled",           0,   1,  True),
    ("gv_min_sinks",        "--pf-gv-min-sinks",         2,  12,  True),
    ("gv_max_sinks",        "--pf-gv-max-sinks",         8,  50,  True),
    # GV rollback parameters
    ("gv_rollback_iter",    "--pf-gv-rollback-iter",     0,  15,  True),
    ("gv_rollback_tol",     "--pf-gv-rollback-tol",    0.2, 1.5, False),
]

BOUNDS = [(p[2], p[3]) for p in PARAM_SPACE]
PARAM_NAMES = [p[0] for p in PARAM_SPACE]

# ============================================================================
# Router Evaluation
# ============================================================================

def decode_params(x):
    """Convert continuous DE vector to discrete CLI parameters."""
    params = {}
    for i, (name, flag, lo, hi, is_int) in enumerate(PARAM_SPACE):
        val = x[i]
        if is_int:
            val = int(round(val))
            val = max(lo, min(hi, val))
        params[name] = val
    return params


def build_cli_args(params, circuit):
    """Build full CLI argument list for etroute."""
    unrouted = ROOT / f"{circuit}_unrouted.phys"
    rwg_bin = RWGRAPH_DIR / f"rwgraph_{circuit}.bin"
    rwg_conns = RWGRAPH_DIR / f"rwgraph_{circuit}_conns.csv"
    out_phys = Path(f"/tmp/evolve_{circuit}.phys")
    out_csv = Path(f"/tmp/evolve_{circuit}_route.csv")

    args = [
        str(ETROUTE),
        "--device", str(DEVICE),
        "--in", str(unrouted),
        "--out", str(out_phys),
        "--pf-rwgraph", str(rwg_bin),
        "--pf-rwgraph-conns", str(rwg_conns),
        "--pf-route-out", str(out_csv),
    ] + list(FIXED_ARGS)

    # DBB params
    args += ["--pf-dbb-enabled", str(params["dbb_enabled"])]
    args += ["--pf-dbb-margin-x", str(params["dbb_margin_x"])]
    args += ["--pf-dbb-margin-y", str(params["dbb_margin_y"])]
    args += ["--pf-dbb-relax-per-iter", str(params["dbb_relax_per_iter"])]
    args += ["--pf-dbb-max-active-iter", str(params["dbb_max_active_iter"])]

    # GV params
    args += ["--pf-gv-enabled", str(params["gv_enabled"])]
    args += ["--pf-gv-min-sinks", str(params["gv_min_sinks"])]
    args += ["--pf-gv-max-sinks", str(params["gv_max_sinks"])]
    args += ["--pf-gv-rollback-iter", str(params["gv_rollback_iter"])]
    args += ["--pf-gv-rollback-tol", f"{params['gv_rollback_tol']:.2f}"]

    return args


def parse_log(output):
    """Extract pf-core time, iterations, and convergence from router log."""
    result = {
        "core_sec": None,
        "iters": None,
        "converged": False,
        "overused": None,
        "rollback": False,
    }

    for line in output.split('\n'):
        # pf-core total_sec=123.45
        m = re.search(r'pf-core total_sec=([0-9.eE+-]+)', line)
        if m:
            result["core_sec"] = float(m.group(1))

        # iters=26
        m = re.search(r'\biters=(\d+)', line)
        if m:
            result["iters"] = int(m.group(1))

        # converged=1
        m = re.search(r'converged=(\d+)', line)
        if m:
            result["converged"] = (int(m.group(1)) == 1)

        # overused_nodes=0 (last occurrence)
        m = re.search(r'overused_nodes=(\d+)', line)
        if m:
            result["overused"] = int(m.group(1))

        # gv_rollback
        if 'gv_rollback iter=' in line and 'restoring' in line:
            result["rollback"] = True

    return result


def run_etroute(params, circuit, timeout_sec=1200):
    """Run etroute with given parameters, return parsed results."""
    args = build_cli_args(params, circuit)
    try:
        proc = subprocess.run(
            args,
            capture_output=True,
            text=True,
            timeout=timeout_sec,
            cwd=str(ROOT),
        )
        output = proc.stdout + proc.stderr
        return parse_log(output), output
    except subprocess.TimeoutExpired:
        return {"core_sec": None, "iters": None, "converged": False,
                "overused": None, "rollback": False}, "TIMEOUT"
    except Exception as e:
        return {"core_sec": None, "iters": None, "converged": False,
                "overused": None, "rollback": False}, str(e)


# ============================================================================
# Objective Function
# ============================================================================

# Global state for logging
eval_counter = 0
eval_log = []
best_so_far = float('inf')
best_params_so_far = None

PENALTY_TIMEOUT = 9999.0
PENALTY_DIVERGE = 5000.0  # heavy penalty for non-convergence


def objective(x, circuit, baseline_time):
    """Objective function for differential evolution. Minimizes pf-core time."""
    global eval_counter, best_so_far, best_params_so_far

    eval_counter += 1
    params = decode_params(x)
    t0 = time.time()
    result, raw = run_etroute(params, circuit)
    elapsed = time.time() - t0

    # Compute objective value
    if result["core_sec"] is None:
        obj = PENALTY_TIMEOUT
    elif not result["converged"] or (result["overused"] is not None and result["overused"] > 0):
        # Non-convergence: use huge penalty proportional to remaining overused
        obj = PENALTY_DIVERGE + (result["overused"] or 0)
    else:
        obj = result["core_sec"]

    # Track best
    if obj < best_so_far:
        best_so_far = obj
        best_params_so_far = params.copy()

    # Log
    delta_pct = ((obj / baseline_time) - 1.0) * 100 if baseline_time > 0 and obj < PENALTY_DIVERGE else float('nan')
    entry = {
        "eval": eval_counter,
        "params": params,
        "core_sec": result["core_sec"],
        "iters": result["iters"],
        "converged": result["converged"],
        "overused": result["overused"],
        "rollback": result["rollback"],
        "obj": obj,
        "delta_pct": delta_pct,
        "elapsed": elapsed,
    }
    eval_log.append(entry)

    rb_tag = " [ROLLBACK]" if result["rollback"] else ""
    print(f"  [{eval_counter:3d}] obj={obj:8.1f}  core={result['core_sec'] or 'N/A':>8}  "
          f"it={result['iters'] or 'N/A':>3}  conv={int(result['converged'])}  "
          f"Δ={delta_pct:+6.1f}%  elapsed={elapsed:.0f}s{rb_tag}"
          f"  best={best_so_far:.1f}")
    sys.stdout.flush()

    return obj


# ============================================================================
# Baseline Runner
# ============================================================================

def get_baseline(circuit):
    """Run baseline (DBB only, GV off) and return core_sec."""
    print(f"  Running baseline for {circuit}...")
    params = {
        "dbb_enabled": 1,
        "dbb_margin_x": 2,
        "dbb_margin_y": 5,
        "dbb_relax_per_iter": 1,
        "dbb_max_active_iter": 8,
        "gv_enabled": 0,
        "gv_min_sinks": 5,
        "gv_max_sinks": 20,
        "gv_rollback_iter": 0,
        "gv_rollback_tol": 0.50,
    }
    result, _ = run_etroute(params, circuit)
    if result["core_sec"] is not None and result["converged"]:
        print(f"  Baseline: {result['core_sec']:.1f}s  iters={result['iters']}")
        return result["core_sec"]
    else:
        print(f"  WARNING: Baseline did not converge! result={result}")
        return 999.0


# ============================================================================
# Main Optimization Loop
# ============================================================================

def optimize_circuit(circuit, max_evals=40, popsize=10, seed=42):
    """Run differential evolution for a single circuit."""
    global eval_counter, eval_log, best_so_far, best_params_so_far

    # Reset globals
    eval_counter = 0
    eval_log = []
    best_so_far = float('inf')
    best_params_so_far = None

    print(f"\n{'='*70}")
    print(f"  Optimizing: {circuit}")
    print(f"  Parameters: {len(PARAM_SPACE)}")
    print(f"  Max evaluations: {max_evals}")
    print(f"{'='*70}")

    # Get baseline
    baseline_time = get_baseline(circuit)

    # Also test current default (GV enabled, default params)
    print(f"  Running current default (GV on, min_sinks=5, rollback_iter=8)...")
    default_params = {
        "dbb_enabled": 1,
        "dbb_margin_x": 2,
        "dbb_margin_y": 5,
        "dbb_relax_per_iter": 1,
        "dbb_max_active_iter": 8,
        "gv_enabled": 1,
        "gv_min_sinks": 5,
        "gv_max_sinks": 20,
        "gv_rollback_iter": 8,
        "gv_rollback_tol": 0.50,
    }
    default_result, _ = run_etroute(default_params, circuit)
    default_time = default_result["core_sec"] if default_result["converged"] else 999.0
    print(f"  Default GV: {default_time:.1f}s  iters={default_result['iters']}  "
          f"rollback={default_result['rollback']}  "
          f"Δ={(default_time/baseline_time - 1)*100:+.1f}%")

    # Seed the initial population with known good configurations
    init_pop = _generate_seed_population(popsize, seed)

    print(f"\n  Starting Differential Evolution (popsize={popsize}, "
          f"strategy='best1bin')...\n")

    # Callback to enforce max evaluations
    def eval_limit_callback(xk, convergence):
        return eval_counter >= max_evals

    # scipy DE: actual population = popsize * ndim
    # We want ~max_evals total, so set maxiter high and rely on callback
    result = differential_evolution(
        objective,
        bounds=BOUNDS,
        args=(circuit, baseline_time),
        strategy='best1bin',
        maxiter=1000,  # high limit; callback enforces real stopping
        popsize=max(1, popsize // len(BOUNDS)),  # keep total pop small
        tol=0.001,
        mutation=(0.5, 1.5),
        recombination=0.8,
        seed=seed,
        init=init_pop if len(init_pop) >= len(BOUNDS) else 'latinhypercube',
        polish=False,
        disp=False,
        callback=eval_limit_callback,
    )

    best_params = decode_params(result.x)
    best_obj = result.fun

    # Ensure best is not worse than baseline
    if best_obj >= baseline_time:
        print(f"\n  ⚠ Best ({best_obj:.1f}s) >= baseline ({baseline_time:.1f}s)")
        print(f"  → Using baseline-safe fallback (GV disabled)")
        best_params = {
            "dbb_enabled": 1,
            "dbb_margin_x": 2,
            "dbb_margin_y": 5,
            "dbb_relax_per_iter": 1,
            "dbb_max_active_iter": 8,
            "gv_enabled": 0,
            "gv_min_sinks": 5,
            "gv_max_sinks": 20,
            "gv_rollback_iter": 0,
            "gv_rollback_tol": 0.50,
        }
        best_obj = baseline_time

    delta_pct = (best_obj / baseline_time - 1) * 100

    print(f"\n{'='*70}")
    print(f"  RESULT: {circuit}")
    print(f"  Baseline:   {baseline_time:.1f}s")
    print(f"  Default GV: {default_time:.1f}s  ({(default_time/baseline_time-1)*100:+.1f}%)")
    print(f"  Best found: {best_obj:.1f}s  ({delta_pct:+.1f}%)")
    print(f"  Evaluations: {eval_counter}")
    print(f"  Best params: {json.dumps(best_params, indent=2)}")
    print(f"{'='*70}\n")

    return {
        "circuit": circuit,
        "baseline_sec": baseline_time,
        "default_gv_sec": default_time,
        "best_sec": best_obj,
        "best_delta_pct": delta_pct,
        "best_params": best_params,
        "evaluations": eval_counter,
        "log": eval_log,
    }


def _generate_seed_population(popsize, seed):
    """Generate initial population seeded with known configurations."""
    rng = np.random.RandomState(seed)
    pop = []

    # Known-good baseline (DBB on, GV off)
    pop.append(_encode_params({
        "dbb_enabled": 1, "dbb_margin_x": 2, "dbb_margin_y": 5,
        "dbb_relax_per_iter": 1, "dbb_max_active_iter": 8,
        "gv_enabled": 0, "gv_min_sinks": 5, "gv_max_sinks": 20,
        "gv_rollback_iter": 0, "gv_rollback_tol": 0.50,
    }))

    # Current default with rollback
    pop.append(_encode_params({
        "dbb_enabled": 1, "dbb_margin_x": 2, "dbb_margin_y": 5,
        "dbb_relax_per_iter": 1, "dbb_max_active_iter": 8,
        "gv_enabled": 1, "gv_min_sinks": 5, "gv_max_sinks": 20,
        "gv_rollback_iter": 8, "gv_rollback_tol": 0.50,
    }))

    # Aggressive GV (wider sink range)
    pop.append(_encode_params({
        "dbb_enabled": 1, "dbb_margin_x": 3, "dbb_margin_y": 5,
        "dbb_relax_per_iter": 1, "dbb_max_active_iter": 8,
        "gv_enabled": 1, "gv_min_sinks": 3, "gv_max_sinks": 30,
        "gv_rollback_iter": 10, "gv_rollback_tol": 0.40,
    }))

    # Conservative GV (narrow sink range, tight rollback)
    pop.append(_encode_params({
        "dbb_enabled": 1, "dbb_margin_x": 2, "dbb_margin_y": 5,
        "dbb_relax_per_iter": 1, "dbb_max_active_iter": 8,
        "gv_enabled": 1, "gv_min_sinks": 7, "gv_max_sinks": 15,
        "gv_rollback_iter": 6, "gv_rollback_tol": 0.30,
    }))

    # DBB-only with different margins
    pop.append(_encode_params({
        "dbb_enabled": 1, "dbb_margin_x": 3, "dbb_margin_y": 7,
        "dbb_relax_per_iter": 1, "dbb_max_active_iter": 10,
        "gv_enabled": 0, "gv_min_sinks": 5, "gv_max_sinks": 20,
        "gv_rollback_iter": 0, "gv_rollback_tol": 0.50,
    }))

    # Fill remaining with Latin Hypercube sampling
    n_remaining = popsize * len(BOUNDS) - len(pop)
    for _ in range(n_remaining):
        x = []
        for lo, hi in BOUNDS:
            x.append(rng.uniform(lo, hi))
        pop.append(np.array(x))

    return np.array(pop)


def _encode_params(params):
    """Encode parameter dict to DE vector."""
    x = []
    for name, flag, lo, hi, is_int in PARAM_SPACE:
        x.append(float(params[name]))
    return np.array(x)


# ============================================================================
# Entry Point
# ============================================================================

def main():
    parser = argparse.ArgumentParser(description="Evolutionary parameter tuner for ETRoute")
    parser.add_argument("--circuit", required=True,
                        help="Circuit name or 'all' for all circuits")
    parser.add_argument("--max-evals", type=int, default=40,
                        help="Max function evaluations per circuit (default: 40)")
    parser.add_argument("--popsize", type=int, default=10,
                        help="DE population size (default: 10)")
    parser.add_argument("--seed", type=int, default=42,
                        help="Random seed (default: 42)")
    parser.add_argument("--output", default=None,
                        help="Output JSON file (default: auto-generated)")
    args = parser.parse_args()

    if args.circuit == "all":
        circuits = ALL_CIRCUITS
    else:
        circuits = [c.strip() for c in args.circuit.split(",")]

    # Validate circuits exist
    for circ in circuits:
        phys = ROOT / f"{circ}_unrouted.phys"
        if not phys.exists():
            print(f"ERROR: {phys} not found")
            sys.exit(1)

    out_path = args.output or str(ROOT / f"experiments/evolve_results_{int(time.time())}.json")

    all_results = {}
    for circ in circuits:
        result = optimize_circuit(circ, max_evals=args.max_evals,
                                   popsize=args.popsize, seed=args.seed)
        all_results[circ] = result

        # Save incrementally
        with open(out_path, 'w') as f:
            # Strip heavy log for incremental save
            save_data = {}
            for k, v in all_results.items():
                save_entry = {key: val for key, val in v.items() if key != 'log'}
                save_data[k] = save_entry
            json.dump(save_data, f, indent=2, default=str)

    # Final summary
    print("\n" + "="*70)
    print("  FINAL SUMMARY")
    print("="*70)
    total_bl = 0
    total_best = 0
    for circ, res in all_results.items():
        bl = res["baseline_sec"]
        best = res["best_sec"]
        total_bl += bl
        total_best += best
        delta = res["best_delta_pct"]
        gv_flag = "GV" if res["best_params"].get("gv_enabled", 0) else "  "
        rb_flag = "RB" if res["best_params"].get("gv_rollback_iter", 0) > 0 else "  "
        print(f"  {circ:30s}  BL={bl:7.1f}  BEST={best:7.1f}  {delta:+6.1f}%  {gv_flag} {rb_flag}")
    if total_bl > 0:
        total_delta = (total_best / total_bl - 1) * 100
        print(f"  {'TOTAL':30s}  BL={total_bl:7.1f}  BEST={total_best:7.1f}  {total_delta:+6.1f}%")
    print(f"\n  Results saved to: {out_path}")
    print("="*70)

    # Full save with logs
    full_path = out_path.replace('.json', '_full.json')
    with open(full_path, 'w') as f:
        json.dump(all_results, f, indent=2, default=str)
    print(f"  Full log saved to: {full_path}")


if __name__ == "__main__":
    main()
