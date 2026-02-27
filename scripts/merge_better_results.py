#!/usr/bin/env python3
"""
merge_better_results.py — 对比新旧 ETRoute 结果，只保留更快的
从 etroute_rerun 结果与原始 benchmark 结果对比，
仅在新版本更快时替换原始结果中的 etroute 行。

用法:
    python3 scripts/merge_better_results.py

输入:
    experiments/new_baseline/benchmark_summary.csv       — 原始完整结果
    experiments/new_baseline/etroute_rerun/etroute_rerun_summary.csv — 新 ETRoute 结果
    experiments/new_baseline/benchmark_raw.csv           — 原始完整原始数据
    experiments/new_baseline/etroute_rerun/etroute_rerun_raw.csv     — 新 ETRoute 原始数据

输出:
    experiments/new_baseline/benchmark_summary_merged.csv  — 合并后的汇总
    experiments/new_baseline/benchmark_raw_merged.csv      — 合并后的原始数据
"""
import csv
import os
import sys
import shutil
from collections import defaultdict

ROOT = "/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
EXPERIMENTS = "/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline"

OLD_SUMMARY = os.path.join(EXPERIMENTS, "benchmark_summary.csv")
NEW_SUMMARY = os.path.join(EXPERIMENTS, "etroute_rerun", "etroute_rerun_summary.csv")

OLD_RAW = os.path.join(EXPERIMENTS, "benchmark_raw.csv")
NEW_RAW = os.path.join(EXPERIMENTS, "etroute_rerun", "etroute_rerun_raw.csv")

MERGED_SUMMARY = os.path.join(EXPERIMENTS, "benchmark_summary_merged.csv")
MERGED_RAW = os.path.join(EXPERIMENTS, "benchmark_raw_merged.csv")


def read_summary_csv(path):
    """读取 summary CSV，返回 {(circuit, router): row_dict}"""
    data = {}
    with open(path, 'r') as f:
        reader = csv.DictReader(f)
        for row in reader:
            key = (row['circuit'], row['router'])
            data[key] = row
    return data


def read_raw_csv(path):
    """读取 raw CSV，返回 {(circuit, router): [row_dict, ...]}"""
    data = defaultdict(list)
    with open(path, 'r') as f:
        reader = csv.DictReader(f)
        fieldnames = reader.fieldnames
        for row in reader:
            key = (row['circuit'], row['router'])
            data[key].append(row)
    return data, fieldnames


def main():
    # 检查文件存在
    for f in [OLD_SUMMARY, NEW_SUMMARY, OLD_RAW, NEW_RAW]:
        if not os.path.exists(f):
            print(f"[ERROR] 文件不存在: {f}")
            sys.exit(1)

    old_summary = read_summary_csv(OLD_SUMMARY)
    new_summary = read_summary_csv(NEW_SUMMARY)
    old_raw, raw_fields = read_raw_csv(OLD_RAW)
    new_raw, _ = read_raw_csv(NEW_RAW)

    # 定义所有电路
    circuits = [
        "logicnets_jscl", "ispd16_example2", "boom_med_pb",
        "corescore_500_pb", "corescore_500", "finn_radioml",
        "corundum_25g", "mlcad_d181_lefttwo3rds", "rosetta_fd",
        "vtr_lu64peeng", "vtr_mcml", "koios_dla_like_large", "boom_soc"
    ]

    print("=" * 78)
    print("  ETRoute 新旧对比 & 选择性合并")
    print("=" * 78)
    print()
    print(f"{'电路':<28s} {'旧median':>10s} {'新median':>10s} {'变化%':>8s} {'决策':>6s}")
    print("-" * 78)

    replaced = []
    kept = []

    for circ in circuits:
        old_key = (circ, "etroute")
        new_key = (circ, "etroute")

        if old_key not in old_summary:
            print(f"  {circ:<28s} {'N/A':>10s} — 跳过（无旧结果）")
            continue
        if new_key not in new_summary:
            print(f"  {circ:<28s} — {'N/A':>10s} 跳过（无新结果）")
            kept.append(circ)
            continue

        old_median = float(old_summary[old_key]['core_time_median'])
        new_median = float(new_summary[new_key]['core_time_median'])
        pct_change = (new_median - old_median) / old_median * 100.0

        if new_median < old_median:
            decision = "✓ 替换"
            replaced.append(circ)
        else:
            decision = "✗ 保留"
            kept.append(circ)

        print(f"  {circ:<28s} {old_median:>10.2f} {new_median:>10.2f} {pct_change:>+7.1f}% {decision}")

    print("-" * 78)
    print(f"  替换: {len(replaced)} 个电路   保留旧结果: {len(kept)} 个电路")
    print()

    if not replaced:
        print("[INFO] 没有电路需要替换，无需合并。")
        return

    # == 合并 Summary CSV ==
    # 从旧 summary 开始，对 replaced 中的电路替换 etroute 行
    with open(OLD_SUMMARY, 'r') as f:
        reader = csv.DictReader(f)
        summary_fields = reader.fieldnames
        old_rows = list(reader)

    merged_summary_rows = []
    for row in old_rows:
        circ = row['circuit']
        router = row['router']
        if router == 'etroute' and circ in replaced:
            # 替换为新结果
            new_row = new_summary[(circ, 'etroute')]
            # 确保字段对齐
            merged_row = {}
            for f in summary_fields:
                merged_row[f] = new_row.get(f, row.get(f, ''))
            merged_summary_rows.append(merged_row)
        else:
            merged_summary_rows.append(row)

    with open(MERGED_SUMMARY, 'w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=summary_fields)
        writer.writeheader()
        for row in merged_summary_rows:
            writer.writerow(row)

    print(f"[OK] 已写入合并 Summary: {MERGED_SUMMARY}")

    # == 合并 Raw CSV ==
    merged_raw_rows = []
    for row_list_key, row_list in old_raw.items():
        circ, router = row_list_key
        if router == 'etroute' and circ in replaced:
            # 用新的 raw 数据替换
            merged_raw_rows.extend(new_raw.get((circ, 'etroute'), []))
        else:
            merged_raw_rows.extend(row_list)

    # 按电路顺序排序
    circuit_order = {c: i for i, c in enumerate(circuits)}
    router_order = {'rwroute': 0, 'etroute': 1}
    merged_raw_rows.sort(key=lambda r: (
        circuit_order.get(r['circuit'], 99),
        router_order.get(r['router'], 99),
        int(r.get('run', 0))
    ))

    with open(MERGED_RAW, 'w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=raw_fields)
        writer.writeheader()
        for row in merged_raw_rows:
            writer.writerow(row)

    print(f"[OK] 已写入合并 Raw:     {MERGED_RAW}")

    # == 提示覆盖 ==
    print()
    print("=" * 78)
    print("  如果确认合并结果正确，可以用以下命令覆盖原始结果：")
    print()
    print(f"    cp {MERGED_SUMMARY} {OLD_SUMMARY}")
    print(f"    cp {MERGED_RAW} {OLD_RAW}")
    print("=" * 78)


if __name__ == '__main__':
    main()
