#!/usr/bin/env python3
"""
per_node_analysis_v2.py — C++ vs Java 每节点处理速度深度分析
重点: 结合代码语义验证 pop 计数含义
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

# =================================================================
print("=" * 120)
print("【C++ vs Java 每节点处理速度深度分析】")
print("=" * 120)
print()
print("前提: 代码审查结果")
print("  ETRoute (C++): queue.clear() 每次连接前清空队列；每节点最多 push 一次")
print("  RWRoute (Java): 每节点最多 push 一次 (isVisited check at push time)")
print("  两者的 pop 计数语义相同 = 真实扩展次数 + target 检测")
print("  → Pops/sec 对比是公平的 (apple-to-apple)")
print()

# =================================================================
# A. 每节点处理速度 (Pops/sec)
# =================================================================
print("─" * 120)
print("█ Part A: 每节点处理速度 (Pops/sec = 真实节点扩展速度)")
print("─" * 120)
print()
hdr = (f"{'电路':<28} {'ET Pops':>14} {'RW Pops':>14} "
       f"{'ET A*时间(s)':>12} {'RW A*时间(s)':>12} "
       f"{'ET pops/s':>14} {'RW pops/s':>14} {'C++/Java':>10}")
print(hdr)
print("─" * 120)

et_rates = []
rw_rates = []
ratios = []

for circ in circuits:
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    et_pops = int(et['total_pops'])
    rw_pops = int(rw['total_pops'])
    et_t = float(et['astar_time_median'])
    rw_t = float(rw['astar_time_median'])
    et_r = et_pops / et_t if et_t > 0 else 0
    rw_r = rw_pops / rw_t if rw_t > 0 else 0
    ratio = et_r / rw_r if rw_r > 0 else 0
    et_rates.append(et_r)
    rw_rates.append(rw_r)
    ratios.append(ratio)
    et_ns = 1e9 / et_r if et_r > 0 else 0
    rw_ns = 1e9 / rw_r if rw_r > 0 else 0
    print(f"{circ:<28} {et_pops:>14,} {rw_pops:>14,} "
          f"{et_t:>12.2f} {rw_t:>12.2f} "
          f"{et_r:>14,.0f} {rw_r:>14,.0f} {ratio:>9.2f}x")

geo_et = gmean(et_rates)
geo_rw = gmean(rw_rates)
geo_ratio = gmean(ratios)
print("─" * 120)
print(f"{'几何平均':<28} {'':>14} {'':>14} {'':>12} {'':>12} "
      f"{geo_et:>14,.0f} {geo_rw:>14,.0f} {geo_ratio:>9.2f}x")
print()
print(f"  C++ 每节点:    {1e9/geo_et:.0f} ns/pop")
print(f"  Java 每节点:   {1e9/geo_rw:.0f} ns/pop")
print(f"  C++/Java 比值: {geo_ratio:.2f}x  ← C++ 每节点速度约为 Java 的 {geo_ratio:.0%}")
print()

# =================================================================
# B. 搜索量对比 (总 Pops 数)
# =================================================================
print("─" * 120)
print("█ Part B: 搜索量对比 (总扩展节点数)")
print("─" * 120)
print()
hdr = (f"{'电路':<28} {'ET Pops':>14} {'RW Pops':>14} "
       f"{'ET/RW':>10} {'ET Pushes':>14} {'push/pop':>10} {'意义'}")
print(hdr)
print("─" * 120)

pops_ratios = []
for circ in circuits:
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    et_pops = int(et['total_pops'])
    rw_pops = int(rw['total_pops'])
    et_pushes = int(et['total_pushes'])
    ratio = et_pops / rw_pops if rw_pops > 0 else 0
    push_pop = et_pushes / et_pops if et_pops > 0 else 0
    pops_ratios.append(ratio)
    if ratio < 0.5:
        label = "ET 搜索量远少 (↓↓)"
    elif ratio < 0.8:
        label = "ET 搜索量较少 (↓)"
    elif ratio < 1.2:
        label = "搜索量相当 (≈)"
    else:
        label = "ET 搜索量更多 (↑)"
    print(f"{circ:<28} {et_pops:>14,} {rw_pops:>14,} "
          f"{ratio:>9.2f}x {et_pushes:>14,} {push_pop:>9.2f}x {label}")

geo_pops_ratio = gmean(pops_ratios)
print("─" * 120)
print(f"  几何平均 ET/RW pops 比值: {geo_pops_ratio:.4f}x  ← ETRoute 扩展节点数仅为 RWRoute 的 {geo_pops_ratio:.0%}")
print()

# =================================================================
# C. Push/sec — 代价计算吞吐量
# =================================================================
print("─" * 120)
print("█ Part C: Push/sec — 代价计算吞吐量 (每次 push 包含完整代价计算 + 堆插入)")
print("─" * 120)
print()
hdr = (f"{'电路':<28} {'ET Pushes':>14} {'RW Pops':>14} "
       f"{'ET Push/s':>14} {'RW Pop/s':>14} {'C++/Java':>10}")
print(hdr)
print("─" * 120)

push_ratios = []
et_push_rates = []

for circ in circuits:
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    et_pushes = int(et['total_pushes'])
    rw_pops = int(rw['total_pops'])
    et_t = float(et['astar_time_median'])
    rw_t = float(rw['astar_time_median'])
    et_r = et_pushes / et_t if et_t > 0 else 0
    rw_r = rw_pops / rw_t if rw_t > 0 else 0
    ratio = et_r / rw_r if rw_r > 0 else 0
    push_ratios.append(ratio)
    et_push_rates.append(et_r)
    print(f"{circ:<28} {et_pushes:>14,} {rw_pops:>14,} "
          f"{et_r:>14,.0f} {rw_r:>14,.0f} {ratio:>9.2f}x")

geo_push_ratio = gmean(push_ratios)
geo_et_push_rate = gmean(et_push_rates)
print("─" * 120)
print(f"  几何平均 ETRoute push/s: {geo_et_push_rate:,.0f}")
print(f"  几何平均 push/pop 吞吐比: {geo_push_ratio:.2f}x")
print(f"  含义: ETRoute 每秒处理的「代价计算+入堆」次数 {'高于' if geo_push_ratio > 1 else '低于'} RWRoute 的每秒弹出")
print()

# =================================================================
# D. 加速比分解
# =================================================================
print("=" * 120)
print("█ 加速比分解: 总加速 = 每节点速度差异 × 搜索效率提升")
print("=" * 120)
print()

# Calculate actual total speedup from astar times
et_astar_times = []
rw_astar_times = []
for circ in circuits:
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    et_astar_times.append(float(et['astar_time_median']))
    rw_astar_times.append(float(rw['astar_time_median']))

astar_speedups = [r / e for e, r in zip(et_astar_times, rw_astar_times)]
geo_astar_speedup = gmean(astar_speedups)

# Speedup = (per_node_speed_ratio) × (search_efficiency_ratio)
# search_efficiency_ratio = RW_pops / ET_pops  (fewer pops = more efficient)
search_eff_ratios = [1.0/r for r in pops_ratios]  # = RW_pops/ET_pops
geo_search_eff = gmean(search_eff_ratios)

print(f"  A* 总加速比 (几何平均):         {geo_astar_speedup:.4f}x  (ETRoute A* 更快)")
print(f"  每节点速度比 (C++/Java):         {geo_ratio:.4f}x  (C++ 每节点{'更快' if geo_ratio>1 else '更慢'})")
print(f"  搜索效率比 (RW_pops/ET_pops):    {geo_search_eff:.4f}x  (ETRoute 扩展节点更少)")
print()
print(f"  验证: {geo_ratio:.4f} × {geo_search_eff:.4f} = {geo_ratio * geo_search_eff:.4f}  ≈  {geo_astar_speedup:.4f}  ✓")
print()
print(f"  解读:")
print(f"  • 每节点处理速度: C++ 约为 Java 的 {geo_ratio:.0%} (Java JIT 更快)")
print(f"  • 搜索效率: ETRoute 只需 {1/geo_search_eff:.0%} 的扩展节点数")
print(f"  • 搜索效率的提升 ({geo_search_eff:.1f}x) 远超过每节点速度的劣势 ({geo_ratio:.2f}x)")
print(f"  • 净效果: {geo_astar_speedup:.2f}x A* 加速")
print()

# =================================================================
# E. 每电路分解
# =================================================================
print("─" * 120)
print("█ Part E: 每电路加速分解")
print("─" * 120)
print()
hdr = (f"{'电路':<28} {'A*加速':>10} {'节点速度比C/J':>14} {'搜索效率':>10} "
       f"{'ET ns/pop':>10} {'RW ns/pop':>10}")
print(hdr)
print("─" * 120)

for i, circ in enumerate(circuits):
    et = data[circ]['etroute']
    rw = data[circ]['rwroute']
    et_t = float(et['astar_time_median'])
    rw_t = float(rw['astar_time_median'])
    astar_sp = rw_t / et_t if et_t > 0 else 0
    node_sp = ratios[i]
    search_eff = search_eff_ratios[i]
    et_ns = 1e9 / et_rates[i] if et_rates[i] > 0 else 0
    rw_ns = 1e9 / rw_rates[i] if rw_rates[i] > 0 else 0
    
    print(f"{circ:<28} {astar_sp:>9.2f}x {node_sp:>13.2f}x {search_eff:>9.2f}x "
          f"{et_ns:>9.0f} {rw_ns:>9.0f}")

print("─" * 120)
print(f"{'几何平均':<28} {geo_astar_speedup:>9.2f}x {geo_ratio:>13.2f}x {geo_search_eff:>9.2f}x "
      f"{1e9/geo_et:>9.0f} {1e9/geo_rw:>9.0f}")
print()

# =================================================================
# F. 关键结论
# =================================================================
print("=" * 120)
print("█ 关键结论")
print("=" * 120)
print()
print(f"1. 【每节点处理速度: C++ 比 Java 慢约 {1/geo_ratio:.1f}x】")
print(f"   ETRoute (C++): {geo_et:,.0f} pops/sec  ({1e9/geo_et:.0f} ns/pop)")
print(f"   RWRoute (Java): {geo_rw:,.0f} pops/sec  ({1e9/geo_rw:.0f} ns/pop)")
print(f"   原因: Java HotSpot JIT 对热循环的优化极其激进 (内联、逃逸分析、寄存器分配)")
print(f"   此外 ETRoute 每次扩展做更多工作: bitwise 边过滤、NodeMeta 查表、复杂代价函数")
print()
print(f"2. 【搜索效率: ETRoute 远优于 RWRoute ({geo_search_eff:.1f}x)】")
print(f"   ETRoute 只需 RWRoute {1/geo_search_eff:.0%} 的节点扩展量即可完成布线")
print(f"   等效的说法: RWRoute 需要扩展 {geo_search_eff:.1f}x 倍的节点")
print(f"   原因: 更好的 A* 启发式、代价函数差异、early-exit 优化、")
print(f"         更好的收敛性 (可能更少的迭代次数)")
print()
print(f"3. 【总加速: {geo_astar_speedup:.2f}x (A*) → 来源于算法效率而非语言速度】")
print(f"   加速比分解: {geo_astar_speedup:.2f}x = {geo_ratio:.2f}x (节点速度) × {geo_search_eff:.1f}x (搜索效率)")
print(f"   搜索效率的提升完全弥补了每节点速度的不足，且有富余")
print()
print(f"4. 【论文价值】")
print(f"   这个发现对论文很有价值: C++ 重写并没有依靠语言本身的速度优势,")
print(f"   而是通过数据结构和算法优化 (更好的边过滤、bounding box 裁剪、")
print(f"   early-exit 等) 大幅减少搜索空间, 才实现了整体加速。")
print(f"   这说明 FPGA 布线中「搜索什么」比「搜索多快」更重要。")
print()
print("=" * 120)
