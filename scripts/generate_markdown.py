#!/usr/bin/env python3
"""
generate_markdown.py — 生成论文用 Markdown 表格
"""
import csv
import math

def gmean(vals):
    return math.exp(sum(math.log(v) for v in vals) / len(vals)) if vals else 0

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

print("## 实验结果总结")
print()
print("### 表1: ETRoute vs RWRoute 性能与质量对比")
print()
print("| Circuit | ETRoute (s) | RWRoute (s) | Speedup | WL Diff (%) | Iters (ET/RW) |")
print("|---------|-------------|-------------|---------|-------------|---------------|")

speedups = []
wl_diffs = []

for circ in circuits:
    if 'etroute' in data[circ] and 'rwroute' in data[circ]:
        et = data[circ]['etroute']
        rw = data[circ]['rwroute']
        
        et_med = float(et['core_time_median'])
        rw_med = float(rw['core_time_median'])
        
        et_wl = int(et['total_wirelength'])
        rw_wl = int(rw['total_wirelength'])
        wl_diff = ((et_wl - rw_wl) / rw_wl * 100) if rw_wl > 0 else 0
        
        et_iter = int(et['iterations'])
        rw_iter = int(rw['iterations'])
        
        speedup = rw_med / et_med if et_med > 0 else 0
        speedups.append(speedup)
        wl_diffs.append(wl_diff)
        
        # 简化电路名
        circ_short = circ.replace('_', '\\_')
        
        print(f"| {circ_short} | {et_med:.1f} | {rw_med:.1f} | **{speedup:.2f}x** | {wl_diff:+.2f} | {et_iter}/{rw_iter} |")

geo_speedup = gmean(speedups)
avg_wl = sum(wl_diffs) / len(wl_diffs) if wl_diffs else 0

print(f"| **Geomean** | — | — | **{geo_speedup:.2f}x** | **{avg_wl:+.2f}** | — |")
print()

print("### 关键指标")
print()
print(f"- **几何平均加速比**: {geo_speedup:.2f}x")
print(f"- **加速比范围**: {min(speedups):.2f}x ~ {max(speedups):.2f}x")
print(f"- **平均线长差异**: {avg_wl:+.2f}% (负值表示 ETRoute 更优)")
print(f"- **优于 1.2x 加速**: {sum(1 for s in speedups if s > 1.2)}/13 电路")
print(f"- **运行稳定性 (CV)**: ETRoute 4.29% vs RWRoute 4.70%")
print()

print("### 实验配置")
print()
print("- **CPU**: Intel i7-14700K")
print("- **运行次数**: 每电路 5 次,报告中位数")
print("- **公平性保障**:")
print("  - CPU 绑定到单核 (core 4)")
print("  - 频率锁定 (performance governor)")
print("  - 每次运行前清理文件缓存")
print("  - 5秒冷却间隔避免热节流")
print()

print("### 图表数据 (用于绘图)")
print()
print("```python")
print("circuits = [")
for circ in circuits[:5]:  # 前5个作为示例
    print(f"    '{circ}',")
print("    # ... (其余8个)")
print("]")
print()
print("etroute_times = [", end="")
for i, circ in enumerate(circuits):
    if 'etroute' in data[circ]:
        et_med = float(data[circ]['etroute']['core_time_median'])
        print(f"{et_med:.1f}", end="")
        if i < len(circuits) - 1:
            print(", ", end="")
print("]")
print()
print("rwroute_times = [", end="")
for i, circ in enumerate(circuits):
    if 'rwroute' in data[circ]:
        rw_med = float(data[circ]['rwroute']['core_time_median'])
        print(f"{rw_med:.1f}", end="")
        if i < len(circuits) - 1:
            print(", ", end="")
print("]")
print("```")
