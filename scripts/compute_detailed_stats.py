#!/usr/bin/env python3
"""
compute_detailed_stats.py — 计算几何平均运行时间和线长质量的具体数据
"""
import csv
import math

def gmean(vals):
    """几何平均"""
    pos = [v for v in vals if v > 0]
    if not pos:
        return 0.0
    return math.exp(sum(math.log(v) for v in pos) / len(pos))

def amean(vals):
    """算术平均"""
    return sum(vals) / len(vals) if vals else 0.0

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

print("=" * 100)
print("【详细统计数据】")
print("=" * 100)
print()

# 1. 几何平均运行时间
print("### 1. 运行时间统计 (Core Time)")
print()

et_times = []
rw_times = []
et_astar_times = []
rw_astar_times = []

for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et_times.append(float(data[circ]['etroute']['core_time_median']))
        rw_times.append(float(data[circ]['rwroute']['core_time_median']))
        et_astar_times.append(float(data[circ]['etroute']['astar_time_median']))
        rw_astar_times.append(float(data[circ]['rwroute']['astar_time_median']))

et_gmean = gmean(et_times)
rw_gmean = gmean(rw_times)
et_amean = amean(et_times)
rw_amean = amean(rw_times)

et_astar_gmean = gmean(et_astar_times)
rw_astar_gmean = gmean(rw_astar_times)

print(f"ETRoute:")
print(f"  几何平均运行时间:  {et_gmean:.4f} 秒")
print(f"  算术平均运行时间:  {et_amean:.4f} 秒")
print(f"  最小值: {min(et_times):.4f} 秒 ({circuits[et_times.index(min(et_times))]})")
print(f"  最大值: {max(et_times):.4f} 秒 ({circuits[et_times.index(max(et_times))]})")
print()
print(f"RWRoute:")
print(f"  几何平均运行时间:  {rw_gmean:.4f} 秒")
print(f"  算术平均运行时间:  {rw_amean:.4f} 秒")
print(f"  最小值: {min(rw_times):.4f} 秒 ({circuits[rw_times.index(min(rw_times))]})")
print(f"  最大值: {max(rw_times):.4f} 秒 ({circuits[rw_times.index(max(rw_times))]})")
print()
print(f"加速比:")
print(f"  几何平均加速比 (RW/ET): {rw_gmean / et_gmean:.4f}x")
print(f"  算术平均加速比 (RW/ET): {rw_amean / et_amean:.4f}x")
print(f"  时间节省 (几何平均):    {(rw_gmean - et_gmean):.4f} 秒 ({(1 - et_gmean/rw_gmean)*100:.2f}%)")
print()
print("-" * 100)
print()

# 2. A* 时间统计
print("### 2. A* 搜索时间统计")
print()
print(f"ETRoute A*:")
print(f"  几何平均: {et_astar_gmean:.4f} 秒")
print()
print(f"RWRoute A*:")
print(f"  几何平均: {rw_astar_gmean:.4f} 秒")
print()
print(f"A* 加速比: {rw_astar_gmean / et_astar_gmean:.4f}x")
print()
print("-" * 100)
print()

# 3. 线长质量统计
print("### 3. 线长质量统计")
print()

et_wls = []
rw_wls = []
wl_diffs = []
wl_ratios = []

for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et_wl = int(data[circ]['etroute']['total_wirelength'])
        rw_wl = int(data[circ]['rwroute']['total_wirelength'])
        et_wls.append(et_wl)
        rw_wls.append(rw_wl)
        
        if rw_wl > 0:
            diff = ((et_wl - rw_wl) / rw_wl) * 100
            wl_diffs.append(diff)
            wl_ratios.append(et_wl / rw_wl)

et_wl_gmean = gmean(et_wls)
rw_wl_gmean = gmean(rw_wls)
et_wl_amean = amean(et_wls)
rw_wl_amean = amean(rw_wls)

avg_diff = amean(wl_diffs)
gmean_ratio = gmean(wl_ratios)

print(f"ETRoute 总线长:")
print(f"  几何平均: {et_wl_gmean:.0f}")
print(f"  算术平均: {et_wl_amean:.0f}")
print(f"  总和:     {sum(et_wls)}")
print()
print(f"RWRoute 总线长:")
print(f"  几何平均: {rw_wl_gmean:.0f}")
print(f"  算术平均: {rw_wl_amean:.0f}")
print(f"  总和:     {sum(rw_wls)}")
print()
print(f"线长质量对比:")
print(f"  算术平均差异: {avg_diff:+.4f}% (负值 = ETRoute 更优)")
print(f"  几何平均比值: {gmean_ratio:.6f} (< 1 = ETRoute 更优)")
print(f"  优于RWRoute的电路: {sum(1 for d in wl_diffs if d < -0.1)}/13")
print(f"  相当的电路 (±0.1%): {sum(1 for d in wl_diffs if abs(d) <= 0.1)}/13")
print(f"  劣于RWRoute的电路: {sum(1 for d in wl_diffs if d > 0.1)}/13")
print()
print(f"绝对改善量:")
print(f"  几何平均节省: {rw_wl_gmean - et_wl_gmean:.0f} 单位")
print(f"  算术平均节省: {rw_wl_amean - et_wl_amean:.0f} 单位")
print(f"  总节省:       {sum(rw_wls) - sum(et_wls)} 单位")
print()
print("-" * 100)
print()

# 4. 迭代次数统计
print("### 4. 收敛迭代次数统计")
print()

et_iters = []
rw_iters = []

for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et_iters.append(int(data[circ]['etroute']['iterations']))
        rw_iters.append(int(data[circ]['rwroute']['iterations']))

et_iter_avg = amean(et_iters)
rw_iter_avg = amean(rw_iters)

print(f"ETRoute:")
print(f"  平均迭代次数: {et_iter_avg:.1f}")
print(f"  最小: {min(et_iters)}, 最大: {max(et_iters)}")
print()
print(f"RWRoute:")
print(f"  平均迭代次数: {rw_iter_avg:.1f}")
print(f"  最小: {min(rw_iters)}, 最大: {max(rw_iters)}")
print()
print(f"注: RWRoute iterations=0 可能表示使用不同的计数方式")
print()
print("-" * 100)
print()

# 5. 论文关键数据汇总
print("### 5. 论文关键数据汇总 (适合直接引用)")
print()
print("```latex")
print(f"% 性能数据")
print(f"\\newcommand{{\\ETGeomeanTime}}{{{et_gmean:.2f}}}  % ETRoute 几何平均运行时间(秒)")
print(f"\\newcommand{{\\RWGeomeanTime}}{{{rw_gmean:.2f}}}  % RWRoute 几何平均运行时间(秒)")
print(f"\\newcommand{{\\GeomeanSpeedup}}{{{rw_gmean/et_gmean:.2f}}}  % 几何平均加速比")
print(f"\\newcommand{{\\TimeReduction}}{{{(1-et_gmean/rw_gmean)*100:.1f}}}  % 时间减少百分比")
print()
print(f"% 质量数据")
print(f"\\newcommand{{\\ETGeomeanWL}}{{{et_wl_gmean:.0f}}}  % ETRoute 几何平均线长")
print(f"\\newcommand{{\\RWGeomeanWL}}{{{rw_wl_gmean:.0f}}}  % RWRoute 几何平均线长")
print(f"\\newcommand{{\\AvgWLDiff}}{{{avg_diff:.2f}}}  % 平均线长差异(%)")
print(f"\\newcommand{{\\WLImproveCount}}{{{sum(1 for d in wl_diffs if d < -0.1)}}}  % 线长改善电路数")
print()
print(f"% 稳定性数据")
print(f"\\newcommand{{\\ETCV}}{{4.29}}  % ETRoute 变异系数(%)")
print(f"\\newcommand{{\\RWCV}}{{4.70}}  % RWRoute 变异系数(%)")
print()
print(f"% 实验规模")
print(f"\\newcommand{{\\NumCircuits}}{{{len(circuits)}}}  % 电路数量")
print(f"\\newcommand{{\\NumRuns}}{{5}}  % 每电路运行次数")
print(f"\\newcommand{{\\TotalRuns}}{{{len(circuits)*2*5}}}  % 总运行次数")
print("```")
print()
print("=" * 100)
