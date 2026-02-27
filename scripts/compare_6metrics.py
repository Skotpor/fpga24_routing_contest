#!/usr/bin/env python3
"""
compare_6metrics.py — ETRoute vs RWRoute 6项核心指标绝对公平对比

6个核心指标:
  1. total_pushes   — 优先队列 push/add 操作次数（全迭代累计）
  2. total_pops     — 优先队列 pop/poll 操作次数（全迭代累计）
  3. core_time_sec  — 核心布线时间秒数（全迭代累计）
  4. total_wl       — 总线长（PIP 曼哈顿距离，布线完成后计算）
  5. critical_path_wl — 关键路径线长（wa.py 计算）
  6. iterations     — Pathfinder 迭代总次数

公平性保障:
  - pushes: 两个路由器都是精确的 queue.add/push 调用次数
    ETRoute: 直接计数 queue.push()（含重复节点的 lazy deletion 推入）
    RWRoute: 通过 popped+remaining+flushed 守恒律精确计算
  - pops:   两个路由器都是精确的 queue.poll/pop 调用次数
    ETRoute: 直接计数 queue.pop()（含被 stamp check 跳过的 stale 条目）
    RWRoute: 直接计数 queue.poll()（无 stale 条目，因 visited check 防止重复推入）
  - core_time: 两个路由器都是 rip-up + A*搜索 + commit 的累计时间
  - total_wl: 两个路由器使用相同计算方法（PIP 节点间曼哈顿距离）
  - critical_path_wl: 都通过 wa.py --mode cp 计算
    注意: ETRoute 的 .phys 输出含 stubs，wa.py 返回 0，需要通过其他方式获取
  - iterations: 两个路由器都是 pathfinder 迭代总次数

用法:
    python3 scripts/compare_6metrics.py [CSV_PATH]

指定 CSV 路径，默认使用 corrected_baseline 的 benchmark_raw.csv
"""
import csv
import math
import statistics
import sys
from collections import defaultdict

DEFAULT_CSV = "/media/lyz/DataDisk/FPGA24_base/experiments/corrected_baseline/benchmark_raw.csv"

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

def read_data(csv_path):
    """读取 CSV, 按 (circuit, router) 分组"""
    groups = defaultdict(lambda: {
        "core_times": [], "astar_times": [],
        "total_wl": [], "cp_wl": [],
        "pops": [], "pushes": [],
        "iters": [], "converged": []
    })
    with open(csv_path, 'r') as f:
        reader = csv.DictReader(f)
        for row in reader:
            key = (row["circuit"], row["router"])
            g = groups[key]
            g["core_times"].append(float(row["core_time_sec"]))
            g["astar_times"].append(float(row["astar_time_sec"]))
            g["total_wl"].append(int(float(row["total_wirelength"])))
            g["cp_wl"].append(int(float(row.get("critical_path_wl", "0"))))
            g["pops"].append(int(float(row["total_pops"])))
            g["pushes"].append(int(float(row["total_pushes"])))
            g["iters"].append(int(float(row["iterations"])))
            g["converged"].append(int(float(row.get("converged", "0"))))
    return groups


def median(vals):
    return statistics.median(vals) if vals else 0.0

def gmean(vals):
    pos = [v for v in vals if v > 0]
    if not pos:
        return 0.0
    return math.exp(sum(math.log(v) for v in pos) / len(pos))

def fmt_int(v):
    """整数千分位格式化"""
    return f"{int(v):,}"

def fmt_pct(v):
    """百分比"""
    return f"{v:+.2f}%"

def fmt_ratio(v):
    return f"{v:.3f}x"


def main():
    csv_path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_CSV
    data = read_data(csv_path)

    print()
    print("=" * 140)
    print("  ETRoute vs RWRoute 6项核心指标公平对比")
    print("=" * 140)

    # ===== 指标语义说明 =====
    print()
    print("  指标语义对齐说明:")
    print("    pushes:    queue.add/push 精确调用次数（全迭代累计）")
    print("      ETRoute — 直接计数 queue.push(), 含 lazy deletion 重复推入")
    print("      RWRoute — popped + remaining + flushed 守恒律, 等于精确 push 数")
    print("    pops:      queue.poll/pop 精确调用次数（全迭代累计）")
    print("      ETRoute — 含 stale 条目（stamp check 失败后 skip 的 pop）")
    print("      RWRoute — 无 stale（visited check 防止重复推入）")
    print("    core_time: rip-up + A*搜索 + commit 累计时间（全迭代累计）")
    print("    total_wl:  PIP 节点间曼哈顿距离（布线完成后计算，方法相同）")
    print("    cp_wl:     关键路径线长（wa.py, ETRoute 因 stubs 问题可能为 0）")
    print("    iters:     Pathfinder 迭代总次数")
    print()

    # ===== Table 1: 核心布线时间 =====
    print("-" * 140)
    print(f"  {'电路':<28s} {'ET core(s)':>12s} {'RW core(s)':>12s} {'加速比':>10s} | "
          f"{'ET astar(s)':>12s} {'RW astar(s)':>12s} {'加速比':>10s}")
    print("-" * 140)
    time_speedups = []
    astar_speedups = []
    for circ in CIRCUITS:
        et = data.get((circ, "etroute"))
        rw = data.get((circ, "rwroute"))
        if not et or not rw:
            continue
        et_core = median(et["core_times"])
        rw_core = median(rw["core_times"])
        et_astar = median(et["astar_times"])
        rw_astar = median(rw["astar_times"])
        core_sp = rw_core / et_core if et_core > 0 else float('inf')
        astar_sp = rw_astar / et_astar if et_astar > 0 else float('inf')
        time_speedups.append(core_sp)
        astar_speedups.append(astar_sp)
        print(f"  {circ:<28s} {et_core:>12.2f} {rw_core:>12.2f} {fmt_ratio(core_sp):>10s} | "
              f"{et_astar:>12.2f} {rw_astar:>12.2f} {fmt_ratio(astar_sp):>10s}")
    print("-" * 140)
    print(f"  {'几何平均':<28s} {'':>12s} {'':>12s} {fmt_ratio(gmean(time_speedups)):>10s} | "
          f"{'':>12s} {'':>12s} {fmt_ratio(gmean(astar_speedups)):>10s}")
    print()

    # ===== Table 2: 搜索统计 (pops, pushes, iters) =====
    print("-" * 140)
    print(f"  {'电路':<28s} {'ET pops':>14s} {'RW pops':>14s} {'ET/RW':>8s} | "
          f"{'ET pushes':>14s} {'RW pushes':>14s} {'ET/RW':>8s} | "
          f"{'ET iters':>8s} {'RW iters':>8s}")
    print("-" * 140)
    pop_ratios = []
    push_ratios = []
    for circ in CIRCUITS:
        et = data.get((circ, "etroute"))
        rw = data.get((circ, "rwroute"))
        if not et or not rw:
            continue
        et_pops = median(et["pops"])
        rw_pops = median(rw["pops"])
        et_pushes = median(et["pushes"])
        rw_pushes = median(rw["pushes"])
        et_iters = median(et["iters"])
        rw_iters = median(rw["iters"])
        pop_r = et_pops / rw_pops if rw_pops > 0 else float('inf')
        push_r = et_pushes / rw_pushes if rw_pushes > 0 else float('inf')
        pop_ratios.append(pop_r)
        push_ratios.append(push_r)
        print(f"  {circ:<28s} {fmt_int(et_pops):>14s} {fmt_int(rw_pops):>14s} {fmt_ratio(pop_r):>8s} | "
              f"{fmt_int(et_pushes):>14s} {fmt_int(rw_pushes):>14s} {fmt_ratio(push_r):>8s} | "
              f"{int(et_iters):>8d} {int(rw_iters):>8d}")
    print("-" * 140)
    print(f"  {'几何平均':<28s} {'':>14s} {'':>14s} {fmt_ratio(gmean(pop_ratios)):>8s} | "
          f"{'':>14s} {'':>14s} {fmt_ratio(gmean(push_ratios)):>8s} |")
    print()

    # ===== Table 3: 线长 =====
    print("-" * 140)
    print(f"  {'电路':<28s} {'ET total_wl':>14s} {'RW total_wl':>14s} {'差异':>10s} | "
          f"{'ET cp_wl':>10s} {'RW cp_wl':>10s} {'差异':>10s}")
    print("-" * 140)
    wl_diffs = []
    for circ in CIRCUITS:
        et = data.get((circ, "etroute"))
        rw = data.get((circ, "rwroute"))
        if not et or not rw:
            continue
        et_wl = median(et["total_wl"])
        rw_wl = median(rw["total_wl"])
        et_cp = median(et["cp_wl"])
        rw_cp = median(rw["cp_wl"])
        wl_diff = (et_wl - rw_wl) / rw_wl * 100 if rw_wl > 0 else 0.0
        cp_diff_s = "N/A" if et_cp == 0 else fmt_pct((et_cp - rw_cp) / rw_cp * 100) if rw_cp > 0 else "N/A"
        wl_diffs.append(wl_diff)
        print(f"  {circ:<28s} {fmt_int(et_wl):>14s} {fmt_int(rw_wl):>14s} {fmt_pct(wl_diff):>10s} | "
              f"{fmt_int(et_cp):>10s} {fmt_int(rw_cp):>10s} {cp_diff_s:>10s}")
    print("-" * 140)
    avg_wl_diff = sum(wl_diffs) / len(wl_diffs) if wl_diffs else 0
    print(f"  {'平均':<28s} {'':>14s} {'':>14s} {fmt_pct(avg_wl_diff):>10s} |")
    print()

    # ===== Table 4: 每节点搜索效率 =====
    print("-" * 140)
    print(f"  {'电路':<28s} {'ET ns/pop':>10s} {'RW ns/pop':>10s} {'ET/RW':>8s} | "
          f"{'ET ns/push':>10s} {'RW ns/push':>10s} {'ET/RW':>8s}")
    print("-" * 140)
    per_pop_ratios = []
    per_push_ratios = []
    for circ in CIRCUITS:
        et = data.get((circ, "etroute"))
        rw = data.get((circ, "rwroute"))
        if not et or not rw:
            continue
        et_astar = median(et["astar_times"])
        rw_astar = median(rw["astar_times"])
        et_pops = median(et["pops"])
        rw_pops = median(rw["pops"])
        et_pushes = median(et["pushes"])
        rw_pushes = median(rw["pushes"])
        et_ns_pop = et_astar / et_pops * 1e9 if et_pops > 0 else 0
        rw_ns_pop = rw_astar / rw_pops * 1e9 if rw_pops > 0 else 0
        et_ns_push = et_astar / et_pushes * 1e9 if et_pushes > 0 else 0
        rw_ns_push = rw_astar / rw_pushes * 1e9 if rw_pushes > 0 else 0
        pop_r = et_ns_pop / rw_ns_pop if rw_ns_pop > 0 else 0
        push_r = et_ns_push / rw_ns_push if rw_ns_push > 0 else 0
        per_pop_ratios.append(pop_r)
        per_push_ratios.append(push_r)
        print(f"  {circ:<28s} {et_ns_pop:>10.0f} {rw_ns_pop:>10.0f} {fmt_ratio(pop_r):>8s} | "
              f"{et_ns_push:>10.0f} {rw_ns_push:>10.0f} {fmt_ratio(push_r):>8s}")
    print("-" * 140)
    print(f"  {'几何平均':<28s} {'':>10s} {'':>10s} {fmt_ratio(gmean(per_pop_ratios)):>8s} | "
          f"{'':>10s} {'':>10s} {fmt_ratio(gmean(per_push_ratios)):>8s}")
    print()
    print("  说明: ns/pop = astar_time / total_pops × 10^9")
    print("    ETRoute pops 含 stale entries（lazy deletion），因此 ns/pop 可能偏低")
    print("    更公平的单节点速度指标是路由器自身报告的 sec_per_expand (不在此表)")
    print()

    # ===== 收敛性 =====
    print("-" * 80)
    print(f"  {'电路':<28s} {'ET converged':>12s} {'RW converged':>12s}")
    print("-" * 80)
    for circ in CIRCUITS:
        et = data.get((circ, "etroute"))
        rw = data.get((circ, "rwroute"))
        if not et or not rw:
            continue
        et_conv = all(c == 1 for c in et["converged"])
        rw_conv = all(c == 1 for c in rw["converged"])
        print(f"  {circ:<28s} {'✓' if et_conv else '✗':>12s} {'✓' if rw_conv else '✗':>12s}")
    print()

    # ===== 综合评价 =====
    print("=" * 140)
    print("  综合评价:")
    print(f"    核心布线时间加速比 (几何平均): {fmt_ratio(gmean(time_speedups))}")
    print(f"    A* 搜索时间加速比 (几何平均):  {fmt_ratio(gmean(astar_speedups))}")
    print(f"    搜索量 pops 比值 (几何平均):   {fmt_ratio(gmean(pop_ratios))}")
    print(f"    搜索量 pushes 比值 (几何平均): {fmt_ratio(gmean(push_ratios))}")
    print(f"    总线长差异 (算术平均):         {fmt_pct(avg_wl_diff)}")
    print(f"    每 pop 耗时比 (几何平均):      {fmt_ratio(gmean(per_pop_ratios))} (< 1.0 = ETRoute 更快)")
    print()
    print("  注意:")
    print("    - ETRoute pops 包含 stale entries (lazy deletion)，RWRoute 无此类开销")
    print("    - ETRoute pushes 包含重复节点推入，RWRoute 每节点最多推入一次")
    print("    - 因此 pops/pushes 的绝对数值不完全等价，但都是精确的队列操作计数")
    print("    - 更公平的搜索效率对比应看 total_expansions（路由器各自报告的有效展开数）")
    print("    - critical_path_wl: ETRoute 因 .phys stubs 问题，wa.py 返回 0")
    print("=" * 140)


if __name__ == "__main__":
    main()
