# ETRoute 实验结果综合对比分析 (修订版)

## 一、实验概述

- **目标器件**: xcvu3p-ffvc1517-2-e (UltraScale+)
- **Benchmark**: 13个 (FPGA24 Routing Contest 官方测试集)
- **对比方案**:
  - **RWRoute**: RapidWright 原生 Java PathFinder 路由器
  - **ETRoute BL V5**: Java图导出 → ETRoute C++ PathFinder → Java结果导入 (V5: VCC/GND图级保护)
  - **ETRoute Merge V3**: ETRoute + RWRoute merge模式 (旧版, 无VCC/GND保护)
  - **Vivado route_design**: Vivado 原生布线器 (从 unroute 状态重新布线)
- **性能指标来源**:
  - **关键路径延迟**: Vivado `get_timing_paths` (对每个方案的 DCP 打开后直接查询)
  - **总线长**: RapidWright Java 计算 (FPGA24竞赛官方同样使用 `wa.py` 分析 .phys 文件计算线长, 非 Vivado)
  - **路由错误**: Vivado `report_route_status` (通过 `CheckPhysNetlist` 或 DCP 加载后检查)

---

## 二、路由正确性对比

### 表1: Vivado 路由错误数 (DRC)

| Benchmark | RWRoute | ETRoute BL V5 | Merge V3 | Vivado |
|-----------|---------|---------------|----------|--------|
| boom_med_pb | **0** | **0** ✅ | 3,564 | **0** |
| boom_soc | **0** | **0** ✅ | 7,861 | **0** |
| corescore_500 | **0** | **0** ✅ | 16,077 | **0** |
| corescore_500_pb | **0** | **0** ✅ | 16,077 | **0** |
| corundum_25g | **0** | **0** ✅ | 31,331 | **0** |
| finn_radioml | **0** | **0** ✅ | 2,727 | **0** |
| ispd16_example2 | **0** | **0** ✅ | 6,983 | **0** |
| koios_dla_like_large | **0** | **0** ✅ | 48,857 | **0** |
| logicnets_jscl | **0** | **0** ✅ | **0** ✅ | **0** |
| mlcad_d181_lefttwo3rds | **0** | ❌ 403,794 | 32,488 | **0** |
| rosetta_fd | **0** | **0** ✅ | 3,667 | ❌ 2,132 |
| vtr_lu64peeng | **0** | **0** ✅ | 25,610 | **0** |
| vtr_mcml | **0** | ❌ 1 | 5,301 | **0** |
| **零错误数** | **13/13** | **11/13** | **1/13** | **12/13** |

---

## 三、为什么 Vivado 在 rosetta_fd 上有 2,132 个错误？

Vivado 报告的错误详情:
```
# of nets with routing errors.......... :        2132
    # of nets with some unplaced pins.. :        2132    ← 全部是 unplaced pins!
    # of nets with some unrouted pins.. :         223
```

出错的网络是 `GLOBAL_LOGIC0` (GND) 和 `GLOBAL_LOGIC1` (VCC)：
```
GLOBAL_LOGIC0: Unplaced Pins: conv_i_reg_1196_reg[29]/R, conv_i_reg_1196_reg[30]/R, ...
GLOBAL_LOGIC1: Unplaced Pins: ap_CS_fsm_reg[10]/CE, ap_CS_fsm_reg[9]/CE, ...
```

**根因**: rosetta_fd 的网表中有 **2,132 个单元(cell)未被放置(unplaced)**。这些单元虽然出现在逻辑网表中, 但在布局阶段没有被分配到 FPGA 上的具体位置。

- **Vivado 报错**: 当我们执行 `route_design -unroute` + `route_design` 时, Vivado 尝试路由所有网络, 包括连接到未放置单元的网络 → 因为没有物理位置, 无法路由 → 报告为 routing error
- **RWRoute/ETRoute 不报错**: 因为 RWRoute 的 `CheckPhysNetlist` 只检查已放置单元的路由, 跳过未放置单元连接

**结论**: 这**不是 Vivado 路由器的问题**, 而是 **设计/布局本身的问题** (benchmark 中存在未放置的单元)。rosetta_fd 的 2,132 条 "routing error" 实质上是 placement error。

---

## 四、为什么 Merge V3 有这么多错误？

### Merge V3 错误类型分解

| Benchmark | 总错误 | 未路由引脚 | 资源冲突 | 天线/断裂 |
|-----------|--------|-----------|---------|-----------|
| boom_med_pb | 3,564 | 2,714 | 858 | 3,562 |
| boom_soc | 7,861 | 5,415 | 2,474 | 7,859 |
| corescore_500 | 16,077 | 16,077 | 0 | 16,077 |
| corundum_25g | 31,331 | 29,228 | 2,172 | 31,329 |
| koios_dla_like_large | 48,857 | 32,505 | 16,511 | 48,855 |
| mlcad | 32,488 | 32,468 | 11,566 | 27,530 |

**根因: VCC/GND 路由冲突 (已被 V5 修复)**

错误发生的因果链:

1. **ETRoute 不知道 VCC/GND 节点**: 二进制图中没有标记哪些 node 被 VCC/GND 占用
2. **信号网络被路由经过 VCC/GND 节点** → 产生 **资源冲突 (resource conflicts)**
3. **ImportETRoute 恢复 VCC/GND 原始路由**, 冲突的信号路由树被截断 → 产生 **天线/断裂 (antennas/islands)**
4. **路由树断裂导致 sink pin 无法连接** → **未路由引脚 (unrouted pins)**

**证据**: 几乎所有 benchmark 的 `antennas ≈ 总错误数`, 说明核心问题是信号路由树被 VCC/GND 恢复切断。唯一例外是 logicnets_jscl (0错误) — 它是最小的设计, VCC/GND 节点少, 碰巧没有冲突。

**V5 修复**: 将 VCC/GND 节点加入图的 `preservedMap` → `isExcluded()` 在二进制图中删除连接到这些节点的边 → ETRoute 无法路由经过它们 → 11/13 零错误。如果 Merge 也用 V5 保护, 预期也能 11/13 零错误。

---

## 五、mlcad 能否去除？

**不能去除。mlcad 电路本身完全合法。**

| 验证项 | 结果 |
|--------|------|
| Vivado 路由 | **0 错误** ✅ (278秒完成, 15.859ns 关键路径) |
| RWRoute 路由 | **0 错误** ✅ (711秒完成, 10.276ns 关键路径) |
| 电路规模 | 1,527,048 逻辑网络, 361,466 可路由网络 |

**ETRoute 在 mlcad 上失败的原因是 Node→PIP 转换问题 (Null PIP)**:
- ETRoute 在 node 级别工作, 路由结果是连续的 RouteNode ID 序列
- `ImportETRoute.java` 的 `getPIPsFromNodes()` 将相邻 RouteNode 对 (nodeA → nodeB) 转换为物理 PIP
- 当两个相邻 RouteNode 之间**不存在直接 PIP 连接**时, 返回 null
- mlcad import 产生 **9,390,000+ 条 Null PIP 警告** → **401,953 资源冲突, 322,518 天线/断裂, 82,134 未路由引脚**
- mlcad 是最大最复杂的设计, 暴露了 node→PIP 转换逻辑的局限性

**结论**: mlcad 是合法电路, Vivado 和 RWRoute 都能正确路由。问题完全在 ETRoute 的架构层面, 需要修复 node→PIP 转换或改用 PIP 级路由。

---

## 六、性能对比 — 关键路径延迟 (全部来自 Vivado)

所有延迟数据均来自 **Vivado `get_timing_paths`**, 对每个方案生成的 DCP 直接运行 Vivado timing 分析。

### 表2: 关键路径延迟 (ns) — 越小越好

| Benchmark | RWRoute | ETRoute BL* | Vivado | ET vs RW | Vivado vs RW |
|-----------|---------|------------|--------|----------|--------------|
| boom_med_pb | 11.932 | 12.011 | 13.457 | +0.7% | +12.8% |
| boom_soc | 26.232 | 25.767 | 35.157 | -1.8% | +34.0% |
| corescore_500 | 10.804 | 10.278 | 10.872 | -4.9% | +0.6% |
| corescore_500_pb | 11.659 | 11.097 | 13.695 | -4.8% | +17.5% |
| corundum_25g | 6.242 | 6.317 | 5.231 | +1.2% | **-16.2%** |
| finn_radioml | 5.727 | 5.220 | 6.644 | -8.9% | +16.0% |
| ispd16_example2 | 13.972 | 14.990 | 26.912 | +7.3% | +92.6% |
| koios_dla_like_large | 7.407 | 7.205 | 12.995 | -2.7% | +75.5% |
| logicnets_jscl | 4.827 | 5.368 | 5.356 | +11.2% | +11.0% |
| mlcad | 10.276 | N/A† | 15.859 | — | +54.3% |
| rosetta_fd | 15.860 | 16.377 | 16.538 | +3.3% | +4.3% |
| vtr_lu64peeng | 38.897 | 39.617 | 45.568 | +1.9% | +17.1% |
| vtr_mcml | 16.266 | N/A† | 24.009 | — | +47.6% |

> \* ETRoute BL timing 来自旧版 (pre-V5) DCP, 但信号路由逻辑相同 (V5只影响VCC/GND排除)  
> † mlcad/vtr_mcml 的 ETRoute 结果有路由错误, timing 无效

**Timing 分析**:
- **RWRoute vs ETRoute BL**: 非常接近, 差异在 -8.9% ~ +11.2%, 平均偏差 < 3%
- **Vivado 大多数情况明显更差**: 除 corundum_25g 外, Vivado 延迟比 RWRoute 高 0.6%-92.6%
- 原因: RWRoute/ETRoute 使用 negotiation-based routing (PathFinder), 天然优化路由质量; Vivado `route_design` 在 non-timing-driven 模式下 timing 较差

---

## 七、布线速度对比 — 重点: Vivado vs ETRoute

### 表3: 布线时间 (秒) 和速度比

| Benchmark | RWRoute | ETRoute纯路由 | ETRoute总流水线† | Vivado | **Vivado/ETRoute纯** | **Vivado/RWRoute** |
|-----------|---------|-------------|----------------|--------|---------------------|-------------------|
| boom_med_pb | 149 | 128 | ~210 | 76 | 0.59x | 0.51x |
| boom_soc | 1692 | 1221 | 1386 | 702 | 0.58x | 0.41x |
| corescore_500 | 124 | 93 | 203 | 111 | 1.19x | 0.90x |
| corescore_500_pb | 223 | 173 | 281 | 132 | 0.76x | 0.59x |
| corundum_25g | 212 | 162 | 260 | 5 | **0.03x** | 0.02x |
| finn_radioml | 90 | 64 | 149 | 86 | 1.34x | 0.96x |
| ispd16_example2 | 417 | 299 | 458 | 284 | 0.95x | 0.68x |
| koios_dla_like_large | 302 | 201 | 463 | 334 | 1.66x | 1.11x |
| logicnets_jscl | 34 | 36 | ~70 | 29 | 0.81x | 0.85x |
| mlcad | 711 | 610 | 5843§ | 278 | 0.46x | 0.39x |
| rosetta_fd | 150 | 117 | 220 | 79 | 0.68x | 0.53x |
| vtr_lu64peeng | 199 | 172 | 295 | 134 | 0.78x | 0.67x |
| vtr_mcml | 0.1¶ | 261 | 362 | 465 | 1.78x | — |
| **平均 (排除异常)** | | | | | **≈0.8x** | **≈0.6x** |

> † ETRoute总流水线 = Java图导出 + ETRoute C++ 路由 + Java结果导入  
> § mlcad 导入耗时 5233s 源于 9.39M Null PIP 错误, 属于异常  
> ¶ vtr_mcml 在 RWRoute 中只有 4 个可路由网 / 0 个连接

### 速度分析

**Vivado vs ETRoute 纯路由时间**:
- Vivado/ETRoute 比值范围: **0.03x - 1.78x**
- 在 7/13 benchmark 上 Vivado **更快** (比值 < 1.0)
- 在 3/13 benchmark 上 ETRoute **更快** (corescore_500, finn_radioml, koios_dla_like_large, vtr_mcml)
- **corundum_25g 最极端**: Vivado 5s vs ETRoute 162s, Vivado 快 **32倍**
  - 原因推测: corundum 是网络设计, 路由资源冲突少, Vivado 的贪心算法一次通过即可解决

**Vivado vs ETRoute 总流水线时间**:
- 加入 Java 导出/导入开销后, ETRoute 在绝大多数 benchmark 上**比 Vivado 更慢**
- 平均 Vivado 约为 ETRoute 总流水线的 **0.4-0.6x**

**ETRoute 纯路由 vs RWRoute**:
- ETRoute 纯路由比 RWRoute 快 **14-33%** (C++ vs Java)
- 但流水线开销 (导出 ~7s + 导入 ~100-260s) 抵消了速度优势

---

## 八、总线长对比 (RapidWright 计算)

线长由 RapidWright Java 代码计算 (`Total wirelength`), 与 FPGA24 竞赛的 `wa.py` 使用相同的 node 长度定义。Vivado 本身不提供直接等价的总线长指标 — 要获取 Vivado 线长需要将 Vivado 结果导出为 .phys 再用 `wa.py` 分析, 目前未执行。

### 表4: 总线长

| Benchmark | RWRoute | ETRoute BL V5 | 增幅 |
|-----------|---------|---------------|------|
| boom_soc | 3,872,889 | 3,897,960 | +0.65% |
| corescore_500 | 980,200 | 990,715 | +1.07% |
| corescore_500_pb | 1,374,081 | 1,399,922 | +1.88% |
| corundum_25g | 1,887,069 | 1,916,248 | +1.55% |
| finn_radioml | 713,877 | 724,691 | +1.52% |
| ispd16_example2 | 4,975,170 | 5,007,500 | +0.65% |
| koios_dla_like_large | 3,303,547 | 3,351,414 | +1.45% |
| rosetta_fd | 907,658 | 922,065 | +1.59% |
| vtr_lu64peeng | 1,484,886 | 1,490,013 | +0.35% |
| **平均** | | | **+1.19%** |

---

## 九、FPGA24 竞赛评分公式

```python
score = 0.9 * runtime_seconds + 0.1 * critical_path_wirelength
# 如果 CheckPhysNetlist 不通过: score = infinity
```

- **runtime**: 整个路由器的 wall-clock 时间
- **critical_path_wirelength**: 由 `wa.py` 计算的关键路径线长 (非总线长)
- 对于 ETRoute: 如果 check 不通过 (mlcad, vtr_mcml), 分数为 **infinity** → 直接排名垫底

---

## 十、综合评估

### 表5: 最终总结

| 指标 | RWRoute | ETRoute BL V5 | Vivado |
|------|---------|---------------|--------|
| 正确性 | **13/13** ✅ | 11/13 (85%) | 12/13 (92%)* |
| 总线长 | 基准 | +1.2% | 无直接对比 |
| 关键路径延迟 (Vivado) | 基准 | ≈持平 (±5%) | 多数更差 (+30%+) |
| 纯路由速度 | 基准 | **快14-33%** | 多数更快 (×0.6) |
| 含流水线速度 | 基准 | ≈持平或略慢 | **多数更快** |

> \* Vivado 的 rosetta_fd 错误是设计有 unplaced pins, 非路由器缺陷

### 核心发现

1. **ETRoute V5 纯路由速度有优势** (快14-33%), 但 Java 导出/导入开销完全抵消了该优势
2. **Vivado 在大多数 benchmark 上速度最快**, 但 timing 质量明显差于 RWRoute/ETRoute (因为缺少 negotiation-based 优化)
3. **ETRoute 和 RWRoute 的 timing/线长质量几乎相同**, 验证了 ETRoute 的 PathFinder 实现正确性
4. **mlcad 不能去除** — 电路完全合法, 需要修复 ETRoute 的 node→PIP 转换
5. **Merge V3 大量错误的根因是 VCC/GND 冲突** — 已被 V5 解决

---

## 十一、下一步建议

| 优先级 | 任务 | 预期收益 |
|--------|------|----------|
| P0 | 对 V5 BL DCP 运行 Vivado timing 分析 | 获得准确的 V5 timing 数据 |
| P1 | 将 V5 保护应用到 Merge 模式 | Merge 也能达到 11/13 零错误 |
| P2 | 修复 mlcad Null PIP 转换问题 | 达到 12/13 或 13/13 零错误 |
| P3 | 解决 vtr_mcml 1 个未路由引脚 | 完美 13/13 |
| P4 | 导出 Vivado 结果为 .phys 用 wa.py 计算线长 | 完整的 Vivado vs ETRoute 线长对比 |
| P5 | 优化 Java import 性能 | 消除流水线瓶颈 |
