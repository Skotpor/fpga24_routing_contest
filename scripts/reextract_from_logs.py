#!/usr/bin/env python3
"""
reextract_from_logs.py - 从旧实验日志中重新提取正确指标，生成修正版 CSV

从日志中恢复的数据:
  - ETRoute: sum(iter_pops), sum(iter_pushes) → 正确的全迭代累计值
  - ETRoute: iters 从 "pf done ... iters=N"
  - ETRoute: converged 从 "pf done ... converged=1"
  - RWRoute: iterations 从 max([rwroute] astar_iter iter=N)
  - RWRoute: pops 从 "Nodes popped:" (本来就是对的)
  - RWRoute: pushes — 无法恢复，标记为 -1 (旧日志无此数据)
  - core_time, astar_time, total_wl 从旧 CSV 保留(本来就是对的)

用法:
  python3 scripts/reextract_from_logs.py [EXPERIMENT_DIR]
  默认: /media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/
"""
import csv
import os
import re
import sys

DEFAULT_DIR = "/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/"

CIRCUITS = [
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


def extract_etroute_from_log(logpath):
    """从 ETRoute 日志提取正确的全迭代累计 pops/pushes 和其他指标"""
    result = {
        "total_pops": 0,
        "total_pushes": 0,
        "iterations": 0,
        "converged": 0,
        "core_time_sec": 0.0,
        "astar_time_sec": 0.0,
        "total_wl": 0,
    }

    if not os.path.exists(logpath):
        print(f"  WARNING: {logpath} not found")
        return None

    sum_iter_pops = 0
    sum_iter_pushes = 0
    sum_core_sec = 0.0
    max_iter = 0

    with open(logpath, 'r') as f:
        for line in f:
            # Per-iteration line: [route] pf iter=N ... iter_pops=X iter_pushes=Y ...
            m_iter = re.search(r'\[route\] pf iter=(\d+) .* iter_pops=(\d+) iter_pushes=(\d+)', line)
            if m_iter:
                it = int(m_iter.group(1))
                sum_iter_pops += int(m_iter.group(2))
                sum_iter_pushes += int(m_iter.group(3))
                max_iter = max(max_iter, it)

            # Per-iteration core_sec: [route] pf-core iter=N core_sec=X
            m_core = re.search(r'\[route\] pf-core iter=(\d+) core_sec=([0-9.eE+-]+)', line)
            if m_core:
                sum_core_sec += float(m_core.group(2))

            # Final summary: [route] pf done converged=1 iters=13 ...
            m_done = re.search(r'\[route\] pf done converged=(\d+) iters=(\d+)', line)
            if m_done:
                result["converged"] = int(m_done.group(1))
                result["iterations"] = int(m_done.group(2))

            # core total: [route] pf-core total_sec=X
            m_ct = re.search(r'\[route\] pf-core total_sec=([0-9.eE+-]+)', line)
            if m_ct:
                result["core_time_sec"] = float(m_ct.group(1))

            # astar total: [route] pf-astar total_sec=X
            m_at = re.search(r'\[route\] pf-astar total_sec=([0-9.eE+-]+)', line)
            if m_at:
                result["astar_time_sec"] = float(m_at.group(1))

            # Total wirelength: [route] Total wirelength: 238884
            m_wl = re.search(r'\[route\] Total wirelength:\s+(\d+)', line)
            if m_wl:
                result["total_wl"] = int(m_wl.group(1))

    result["total_pops"] = sum_iter_pops
    result["total_pushes"] = sum_iter_pushes

    # Sanity check: iterations should match max_iter
    if result["iterations"] > 0 and max_iter != result["iterations"]:
        print(f"  WARNING: max_iter={max_iter} != iters={result['iterations']} in {logpath}")

    return result


def extract_rwroute_from_log(logpath):
    """从 RWRoute 日志提取指标"""
    result = {
        "total_pops": 0,
        "total_pushes": -1,  # 旧日志没有这个数据
        "iterations": 0,
        "converged": 0,
        "core_time_sec": 0.0,
        "astar_time_sec": 0.0,
        "total_wl": 0,
    }

    if not os.path.exists(logpath):
        print(f"  WARNING: {logpath} not found")
        return None

    max_iter = 0

    with open(logpath, 'r') as f:
        for line in f:
            # Nodes popped (unconditional)
            m_pop = re.search(r'Nodes popped:\s+(\d+)', line)
            if m_pop:
                result["total_pops"] = int(m_pop.group(1))

            # Nodes pushed (verbose only - might not be there)
            m_push = re.search(r'Nodes pushed:\s+(\d+)', line)
            if m_push:
                result["total_pushes"] = int(m_push.group(1))

            # New format (if re-run with patched code)
            m_new = re.search(r'\[rwroute\] total_pushes=(\d+) total_pops=(\d+) total_iterations=(\d+)', line)
            if m_new:
                result["total_pushes"] = int(m_new.group(1))
                result["total_pops"] = int(m_new.group(2))
                result["iterations"] = int(m_new.group(3))

            # Per-iteration: [rwroute] astar_iter iter=N
            m_iter = re.search(r'\[rwroute\] astar_iter iter=(\d+)', line)
            if m_iter:
                max_iter = max(max_iter, int(m_iter.group(1)))

            # core_total_sec
            m_ct = re.search(r'\[rwroute\] core_total_sec=([0-9.eE+-]+)', line)
            if m_ct:
                result["core_time_sec"] = float(m_ct.group(1))

            # astar_total_sec
            m_at = re.search(r'\[rwroute\] astar_total_sec=([0-9.eE+-]+)', line)
            if m_at:
                result["astar_time_sec"] = float(m_at.group(1))

            # Total wirelength
            m_wl = re.search(r'Total wirelength:\s+(\d+)', line)
            if m_wl:
                result["total_wl"] = int(m_wl.group(1))

            # Num iterations (verbose only)
            m_numiter = re.search(r'Num iterations:\s+(\d+)', line)
            if m_numiter:
                result["iterations"] = int(m_numiter.group(1))

            # "No PIP overlaps" → converged
            if 'No PIP overlaps' in line:
                result["converged"] = 1

    # Use max_iter as fallback for iterations
    if result["iterations"] == 0 and max_iter > 0:
        result["iterations"] = max_iter

    return result


def main():
    exp_dir = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_DIR
    et_dir = os.path.join(exp_dir, "etroute")
    et_rerun_dir = os.path.join(exp_dir, "etroute_rerun")
    rw_dir = os.path.join(exp_dir, "rwroute")
    out_csv = os.path.join(exp_dir, "benchmark_corrected.csv")

    # Prefer etroute_rerun (NodePair-optimized) if available
    use_et_dir = et_rerun_dir if os.path.isdir(et_rerun_dir) else et_dir
    print(f"Using ETRoute logs from: {use_et_dir}")

    # Load RWRoute pushes supplement (from run_rwroute_pushes_only.sh)
    rw_pushes_csv = os.path.join(exp_dir, "rwroute_pushes", "rwroute_pushes.csv")
    rw_pushes_supplement = {}
    if os.path.exists(rw_pushes_csv):
        print(f"Loading RWRoute pushes supplement from: {rw_pushes_csv}")
        with open(rw_pushes_csv, 'r') as f:
            reader = csv.DictReader(f)
            for row in reader:
                rw_pushes_supplement[row["circuit"]] = int(row["total_pushes"])
    else:
        print(f"No RWRoute pushes supplement found at {rw_pushes_csv}")

    header = [
        "circuit", "router", "run",
        "core_time_sec", "astar_time_sec",
        "total_pushes", "total_pops",
        "iterations",
        "total_wirelength", "critical_path_wl", "lsn_wl",
        "converged"
    ]

    rows = []
    missing_logs = []

    for circ in CIRCUITS:
        for run in range(1, 6):
            # ETRoute — prefer etroute_rerun
            et_log = os.path.join(use_et_dir, f"{circ}_etroute_run{run}.log")
            if not os.path.exists(et_log):
                et_log = os.path.join(et_dir, f"{circ}_etroute_run{run}.log")
            et_data = extract_etroute_from_log(et_log)
            if et_data:
                rows.append({
                    "circuit": circ,
                    "router": "etroute",
                    "run": run,
                    "core_time_sec": et_data["core_time_sec"],
                    "astar_time_sec": et_data["astar_time_sec"],
                    "total_pushes": et_data["total_pushes"],
                    "total_pops": et_data["total_pops"],
                    "iterations": et_data["iterations"],
                    "total_wirelength": et_data["total_wl"],
                    "critical_path_wl": 0,
                    "lsn_wl": 0,
                    "converged": et_data["converged"],
                })
            else:
                missing_logs.append(et_log)

            # RWRoute
            rw_log = os.path.join(rw_dir, f"{circ}_rwroute_run{run}.log")
            rw_data = extract_rwroute_from_log(rw_log)
            if rw_data:
                # Merge pushes from supplement if log didn't have it
                if rw_data["total_pushes"] < 0 and circ in rw_pushes_supplement:
                    rw_data["total_pushes"] = rw_pushes_supplement[circ]
                rows.append({
                    "circuit": circ,
                    "router": "rwroute",
                    "run": run,
                    "core_time_sec": rw_data["core_time_sec"],
                    "astar_time_sec": rw_data["astar_time_sec"],
                    "total_pushes": rw_data["total_pushes"],
                    "total_pops": rw_data["total_pops"],
                    "iterations": rw_data["iterations"],
                    "total_wirelength": rw_data["total_wl"],
                    "critical_path_wl": 0,
                    "lsn_wl": 0,
                    "converged": rw_data["converged"],
                })
            else:
                missing_logs.append(rw_log)

    # Write CSV
    with open(out_csv, 'w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=header)
        writer.writeheader()
        writer.writerows(rows)

    print(f"\nWritten {len(rows)} rows to {out_csv}")
    if missing_logs:
        print(f"Missing logs ({len(missing_logs)}):")
        for ml in missing_logs:
            print(f"  {ml}")

    # Print summary / sanity check
    print("\n=== Sanity Check ===")
    for circ in CIRCUITS:
        et_rows = [r for r in rows if r["circuit"] == circ and r["router"] == "etroute"]
        rw_rows = [r for r in rows if r["circuit"] == circ and r["router"] == "rwroute"]

        if et_rows and rw_rows:
            et_pops = et_rows[0]["total_pops"]
            rw_pops = rw_rows[0]["total_pops"]
            et_pushes = et_rows[0]["total_pushes"]
            rw_pushes = rw_rows[0]["total_pushes"]
            et_iters = et_rows[0]["iterations"]
            rw_iters = rw_rows[0]["iterations"]
            ratio = et_pops / rw_pops if rw_pops > 0 else 0
            print(f"  {circ:28s} ET_pops={et_pops:>14,} RW_pops={rw_pops:>14,} "
                  f"ratio={ratio:.3f} ET_iters={et_iters:>3d} RW_iters={rw_iters:>3d} "
                  f"ET_pushes={et_pushes:>14,} RW_pushes={'N/A' if rw_pushes < 0 else f'{rw_pushes:>14,}'}")


if __name__ == "__main__":
    main()
