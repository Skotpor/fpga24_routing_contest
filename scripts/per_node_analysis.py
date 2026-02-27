#!/usr/bin/env python3
"""
per_node_analysis.py — 分析 C++ vs Java 每节点处理速度
"""
import csv
import math

def gmean(vals):
    pos = [v for v in vals if v > 0]
    if not pos:
        return 0.0
    return math.exp(sum(math.log(v) for v in pos) / len(pos))

csv_file = "/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/benchmark_summary.csv"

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

# ===================================================================
# 1. 每节点处理速度对比
# ===================================================================
# ETRoute 报告 total_pushes 和 total_pops
# RWRoute 只报告 total_pops (nodes popped from queue)
# 
# 公平比较方式：
# A) Pops/sec — 两者都有 pops 数据
# B) Total_ops/sec — ETRoute 用 pushes (因为每个 push 包含代价计算), RWRoute 用 pops 

print("=" * 150)
print("【每节点处理速度分析: C++ (ETRoute) vs Java (RWRoute)】")
print("=" * 150)
print()

print("### 方法A: Pops/sec 对比 (从堆中弹出节点的速度)")
print()
print(f"{'电路':<28} {'ET Pops':<14} {'RW Pops':<14} {'ET A*时间':<12} {'RW A*时间':<12} "
      f"{'ET Pops/s':<14} {'RW Pops/s':<14} {'C++/Java比':<12}")
print("-" * 150)

et_pops_rates = []
rw_pops_rates = []
ratios_pops = []

for circ in circuits:
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    
    et_pops = int(et['total_pops'])
    rw_pops = int(rw['total_pops'])
    et_ast = float(et['astar_time_median'])
    rw_ast = float(rw['astar_time_median'])
    
    et_rate = et_pops / et_ast if et_ast > 0 else 0
    rw_rate = rw_pops / rw_ast if rw_ast > 0 else 0
    ratio = et_rate / rw_rate if rw_rate > 0 else 0
    
    et_pops_rates.append(et_rate)
    rw_pops_rates.append(rw_rate)
    if ratio > 0:
        ratios_pops.append(ratio)
    
    print(f"{circ:<28} {et_pops:<14,} {rw_pops:<14,} {et_ast:<12.2f} {rw_ast:<12.2f} "
          f"{et_rate:<14,.0f} {rw_rate:<14,.0f} {ratio:<12.2f}x")

geo_et_rate = gmean(et_pops_rates)
geo_rw_rate = gmean(rw_pops_rates)
geo_ratio = gmean(ratios_pops)

print("-" * 150)
print(f"{'几何平均':<28} {'':<14} {'':<14} {'':<12} {'':<12} "
      f"{geo_et_rate:<14,.0f} {geo_rw_rate:<14,.0f} {geo_ratio:<12.2f}x")
print("=" * 150)
print()

# ===================================================================
# 2. Pushes/sec — ETRoute 特有指标 (代价计算+入堆)
# ===================================================================
print("### 方法B: ETRoute Pushes/sec vs RWRoute Pops/sec")
print("   (ETRoute每push包含完整代价计算；RWRoute每pop包含代价计算+邻居扩展)")
print()
print(f"{'电路':<28} {'ET Pushes':<14} {'RW Pops':<14} {'ET A*时间':<12} {'RW A*时间':<12} "
      f"{'ET Push/s':<14} {'RW Pop/s':<14} {'C++/Java比':<12}")
print("-" * 150)

ratios_push = []
for circ in circuits:
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    
    et_pushes = int(et['total_pushes'])
    rw_pops = int(rw['total_pops'])
    et_ast = float(et['astar_time_median'])
    rw_ast = float(rw['astar_time_median'])
    
    et_rate = et_pushes / et_ast if et_ast > 0 else 0
    rw_rate = rw_pops / rw_ast if rw_ast > 0 else 0
    ratio = et_rate / rw_rate if rw_rate > 0 else 0
    
    if ratio > 0:
        ratios_push.append(ratio)
    
    print(f"{circ:<28} {et_pushes:<14,} {rw_pops:<14,} {et_ast:<12.2f} {rw_ast:<12.2f} "
          f"{et_rate:<14,.0f} {rw_rate:<14,.0f} {ratio:<12.2f}x")

print("-" * 150)
print(f"{'几何平均 Push/Pop 吞吐比':<28} {'':<14} {'':<14} {'':<12} {'':<12} "
      f"{'':<14} {'':<14} {gmean(ratios_push):<12.2f}x")
print("=" * 150)
print()

# ===================================================================
# 3. 总操作量 (Push + Pop) 对比
# ===================================================================
print("### 方法C: 总操作量 (Pushes + Pops) 分析")
print("   ETRoute 的总操作量 vs RWRoute 的总操作量")
print()
print(f"{'电路':<28} {'ET Push+Pop':<16} {'RW Pops':<14} {'ET/RW比':<12} {'意义':<30}")
print("-" * 120)

for circ in circuits:
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    
    et_total = int(et['total_pushes']) + int(et['total_pops'])
    rw_total = int(rw['total_pops'])
    
    ratio = et_total / rw_total if rw_total > 0 else 0
    
    if ratio > 1.2:
        meaning = "ETRoute 搜索量更大 (但仍更快)"
    elif ratio < 0.8:
        meaning = "ETRoute 搜索量更小"
    else:
        meaning = "搜索量相当"
    
    print(f"{circ:<28} {et_total:<16,} {rw_total:<14,} {ratio:<12.2f}x {meaning:<30}")

print("=" * 120)
print()

# ===================================================================
# 4. 关键结论
# ===================================================================
print("=" * 100)
print("【关键结论】")
print("=" * 100)
print()
print(f"1. 每节点处理速度 (Pops/sec):")
print(f"   - C++ (ETRoute): 几何平均 {geo_et_rate:,.0f} pops/sec")
print(f"   - Java (RWRoute): 几何平均 {geo_rw_rate:,.0f} pops/sec")
print(f"   - C++ 比 Java 快: {geo_ratio:.2f}x (每节点处理)")
print()

# 计算"算法因素" vs "语言因素"
# speedup_total = 1.25x (几何平均加速比)
# speed_per_node = geo_ratio (纯节点处理速度比)
# 如果 ETRoute 搜索量更大, 那说明语言优势更大

et_total_ops_list = []
rw_total_ops_list = []
for circ in circuits:
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    et_total_ops_list.append(int(et['total_pops']))
    rw_total_ops_list.append(int(rw['total_pops']))

# 搜索量比
ops_ratios = [e / r for e, r in zip(et_total_ops_list, rw_total_ops_list) if r > 0]
geo_ops_ratio = gmean(ops_ratios)

print(f"2. 搜索量对比 (Pops):")
print(f"   - ETRoute 几何平均: {gmean(et_total_ops_list):,.0f} pops")
print(f"   - RWRoute 几何平均: {gmean(rw_total_ops_list):,.0f} pops")
print(f"   - ETRoute/RWRoute = {geo_ops_ratio:.4f}x")
if geo_ops_ratio < 1.0:
    print(f"   → ETRoute 搜索量更少 (减少 {(1-geo_ops_ratio)*100:.1f}%)，算法也有贡献")
else:
    print(f"   → ETRoute 搜索量更多 (增加 {(geo_ops_ratio-1)*100:.1f}%)，但仍更快，纯靠节点处理速度")

# 加速分解: total_speedup = per_node_speedup * (1 / ops_ratio)
# 如果 ops_ratio < 1 (ET搜索更少): 有算法贡献
# 如果 ops_ratio >= 1 (ET搜索更多): 全靠语言/实现
total_speedup = 1.2456  # from previous analysis

print()
print(f"3. 加速比分解:")
print(f"   总加速比 = 节点处理速度提升 × 搜索效率")
print(f"   {total_speedup:.4f}x = {geo_ratio:.4f}x × {total_speedup/geo_ratio:.4f}")
print(f"   - 节点处理速度贡献: {geo_ratio:.4f}x (C++ vs Java 语言+数据结构优化)")
print(f"   - 搜索效率贡献:     {total_speedup/geo_ratio:.4f} ({'ETRoute搜索更少' if total_speedup/geo_ratio > 1 else 'ETRoute搜索量更多，拖累了加速比'})")
print()
print("=" * 100)
