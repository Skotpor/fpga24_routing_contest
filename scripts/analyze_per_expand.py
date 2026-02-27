#!/usr/bin/env python3
"""
analyze_per_expand.py — 用 ns/expansion 对比 ETRoute vs RWRoute 单节点处理速度

为什么不用 ns/pop：
  ETRoute pops 包含 stale entries（lazy deletion 产生的过时条目）
  RWRoute pops = expansions（没有 stale，每个 pop 都是有效展开）
  因此 ns/pop 对 ETRoute 偏低——不是苹果对苹果的对比

ns/expansion 才是真正公平的对比：
  ETRoute expansion = pop 之后 stamp check 通过，真正展开邻居的次数
  RWRoute expansion = pops（每个pop都有效）
  两者语义完全一致：一次有效的节点展开操作耗时
"""
import re
import os
import math

circuits = [
    'logicnets_jscl', 'ispd16_example2', 'boom_med_pb', 'corescore_500_pb',
    'corescore_500', 'finn_radioml', 'corundum_25g', 'mlcad_d181_lefttwo3rds',
    'rosetta_fd', 'vtr_lu64peeng', 'vtr_mcml', 'koios_dla_like_large', 'boom_soc'
]

et_dir = '/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/etroute_rerun'
rw_dir = '/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/rwroute'

print()
print("=" * 120)
print("  ETRoute vs RWRoute 单节点处理速度对比 (ns/expansion)")
print("=" * 120)
print()
print(f"  {'电路':<28s} {'ET ns/exp':>10s} {'RW ns/exp':>10s} {'ET/RW':>8s} | "
      f"{'ET ns/pop':>10s} {'RW ns/pop':>10s} {'ET/RW':>8s} | {'stale%':>7s}")
print("-" * 120)

ratios_exp = []
ratios_pop = []
et_abs_ns = []
rw_abs_ns = []

for circ in circuits:
    # Use run3 (median run)
    et_log = os.path.join(et_dir, f'{circ}_etroute_run3.log')
    rw_log = os.path.join(rw_dir, f'{circ}_rwroute_run3.log')

    et_astar = et_exp = 0
    rw_astar = rw_exp = rw_pops = 0

    # ETRoute: get astar_total_sec and total_expansions
    with open(et_log) as f:
        for line in f:
            m = re.search(r'pf-astar total_sec=([0-9.eE+-]+) total_expansions=(\d+)', line)
            if m:
                et_astar = float(m.group(1))
                et_exp = int(m.group(2))

    # ETRoute: sum iter_pops across all iterations
    et_pops = 0
    with open(et_log) as f:
        for line in f:
            m = re.search(r'\[route\] pf iter=\d+ .* iter_pops=(\d+)', line)
            if m:
                et_pops += int(m.group(1))

    # RWRoute: pops = expansions
    with open(rw_log) as f:
        for line in f:
            m = re.search(r'astar_total_sec=([0-9.eE+-]+) total_expansions=(\d+)', line)
            if m:
                rw_astar = float(m.group(1))
                rw_exp = int(m.group(2))
            m2 = re.search(r'Nodes popped:\s+(\d+)', line)
            if m2:
                rw_pops = int(m2.group(1))

    et_ns_exp = et_astar / et_exp * 1e9 if et_exp > 0 else 0
    rw_ns_exp = rw_astar / rw_exp * 1e9 if rw_exp > 0 else 0
    et_ns_pop = et_astar / et_pops * 1e9 if et_pops > 0 else 0
    rw_ns_pop = rw_astar / rw_pops * 1e9 if rw_pops > 0 else 0

    r_exp = et_ns_exp / rw_ns_exp if rw_ns_exp > 0 else 0
    r_pop = et_ns_pop / rw_ns_pop if rw_ns_pop > 0 else 0
    stale_pct = (1 - et_exp / et_pops) * 100 if et_pops > 0 else 0

    ratios_exp.append(r_exp)
    ratios_pop.append(r_pop)
    et_abs_ns.append(et_ns_exp)
    rw_abs_ns.append(rw_ns_exp)

    print(f"  {circ:<28s} {et_ns_exp:10.0f} {rw_ns_exp:10.0f} {r_exp:7.3f}x | "
          f"{et_ns_pop:10.0f} {rw_ns_pop:10.0f} {r_pop:7.3f}x | {stale_pct:6.1f}%")

gmean_exp = math.exp(sum(math.log(r) for r in ratios_exp) / len(ratios_exp))
gmean_pop = math.exp(sum(math.log(r) for r in ratios_pop) / len(ratios_pop))
avg_et = sum(et_abs_ns) / len(et_abs_ns)
avg_rw = sum(rw_abs_ns) / len(rw_abs_ns)

print("-" * 120)
print(f"  {'几何平均':<28s} {'':>10s} {'':>10s} {gmean_exp:7.3f}x | "
      f"{'':>10s} {'':>10s} {gmean_pop:7.3f}x |")

print()
print("=" * 120)
print("  结论:")
print(f"    ns/expansion 比值 (几何平均): {gmean_exp:.3f}x  ← 真正的单节点处理速度对比")
print(f"    ns/pop 比值 (几何平均):       {gmean_pop:.3f}x  ← 含 stale，不完全公平")
print()
print(f"    ETRoute 平均 ns/expansion:    {avg_et:.0f} ns")
print(f"    RWRoute 平均 ns/expansion:    {avg_rw:.0f} ns")
print()
print("  分析:")
if gmean_exp < 1.0:
    pct = (1 - gmean_exp) * 100
    print(f"    ETRoute 单次有效展开比 RWRoute 快 {pct:.1f}%")
else:
    pct = (gmean_exp - 1) * 100
    print(f"    ETRoute 单次有效展开比 RWRoute 慢 {pct:.1f}%")
print()
print("  参考：C++ vs Java 性能差异的来源:")
print("    1. 数据布局: ETRoute 用 SOA/cache-aligned struct, Java 是对象引用间接访问")
print("    2. 优先队列: ETRoute 用 std::priority_queue (binary heap), RWRoute 用 PriorityQueue")
print("    3. 内存分配: ETRoute 预分配数组, Java 有 GC 开销")
print("    4. 分支预测: C++ 编译器可内联 + PGO, Java JIT 也很好但有 warm-up")
print("    5. 代价函数: 两者计算略有不同 (ETRoute 有更多 lookup table)")
print("    6. 但 Java JIT (C2) 对这类热循环优化很好，差距在 10~30% 是典型范围")
print("=" * 120)
