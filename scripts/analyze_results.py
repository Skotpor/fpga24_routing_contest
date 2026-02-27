#!/usr/bin/env python3
"""
analyze_results.py — 详细分析 benchmark 结果
"""
import csv
import sys
import math

def gmean(vals):
    pos = [v for v in vals if v > 0]
    if not pos:
        return 0.0
    return math.exp(sum(math.log(v) for v in pos) / len(pos))

csv_file = "/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/benchmark_summary.csv"

# 读取数据
data = {}
with open(csv_file, 'r') as f:
    reader = csv.DictReader(f)
    for row in reader:
        circuit = row['circuit']
        router = row['router']
        if circuit not in data:
            data[circuit] = {}
        data[circuit][router] = row

circuits = sorted(data.keys())

# 1. 性能对比表格（Core Time）
print("=" * 140)
print("【1】ETRoute vs RWRoute 性能对比 (Core Time)")
print("=" * 140)
print(f"{'电路':<28} {'ETRoute(s)':<12} {'RWRoute(s)':<12} {'加速比':<10} "
      f"{'ET-stdev':<10} {'RW-stdev':<10} {'变异系数(ET)':<12}")
print("-" * 140)

speedups = []
for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et = data[circ]['etroute']
        rw = data[circ]['rwroute']
        
        et_med = float(et['core_time_median'])
        rw_med = float(rw['core_time_median'])
        et_std = float(et['core_time_stdev'])
        rw_std = float(rw['core_time_stdev'])
        
        speedup = rw_med / et_med if et_med > 0 else 0
        speedups.append(speedup)
        
        cv_et = (et_std / et_med * 100) if et_med > 0 else 0  # Coefficient of Variation
        
        print(f"{circ:<28} {et_med:<12.4f} {rw_med:<12.4f} {speedup:<10.2f}x "
              f"{et_std:<10.4f} {rw_std:<10.4f} {cv_et:<12.2f}%")

geo_speedup = gmean(speedups)
print("-" * 140)
print(f"{'几何平均加速比':<28} {'':<12} {'':<12} {geo_speedup:<10.2f}x")
print("=" * 140)
print()

# 2. 质量对比（关键路径线长）
print("=" * 110)
print("【2】路由质量对比 (Total Wirelength & Critical Path)")
print("=" * 110)
print(f"{'电路':<28} {'ET-WL':<12} {'RW-WL':<12} {'WL差异':<12} "
      f"{'ET-Iter':<8} {'RW-Iter':<8} {'收敛':<8}")
print("-" * 110)

for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et = data[circ]['etroute']
        rw = data[circ]['rwroute']
        
        et_wl = int(et['total_wirelength'])
        rw_wl = int(rw['total_wirelength'])
        et_iter = int(et['iterations'])
        rw_iter = int(rw['iterations'])
        et_conv = int(et['converged'])
        rw_conv = int(rw['converged'])
        
        wl_diff = ((et_wl - rw_wl) / rw_wl * 100) if rw_wl > 0 else 0
        conv_str = "ET✓ RW✓" if (et_conv and rw_conv) else \
                   "ET✓ RW✗" if (et_conv and not rw_conv) else \
                   "ET✗ RW✓" if (not et_conv and rw_conv) else "ET✗ RW✗"
        
        print(f"{circ:<28} {et_wl:<12} {rw_wl:<12} {wl_diff:>+11.2f}% "
              f"{et_iter:<8} {rw_iter:<8} {conv_str:<8}")

print("=" * 110)
print()

# 3. A* 性能分析
print("=" * 130)
print("【3】A* 搜索性能分析")
print("=" * 130)
print(f"{'电路':<28} {'ET A*时间(s)':<15} {'RW A*时间(s)':<15} {'A*加速比':<12} "
      f"{'ET Pushes/s':<15} {'RW Pops/s':<15}")
print("-" * 130)

astar_speedups = []
for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et = data[circ]['etroute']
        rw = data[circ]['rwroute']
        
        et_ast = float(et['astar_time_median'])
        rw_ast = float(rw['astar_time_median'])
        et_pushes = int(et['total_pushes'])
        rw_pops = int(rw['total_pops'])
        
        astar_speedup = rw_ast / et_ast if et_ast > 0 else 0
        astar_speedups.append(astar_speedup)
        
        et_throughput = et_pushes / et_ast if et_ast > 0 else 0
        rw_throughput = rw_pops / rw_ast if rw_ast > 0 else 0
        
        print(f"{circ:<28} {et_ast:<15.4f} {rw_ast:<15.4f} {astar_speedup:<12.2f}x "
              f"{et_throughput:<15.0f} {rw_throughput:<15.0f}")

geo_astar_speedup = gmean(astar_speedups)
print("-" * 130)
print(f"{'几何平均 A* 加速比':<28} {'':<15} {'':<15} {geo_astar_speedup:<12.2f}x")
print("=" * 130)
print()

# 4. 稳定性分析
print("=" * 100)
print("【4】稳定性分析 (多次运行变异系数 CV%)")
print("=" * 100)
print(f"{'电路':<28} {'ETRoute CV%':<15} {'RWRoute CV%':<15} {'稳定性评价':<20}")
print("-" * 100)

et_cvs = []
rw_cvs = []
for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et = data[circ]['etroute']
        rw = data[circ]['rwroute']
        
        et_med = float(et['core_time_median'])
        rw_med = float(rw['core_time_median'])
        et_std = float(et['core_time_stdev'])
        rw_std = float(rw['core_time_stdev'])
        
        cv_et = (et_std / et_med * 100) if et_med > 0 else 0
        cv_rw = (rw_std / rw_med * 100) if rw_med > 0 else 0
        
        et_cvs.append(cv_et)
        rw_cvs.append(cv_rw)
        
        stability = "ET更稳定" if cv_et < cv_rw else "RW更稳定" if cv_rw < cv_et else "相当"
        
        print(f"{circ:<28} {cv_et:<15.2f} {cv_rw:<15.2f} {stability:<20}")

avg_cv_et = sum(et_cvs) / len(et_cvs) if et_cvs else 0
avg_cv_rw = sum(rw_cvs) / len(rw_cvs) if rw_cvs else 0
print("-" * 100)
print(f"{'平均变异系数':<28} {avg_cv_et:<15.2f} {avg_cv_rw:<15.2f}")
print("=" * 100)
print()

# 5. 总结
print("=" * 80)
print("【总结】")
print("=" * 80)
print(f"✓ 测试电路数: {len(circuits)}")
print(f"✓ 每个电路运行次数: 5")
print(f"✓ Core Time 几何平均加速比: {geo_speedup:.2f}x (ETRoute 更快)")
print(f"✓ A* 几何平均加速比: {geo_astar_speedup:.2f}x (ETRoute 更快)")
print(f"✓ ETRoute 平均变异系数: {avg_cv_et:.2f}% (稳定性)")
print(f"✓ RWRoute 平均变异系数: {avg_cv_rw:.2f}%")

# 收敛情况统计
et_conv_count = sum(1 for c in circuits if 'etroute' in data[c] and int(data[c]['etroute']['converged']) == 1)
rw_conv_count = sum(1 for c in circuits if 'rwroute' in data[c] and int(data[c]['rwroute']['converged']) == 1)
print(f"✓ 收敛率: ETRoute {et_conv_count}/{len(circuits)}, RWRoute {rw_conv_count}/{len(circuits)}")

# 线长质量
wl_diffs = []
for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et_wl = int(data[circ]['etroute']['total_wirelength'])
        rw_wl = int(data[circ]['rwroute']['total_wirelength'])
        if rw_wl > 0:
            wl_diffs.append((et_wl - rw_wl) / rw_wl * 100)

avg_wl_diff = sum(wl_diffs) / len(wl_diffs) if wl_diffs else 0
print(f"✓ 平均线长差异: {avg_wl_diff:+.2f}% (负值=ETRoute更优)")
print("=" * 80)
