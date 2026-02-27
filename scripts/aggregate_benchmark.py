#!/usr/bin/env python3
"""
aggregate_benchmark.py — 从 benchmark_raw.csv 汇总统计数据
输出 benchmark_summary.csv：每个 (circuit, router) 一行，包含中位数、均值、标准差
"""
import csv
import sys
import os
import math
import statistics
from collections import defaultdict

def median(vals):
    return statistics.median(vals) if vals else 0.0

def mean(vals):
    return statistics.mean(vals) if vals else 0.0

def gmean(vals):
    """几何平均（跳过 <= 0 的值）"""
    pos = [v for v in vals if v > 0]
    if not pos:
        return 0.0
    return math.exp(sum(math.log(v) for v in pos) / len(pos))

def stdev(vals):
    return statistics.stdev(vals) if len(vals) >= 2 else 0.0

def main():
    if len(sys.argv) < 3:
        print(f"用法: {sys.argv[0]} <raw.csv> <summary.csv>")
        sys.exit(1)

    raw_csv = sys.argv[1]
    summary_csv = sys.argv[2]

    # 按 (circuit, router) 分组收集数据
    groups = defaultdict(lambda: defaultdict(list))

    with open(raw_csv, 'r') as f:
        reader = csv.DictReader(f)
        for row in reader:
            key = (row['circuit'], row['router'])
            for col in reader.fieldnames:
                if col in ('circuit', 'router', 'run'):
                    continue
                try:
                    groups[key][col].append(float(row[col]))
                except (ValueError, TypeError):
                    groups[key][col].append(0.0)

    # 时间指标：报告中位数、均值、标准差
    # 质量指标：报告中位数（确定性路由器理论上每次相同，但取中位数更稳健）
    timing_cols = ['core_time_sec', 'astar_time_sec']
    quality_cols = ['total_pushes', 'total_pops', 'iterations',
                    'total_wirelength', 'critical_path_wl', 'lsn_wl', 'converged']

    # 写汇总 CSV
    summary_fields = ['circuit', 'router', 'n_runs',
                      'core_time_median', 'core_time_amean', 'core_time_gmean', 'core_time_stdev',
                      'astar_time_median', 'astar_time_amean', 'astar_time_gmean', 'astar_time_stdev',
                      'total_pushes', 'total_pops', 'iterations',
                      'total_wirelength', 'critical_path_wl', 'lsn_wl', 'converged']

    with open(summary_csv, 'w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=summary_fields)
        writer.writeheader()

        for (circuit, router), cols in sorted(groups.items()):
            n_runs = len(cols.get('core_time_sec', []))
            row = {
                'circuit': circuit,
                'router': router,
                'n_runs': n_runs,
            }
            # 时间指标：中位数、算术平均、几何平均、标准差
            for tc in timing_cols:
                vals = cols.get(tc, [])
                prefix = tc.replace('_sec', '')
                row[f'{prefix}_median'] = f'{median(vals):.4f}'
                row[f'{prefix}_amean'] = f'{mean(vals):.4f}'
                row[f'{prefix}_gmean'] = f'{gmean(vals):.4f}'
                row[f'{prefix}_stdev'] = f'{stdev(vals):.4f}'
            # 质量指标取中位数
            for qc in quality_cols:
                vals = cols.get(qc, [])
                v = median(vals)
                row[qc] = str(int(v)) if v == int(v) else f'{v:.2f}'

            writer.writerow(row)

    print(f"[OK] 汇总结果已写入: {summary_csv}")
    print(f"     共 {len(groups)} 个 (circuit, router) 组合, 每组 ~{n_runs} 次运行")

    # 打印简表
    hdr_w = 140
    print()
    print("=" * hdr_w)
    print(f"{'Circuit':<26} {'Router':<8} "
          f"{'Core(med)':<11} {'Core(amn)':<11} {'Core(gmn)':<11} {'Core(std)':<11} "
          f"{'A*(med)':<11} {'WL':<10} {'CP_WL':<8} {'Conv'}")
    print("-" * hdr_w)
    for (circuit, router), cols in sorted(groups.items()):
        ct = cols.get('core_time_sec', [])
        at = cols.get('astar_time_sec', [])
        wl = cols.get('total_wirelength', [])
        cp = cols.get('critical_path_wl', [])
        conv = cols.get('converged', [])
        print(f"{circuit:<26} {router:<8} "
              f"{median(ct):<11.4f} {mean(ct):<11.4f} {gmean(ct):<11.4f} {stdev(ct):<11.4f} "
              f"{median(at):<11.4f} {int(median(wl)):<10} {int(median(cp)):<8} {int(median(conv))}")
    print("=" * hdr_w)

    # 打印跨电路的几何平均加速比（如果两个 router 都有数据）
    circuits_both = set()
    router_times = defaultdict(dict)  # router_times[router][circuit] = median_core_time
    for (circuit, router), cols in groups.items():
        ct = cols.get('core_time_sec', [])
        if ct:
            router_times[router][circuit] = median(ct)
    routers = sorted(router_times.keys())
    if len(routers) == 2:
        common = set(router_times[routers[0]].keys()) & set(router_times[routers[1]].keys())
        if common:
            ratios = []
            for c in sorted(common):
                t0 = router_times[routers[0]][c]
                t1 = router_times[routers[1]][c]
                if t0 > 0 and t1 > 0:
                    ratios.append(t0 / t1)
            if ratios:
                geo_ratio = gmean(ratios)
                print(f"\n  跨电路 Core Time 几何平均比 ({routers[0]}/{routers[1]}): {geo_ratio:.4f}x")
                print(f"  即 {routers[1]} 相比 {routers[0]} 的几何平均加速比: {1/geo_ratio:.2f}x" if geo_ratio > 1 else
                      f"  即 {routers[0]} 相比 {routers[1]} 的几何平均加速比: {geo_ratio:.2f}x")


if __name__ == '__main__':
    main()
