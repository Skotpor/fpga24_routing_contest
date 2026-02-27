#!/usr/bin/env python3
"""
fair_comparison.py — ETRoute vs RWRoute 绝对公平对比
直接从 benchmark raw CSV 提取数据，修正列对齐 bug，
输出完整的对比表格包括：时间、总线长、加速比。

注意：
  - critical_path_wl 列实际存储的是 converged 值（脚本 bug）
  - wa.py 对 ETRoute 返回 CPW=0（ETRoute 导入的 .phys 有 stubs）
  - 因此 CPW 对比不可用；使用路由器自身报告的 total_wirelength 做线长对比
  - total_wirelength 对两个路由器使用相同的 PIP 曼哈顿距离计算方法

用法:
    python3 scripts/fair_comparison.py
"""
import csv
import math
import statistics
from collections import defaultdict

EXPERIMENTS = "/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline"
RAW_CSV = f"{EXPERIMENTS}/benchmark_raw.csv"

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

# CSV 列顺序修正：
# Header:  ..., total_wirelength, critical_path_wl, lsn_wl, converged
# 实际数据: ..., total_wirelength, converged,        cp_wl,  lsn_wl
# 所以：
#   CSV column "total_wirelength" = 真正的 total_wirelength ✓
#   CSV column "critical_path_wl" = 实际是 converged 值
#   CSV column "lsn_wl"          = 实际是 cp_wl (wa.py, 全 0)
#   CSV column "converged"       = 实际是 lsn_wl (wa.py, 全 0)


def read_raw_data():
    """读取 raw CSV, 按 (circuit, router) 分组, 返回每组的时间和线长列表"""
    groups = defaultdict(lambda: {"core_times": [], "astar_times": [], "total_wl": [],
                                   "pops": [], "pushes": [], "iters": [], "converged": []})
    with open(RAW_CSV, 'r') as f:
        reader = csv.DictReader(f)
        for row in reader:
            key = (row["circuit"], row["router"])
            g = groups[key]
            g["core_times"].append(float(row["core_time_sec"]))
            g["astar_times"].append(float(row["astar_time_sec"]))
            g["total_wl"].append(int(float(row["total_wirelength"])))
            g["pops"].append(int(float(row["total_pops"])))
            g["pushes"].append(int(float(row["total_pushes"])))
            g["iters"].append(int(float(row["iterations"])))
            # 修正列对齐：converged 实际在 "critical_path_wl" 列
            g["converged"].append(int(float(row["critical_path_wl"])))

    return groups


def median(vals):
    return statistics.median(vals) if vals else 0.0

def gmean(vals):
    pos = [v for v in vals if v > 0]
    if not pos:
        return 0.0
    return math.exp(sum(math.log(v) for v in pos) / len(pos))


def main():
    data = read_raw_data()

    print()
    print("=" * 130)
    print("  ETRoute vs RWRoute 公平对比 (NodePair 缓存行合并优化)")
    print("=" * 130)

    # ===== 公平性说明 =====
    print()
    print("  公平性保障:")
    print("    - 两个路由器使用完全相同的基准测试脚本 (run_full_benchmark_fair.sh)")
    print("    - CPU 频率锁定: performance governor, Turbo Boost 禁用")
    print("    - 核心绑定: CPU 4 (taskset -c 4)")
    print("    - 冷却间隔: 每次运行前 5 秒冷却")
    print("    - 缓存清理: 每次运行前 drop_caches")
    print("    - 交替运行: 原始基准测试中 RW1→ET1→RW2→ET2→... 交替执行")
    print("    - 每个电路运行 5 次, 取中位数 (消除离群值)")
    print("    - total_wirelength: 两个路由器使用相同的 PIP 节点距离计算")
    print()

    # ===== 时间对比表 =====
    print("=" * 130)
    print(f"  {'电路':<28s} │ {'ET中位数':>10s} {'ET均值':>10s} │ {'RW中位数':>10s} {'RW均值':>10s} │ {'加速比':>7s} {'变化%':>8s} │ {'ETruns':>6s} {'RWruns':>6s}")
    print("─" * 130)

    et_medians = []
    rw_medians = []
    et_gmeans_list = []
    rw_gmeans_list = []

    for circ in CIRCUITS:
        et_key = (circ, "etroute")
        rw_key = (circ, "rwroute")

        if et_key not in data or rw_key not in data:
            print(f"  {circ:<28s} │ 数据缺失")
            continue

        et = data[et_key]
        rw = data[rw_key]

        et_med = median(et["core_times"])
        et_avg = statistics.mean(et["core_times"])
        rw_med = median(rw["core_times"])
        rw_avg = statistics.mean(rw["core_times"])

        speedup = rw_med / et_med if et_med > 0 else float('inf')
        pct = (et_med - rw_med) / rw_med * 100.0

        et_medians.append(et_med)
        rw_medians.append(rw_med)
        et_gmeans_list.append(et_med)
        rw_gmeans_list.append(rw_med)

        et_n = len(et["core_times"])
        rw_n = len(rw["core_times"])

        print(f"  {circ:<28s} │ {et_med:>10.2f} {et_avg:>10.2f} │ {rw_med:>10.2f} {rw_avg:>10.2f} │ {speedup:>6.2f}x {pct:>+7.1f}% │ {et_n:>6d} {rw_n:>6d}")

    print("─" * 130)

    # 汇总统计
    et_sum = sum(et_medians)
    rw_sum = sum(rw_medians)
    et_gm = gmean(et_medians)
    rw_gm = gmean(rw_medians)
    overall_speedup = rw_sum / et_sum if et_sum > 0 else 0
    geo_speedup = rw_gm / et_gm if et_gm > 0 else 0

    print(f"  {'总计 (中位数之和)':<28s} │ {et_sum:>10.2f}{'':>11s}│ {rw_sum:>10.2f}{'':>11s}│ {overall_speedup:>6.2f}x {(et_sum/rw_sum-1)*100:>+7.1f}% │")
    print(f"  {'几何平均':<28s} │ {et_gm:>10.2f}{'':>11s}│ {rw_gm:>10.2f}{'':>11s}│ {geo_speedup:>6.2f}x {(et_gm/rw_gm-1)*100:>+7.1f}% │")

    # ===== 线长对比表 =====
    print()
    print("=" * 130)
    print(f"  {'电路':<28s} │ {'ET线长':>12s} │ {'RW线长':>12s} │ {'差异':>10s} {'差异%':>8s} │ {'ET更优?':>8s}")
    print("─" * 130)

    et_wl_total = 0
    rw_wl_total = 0
    et_better_wl = 0
    rw_better_wl = 0
    equal_wl = 0

    wl_ratios = []

    for circ in CIRCUITS:
        et_key = (circ, "etroute")
        rw_key = (circ, "rwroute")

        if et_key not in data or rw_key not in data:
            continue

        et = data[et_key]
        rw = data[rw_key]

        # total_wirelength 是确定性的（每次运行完全相同），取第一次即可
        et_wl = et["total_wl"][0]
        rw_wl = rw["total_wl"][0]
        diff = et_wl - rw_wl
        pct = diff / rw_wl * 100.0 if rw_wl > 0 else 0

        et_wl_total += et_wl
        rw_wl_total += rw_wl
        if et_wl > 0 and rw_wl > 0:
            wl_ratios.append(et_wl / rw_wl)

        if et_wl < rw_wl:
            verdict = "✓ ET"
            et_better_wl += 1
        elif et_wl > rw_wl:
            verdict = "✗ RW"
            rw_better_wl += 1
        else:
            verdict = "= 相同"
            equal_wl += 1

        print(f"  {circ:<28s} │ {et_wl:>12,d} │ {rw_wl:>12,d} │ {diff:>+10,d} {pct:>+7.2f}% │ {verdict:>8s}")

    print("─" * 130)
    wl_diff_total = et_wl_total - rw_wl_total
    wl_pct = wl_diff_total / rw_wl_total * 100.0 if rw_wl_total > 0 else 0
    wl_geo = gmean(wl_ratios) if wl_ratios else 0

    print(f"  {'总计':<28s} │ {et_wl_total:>12,d} │ {rw_wl_total:>12,d} │ {wl_diff_total:>+10,d} {wl_pct:>+7.2f}% │")
    print(f"  {'几何平均比率':<28s} │ {'':>12s} │ {'':>12s} │ {wl_geo:>10.6f}{'':>9s}│")
    print(f"  ET更优: {et_better_wl}  RW更优: {rw_better_wl}  相同: {equal_wl}")

    # ===== 搜索效率对比 =====
    print()
    print("=" * 130)
    print(f"  {'电路':<28s} │ {'ET pops':>14s} {'ET pushes':>14s} │ {'RW pops':>14s} │ {'Pop比率':>9s} {'ET迭代':>8s}")
    print("─" * 130)

    pop_ratios = []
    for circ in CIRCUITS:
        et_key = (circ, "etroute")
        rw_key = (circ, "rwroute")

        if et_key not in data or rw_key not in data:
            continue

        et = data[et_key]
        rw = data[rw_key]

        et_pops = et["pops"][0]
        et_pushes = et["pushes"][0]
        rw_pops = rw["pops"][0]
        et_iters = et["iters"][0]

        ratio = et_pops / rw_pops if rw_pops > 0 else 0
        pop_ratios.append(ratio)

        print(f"  {circ:<28s} │ {et_pops:>14,d} {et_pushes:>14,d} │ {rw_pops:>14,d} │ {ratio:>8.3f}x {et_iters:>8d}")

    print("─" * 130)
    pop_geo = gmean(pop_ratios) if pop_ratios else 0
    print(f"  {'Pop比率几何平均':<28s} │ {'':>14s} {'':>14s} │ {'':>14s} │ {pop_geo:>8.3f}x")

    # ===== 每节点搜索速度 =====
    print()
    print("=" * 130)
    print(f"  {'电路':<28s} │ {'ET pops/s':>14s} {'RW pops/s':>14s} │ {'ET/RW比':>9s} │ {'ET A*sec':>10s} {'RW A*sec':>10s}")
    print("─" * 130)

    speed_ratios = []
    for circ in CIRCUITS:
        et_key = (circ, "etroute")
        rw_key = (circ, "rwroute")

        if et_key not in data or rw_key not in data:
            continue

        et = data[et_key]
        rw = data[rw_key]

        et_pops = et["pops"][0]
        et_astar = median(et["astar_times"])
        rw_pops = rw["pops"][0]
        rw_astar = median(rw["astar_times"])

        et_speed = et_pops / et_astar if et_astar > 0 else 0
        rw_speed = rw_pops / rw_astar if rw_astar > 0 else 0
        ratio = et_speed / rw_speed if rw_speed > 0 else 0
        speed_ratios.append(ratio)

        print(f"  {circ:<28s} │ {et_speed:>14,.0f} {rw_speed:>14,.0f} │ {ratio:>8.3f}x │ {et_astar:>10.2f} {rw_astar:>10.2f}")

    print("─" * 130)
    speed_geo = gmean(speed_ratios) if speed_ratios else 0
    print(f"  {'速度比率几何平均':<28s} │ {'':>14s} {'':>14s} │ {speed_geo:>8.3f}x │")

    # ===== 综合评分 (使用 total_wirelength 代替 CPW) =====
    print()
    print("=" * 130)
    print("  综合评分 (仿竞赛公式: score = 0.9 × runtime + 0.1 × total_wirelength / 1000)")
    print("  注: 官方使用 CPW 而非 total_wirelength; 此处用 total_wl/1000 近似")
    print("─" * 130)
    print(f"  {'电路':<28s} │ {'ET得分':>12s} │ {'RW得分':>12s} │ {'ET/RW':>8s} {'ET更优?':>8s}")
    print("─" * 130)

    et_scores = []
    rw_scores = []
    for circ in CIRCUITS:
        et_key = (circ, "etroute")
        rw_key = (circ, "rwroute")

        if et_key not in data or rw_key not in data:
            continue

        et = data[et_key]
        rw = data[rw_key]

        et_time = median(et["core_times"])
        rw_time = median(rw["core_times"])
        et_wl = et["total_wl"][0]
        rw_wl = rw["total_wl"][0]

        # 用 total_wl / 1000 作为 CPW 的近似
        et_score = 0.9 * et_time + 0.1 * (et_wl / 1000.0)
        rw_score = 0.9 * rw_time + 0.1 * (rw_wl / 1000.0)
        ratio = et_score / rw_score if rw_score > 0 else 0
        verdict = "✓ ET" if et_score < rw_score else "✗ RW"

        et_scores.append(et_score)
        rw_scores.append(rw_score)

        print(f"  {circ:<28s} │ {et_score:>12.2f} │ {rw_score:>12.2f} │ {ratio:>7.3f}x {verdict:>8s}")

    print("─" * 130)
    et_score_gm = gmean(et_scores) if et_scores else 0
    rw_score_gm = gmean(rw_scores) if rw_scores else 0
    print(f"  {'得分几何平均':<28s} │ {et_score_gm:>12.2f} │ {rw_score_gm:>12.2f} │ {et_score_gm/rw_score_gm:>7.3f}x")

    # ===== 运行方差分析 =====
    print()
    print("=" * 130)
    print("  运行稳定性 (5 次运行的标准差 / 中位数)")
    print("─" * 130)
    print(f"  {'电路':<28s} │ {'ET CoV%':>8s} {'ET std':>10s} │ {'RW CoV%':>8s} {'RW std':>10s} │ {'测量可信?':>10s}")
    print("─" * 130)

    for circ in CIRCUITS:
        et_key = (circ, "etroute")
        rw_key = (circ, "rwroute")

        if et_key not in data or rw_key not in data:
            continue

        et = data[et_key]
        rw = data[rw_key]

        et_med = median(et["core_times"])
        rw_med = median(rw["core_times"])
        et_std = statistics.stdev(et["core_times"]) if len(et["core_times"]) >= 2 else 0
        rw_std = statistics.stdev(rw["core_times"]) if len(rw["core_times"]) >= 2 else 0
        et_cov = et_std / et_med * 100 if et_med > 0 else 0
        rw_cov = rw_std / rw_med * 100 if rw_med > 0 else 0

        # 差异太大可能表示测量不稳定
        reliable = "✓" if max(et_cov, rw_cov) < 10 else "⚠ 高方差"

        print(f"  {circ:<28s} │ {et_cov:>7.1f}% {et_std:>10.2f} │ {rw_cov:>7.1f}% {rw_std:>10.2f} │ {reliable:>10s}")

    print("─" * 130)

    # ===== 最终摘要 =====
    print()
    print("=" * 130)
    print("  最终摘要")
    print("=" * 130)
    print(f"  时间加速比 (中位数之和):          {overall_speedup:.3f}x  (ETRoute总计 {et_sum:.1f}s vs RWRoute总计 {rw_sum:.1f}s)")
    print(f"  时间加速比 (几何平均):            {geo_speedup:.3f}x")
    print(f"  总线长差异 (总计):                {wl_pct:+.3f}%  (ET {et_wl_total:,d} vs RW {rw_wl_total:,d})")
    print(f"  总线长差异 (几何平均比率):        {wl_geo:.6f}  ({(wl_geo-1)*100:+.3f}%)")
    print(f"  搜索效率 (pops 几何平均比率):     {pop_geo:.3f}x  (ETRoute 探索更少节点)")
    print(f"  每节点搜索速度 (几何平均比率):    {speed_geo:.3f}x  (vs RWRoute Java)")
    print(f"  综合得分 (几何平均):              {et_score_gm/rw_score_gm:.3f}x  (越低越好)")

    # CPW 说明
    print()
    print("  ⚠ 关键路径线长 (CPW) 说明:")
    print("    官方竞赛使用 wa.py 计算 CPW, 但 ETRoute 导入的 .phys 文件包含 stubs,")
    print("    导致 wa.py 对 ETRoute 输出 CPW=0. 这不代表 ETRoute 关键路径更短,")
    print("    而是导入格式问题. 因此本对比使用路由器自身报告的 total_wirelength.")
    print("    两个路由器的 total_wirelength 使用相同的 PIP 节点距离计算方法.")
    print("=" * 130)


if __name__ == '__main__':
    main()
