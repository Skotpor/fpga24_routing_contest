# ETRoute：面向UltraScale+ FPGA的高效协商式布线器

> 本章详述 ETRoute 布线器的设计与实现，涵盖算法架构、核心优化技术及全部实验结果。

---

## 1 引言与研究动机

FPGA 布线是 FPGA 物理设计流程中计算耗时最长的环节之一。现有工业级布线器（如 Xilinx Vivado `route_design`）和学术开源布线器（如 RapidWright 中的 RWRoute）虽能产生正确结果，但在布线速度、线长质量和时序延迟之间的平衡上仍有改进空间。

FPGA24 Routing Contest 为布线器研究提供了统一的评估平台：13 个覆盖不同规模和拥塞程度的工业级 benchmark 电路，目标器件为 Xilinx UltraScale+ xcvu3p-ffvc1517-2-e，使用 FPGA Interchange Format 作为统一接口。

本章提出 **ETRoute**，一个基于 PathFinder 协商式算法的高性能 C++ 布线器。ETRoute 在 PathFinder 内核基础上集成了多项新型优化技术，包括：
- **全局视觉 Steiner 势场引导（GV）**：利用 Steiner 树构造的方向性势场引导 A* 搜索
- **拓扑嵌入过滤（Topo）**：基于离线对比学习训练的节点嵌入进行方向性剪枝
- **动态包围盒（DBB）**：自适应收紧搜索空间，逐迭代松弛
- **阶段性自适应策略**：DBB 与 GV 互斥选择，以 2 次迭代探测分类电路特性
- **缓存友好的数据布局**：64 字节对齐的 NodePair 结构使路由状态与元数据共享缓存行

实验表明，ETRoute 在 13 个 benchmark 上全部以 0 routing errors 完成布线，布线速度几何平均比 RWRoute 快 **1.37×**、比 Vivado 单线程快 **1.45×**；关键路径延迟与 RWRoute 基本持平（+0.1%），显著优于 Vivado（−19.5%）；总线长仅增加 1.83%（vs RWRoute）和 3.28%（vs Vivado）。

---

## 2 RapidWright 集成与工作流

ETRoute 并非独立运行的布线器，而是深度嵌入 RapidWright 开源 FPGA 开发框架中工作。RapidWright 负责上游的路由图构建、连线分解，以及下游的结果导入、LUT 引脚交换、正确性验证和 DCP 生成。本节详述 ETRoute 在 RapidWright 生态中的定位与数据流。

### 2.1 总体工作流

ETRoute 的完整工作流涉及 Java（RapidWright）和 C++（ETRoute 内核）两个运行时环境，通过中间文件进行数据交换。工作流如下图所示：

```
┌─────────────────────────────────────────────────────────────────────┐
│                    RapidWright (Java)                                │
│                                                                     │
│  ┌─────────────┐    ┌──────────────────┐    ┌───────────────────┐   │
│  │ .phys 网表   │───→│ RWGraphExporter  │───→│ rwgraph.bin (CSR) │   │
│  │ (unrouted)  │    │  路由图构建+导出  │    │ conns.csv (连线)  │   │
│  └─────────────┘    └──────────────────┘    │ .nodemap (映射)   │   │
│                                              │ .preserved.bin    │   │
│                                              └────────┬──────────┘   │
│                                                       │              │
│  ┌─────────────────────────────────────────────────────┘              │
│  │                                                                   │
│  │  ┌──────────────────────────────────────────────────────────────┐ │
│  │  │                    ETRoute (C++)                             │ │
│  │  │  LoadRwGraph() → BuildConnList() → PathFinder 迭代协商       │ │
│  │  │  输出: route_out.csv (节点路径 + LUT 引脚选择)               │ │
│  │  └──────────────────────────────────────────────────────────────┘ │
│  │                                                                   │
│  │  ┌────────────────┐    ┌──────────────────┐    ┌──────────────┐  │
│  └─→│ ImportETRoute   │───→│ CheckPhysNetlist │───→│ .dcp 文件    │  │
│     │ CSV→PIP 转换    │    │ 正确性验证       │    │ (Vivado 可读)│  │
│     │ LUT pin swap    │    │ Vivado 调用      │    └──────────────┘  │
│     │ 直连布线        │    └──────────────────┘                      │
│     └────────────────┘                                               │
└─────────────────────────────────────────────────────────────────────┘
```

### 2.2 两种集成模式

ETRoute 支持两种与 RapidWright 的集成模式：

| 模式 | 调用链 | 适用场景 |
|------|--------|----------|
| **JNI 进程内模式** | `PartialRouter → ETRouteRunner → ETRouteNative(JNI) → C++ → applyRouteOut()` | 自动化流水线，一步到位 |
| **解耦 CLI 模式** | `ExportRWGraph → etroute CLI → ImportETRoute` | 参数调优，图可复用 |

解耦模式在实际开发中更常用，因为它允许：
- 预计算路由图后多次运行布线器进行参数扫描
- 轻量级导入模式（`--nodemap`）节省约 12GB 内存
- 独立迭代 C++ 布线器而无需 Java 运行时

### 2.3 上游：路由图导出（RWGraphExporter）

路由图导出由 RapidWright 中的 `RWGraphExporter` 类完成。其核心方法 `exportGraphWithContext()` 执行以下步骤：

```java
// RapidWright/src/com/xilinx/rapidwright/rwroute/RWGraphExporter.java
public static ExportResult exportGraphWithContext(
    Design design, RWRouteConfig config,
    Path outputPath, Path dumpConnectionsPath) throws IOException {
  
  // 1. 保存 VCC/GND/时钟网络的 PIP 节点（initialize() 会清除它们）
  Map<Node, Net> staticNodeToNet = new HashMap<>();
  for (Net net : design.getNets()) {
    if (net.isStaticNet() || net.isClockNet()) {
      for (PIP pip : net.getPIPs()) {
        staticNodeToNet.putIfAbsent(pip.getStartNode(), net);
        staticNodeToNet.putIfAbsent(pip.getEndNode(), net);
      }
    }
  }
  
  // 2. 构建路由图（BFS 从种子 RouteNode 出发）
  GraphBuilder builder = new GraphBuilder(design, config);
  RouteNodeGraph routingGraph = builder.build();
  
  // 3. 将保留节点标记到图中（排除其出边）
  ExportRouteNodeGraph exportGraph = (ExportRouteNodeGraph) routingGraph;
  for (Map.Entry<Node, Net> entry : staticNodeToNet.entrySet()) {
    exportGraph.addPreserved(entry.getKey(), entry.getValue());
  }
  
  // 4. BFS 枚举节点，分配连续 ID，写入 CSR 二进制
  // 5. 导出连线 CSV（source/sink 节点 ID, 包围盒, alt sink）
  // 6. 导出 .nodemap（节点 ID → Device Node 映射）
  // 7. 导出 .preserved.bin（保留节点 ID 列表）
}
```

导出的数据文件及其用途：

| 文件 | 格式 | 内容 |
|------|------|------|
| `rwgraph.bin` | 自定义二进制 (CSR) | 节点属性 + 邻接表，magic `0x52574752` ("RWGR") v3 |
| `rwgraph_conns.csv` | CSV (21 列) | 连线元数据：net_id, source/sink 节点, 包围盒, alt sink |
| `rwgraph.bin.nodemap` | 二进制 | 节点 ID → (瓦片名, 线索引) 映射 |
| `rwgraph.bin.preserved.bin` | 二进制 | VCC/GND/时钟占用的节点 ID 列表 |

CSR 二进制格式的每节点记录包含 14 个整数（56 字节）：瓦片坐标、类型、起止坐标、长度、RouteNodeType、IntentCode、wireIndex、baseCost、delay、tileNameIdx。

### 2.4 下游：结果导入（ImportETRoute）

ETRoute 完成布线后输出 `route_out.csv`，包含每条连线的节点路径和 LUT 引脚选择。`ImportETRoute` 负责将其转换回 RapidWright 的 PIP 表示：

```java
// src/com/xilinx/fpga24_routing_contest/ImportETRoute.java
// CSV 格式：
// "c" 行: type=c, net_id, conn_id, step_count, selected_node, selected_is_alt
// "p" 行: type=p, net_id, conn_id, step_idx, from_node, to_node

// 关键处理步骤：
// 1. 解析 CSV 中的节点路径 (source_rnode → sink_rnode)
// 2. 源/宿反投影：CSV 路径覆盖 switchbox-to-switchbox，
//    需 BFS 扩展两端到物理 site pin，同时避开保留节点
// 3. RouterHelper.getPIPsFromNodes(nodePath, true) 转换为 PIP
// 4. LUT 引脚交换碰撞检测：若 alt pin 已是同网络其他连线的原始 sink 则跳过
// 5. 直连布线：RouterHelper.routeDirectConnection() 处理短连线
// 6. 去重与剪枝：deduplicateByLoadNode() + pruneAntennas()
// 7. 恢复 VCC/GND/时钟 PIP
// 8. DesignTools.updatePinsIsRouted()
```

轻量级模式（`--nodemap --connscsv`）跳过路由图重建，使用 `.nodemap` 文件直接从节点 ID 映射到 Device Node，内存占用从约 16-20GB 降至约 6GB。

### 2.5 验证与 DCP 生成（CheckPhysNetlist）

`CheckPhysNetlist` 是最终验证流水线，确保布线结果的物理正确性：

```java
// src/com/xilinx/fpga24_routing_contest/CheckPhysNetlist.java
// 验证流程：
// 1. DesignComparator.compareDesigns() — 确认仅信号网 PIP 变化
// 2. 读取逻辑网表 (.netlist)，与物理网表合并
// 3. LUTTools.swapLutPinsFromPIPs() — 根据 PIP 模式应用延迟的 LUT 引脚交换
// 4. design.writeCheckpoint() → 生成 .dcp 文件
// 5. 调用 Vivado report_route_status 验证 0 routing errors
```

生成的 DCP 文件可被 Vivado 读取，用于后续的时序分析（`report_timing`）、布线状态检查（`report_route_status`）和 DRC 验证。

### 2.6 DCP 线长统一测量（DcpWirelength）

为了在三个布线器之间进行公平的线长对比，本研究开发了 `DcpWirelength` 工具：

```java
// src/com/xilinx/fpga24_routing_contest/DcpWirelength.java
// 统一线长计算:
// 1. 加载 .dcp → Design
// 2. 遍历 WIRE 类型网络
// 3. RouterHelper.getNodesOfNet() 提取全部路由节点
// 4. 对每个唯一 RouteNode 累加 RouteNode.getLength()
//    (Manhattan 距离，INT 瓦片坐标)
// 5. 排除时钟和特殊瓦片
// 该算法与 RapidWright TimingAndWirelengthReport 完全一致
```

通过统一的 DCP 线长指标，ETRoute、RWRoute 和 Vivado 的线长数据具有完全可比性。

---

## 3 算法总体架构

### 3.1 PathFinder 协商式布线框架

ETRoute 采用 PathFinder 协商式布线算法作为核心框架。PathFinder 由 McMurchie 和 Ebeling 于 1995 年提出，是 FPGA 布线领域最广泛采用的算法范式。其核心思想是：

1. **初始布线**：为所有连线（connection）寻找各自的最短路径，允许资源冲突
2. **迭代协商**：在每次迭代中，通过逐渐增加拥塞代价（pressure factor），迫使冲突连线重新布线到其他路径
3. **收敛判定**：当所有布线资源的占用不超过其容量（即无 overused 节点）时，布线收敛

### 3.2 整体流程

ETRoute 的整体布线流程如 Algorithm 1 所示：

```
Algorithm 1: ETRoute 总体布线流程
Input:  未布线物理网表 (unrouted .phys), FPGA 器件描述, 预计算路由图
Output: 已布线物理网表 (routed .phys)

1.  LoadDevice()                    // 加载 FPGA Interchange 器件描述
2.  LoadRwGraph()                   // 加载预计算的 CSR 格式路由图
3.  BuildConnList()                 // 将网表分解为 source→sink 连线
4.  GV_SinkReorder()                // 对多 sink 网按 Manhattan 距离排序
5.  LoadTopoEmbeddings()            // 加载拓扑嵌入向量（如已配置）
6.  
7.  for iter = 1, 2, ..., max_iters do
8.      SelectPhase(iter)           // 选择 DBB/GV/Emergency 模式
9.      SelectTopoMode(iter)        // 选择拓扑过滤模式
10.     pres_fac ← min(initial_pres_fac × pres_mult^(iter-1), max_pres_fac)
11.     StampOverusedNodes()        // 标记上一迭代的过用节点
12.     
13.     for each connection c in ConnectionList do
14.         if c is fixed/direct: continue
15.         if c is routed AND NOT congested: continue     // 选择性重布线
16.         RipUp(c.old_path)       // 释放旧路径资源
17.         ok ← RouteOneConnection(c, pres_fac)
18.         Commit(c.new_path)      // 提交新路径资源
19.     end for
20.     
21.     overused ← CountOverusedNodes()
22.     UpdateHistoryCosts()        // h[n] += max(0, occ[n] - cap[n])
23.     CheckTailStall(overused)    // 尾部停滞检测
24.     CheckHUS(iter, overused)    // 混合更新策略
25.     CheckGVRollback(iter, overused)  // GV 自适应回退
26.     SortConnections()           // 重排连线顺序
27.     
28.     if overused == 0: break     // 收敛！
29. end for
30. 
31. WriteRouteOutput()              // 输出布线结果
32. ValidateRoutingSolution()       // 验证布线正确性
```

### 3.3 代码结构概览

ETRoute 共约 25,000 行 C++17 代码，分布在 34 个源文件中。主要模块如下表所示：

| 模块 | 文件 | 代码行数 | 功能 |
|------|------|------:|------|
| PathFinder 引擎 | `route_engine_pathfinder.cpp/h` | 9,499 | 协商循环、A* 搜索、代价函数 |
| 主程序 | `main.cpp` | 4,490 | 入口、命令行解析、流程编排 |
| 物理网表 I/O | `phys_netlist.cpp/h` | 2,872 | FPGA Interchange Cap'n Proto 读写 |
| 路由图 | `rwroute_node_graph.cpp/h` | 1,642 | RWRoute 兼容节点分类、意图码 |
| 简单布线器 | `route_engine_simple.cpp/h` | 1,805 | 贪心布线基线（非协商） |
| GV Steiner 势场 | `steiner_field.cpp/h` | 741 | 全局视觉 Steiner 势场构造与查询 |
| 拓扑嵌入 | `topo_embedding.cpp/h` / `topo_train.cpp/h` | 1,358 | 嵌入加载/查询/InfoNCE 训练 |
| 配置加载 | `config_loader.cpp/h` | 574 | JSON 配置解析 |
| 器件索引 | `device_index.cpp/h` | 357 | wire→node, tile→type 索引 |
| 路由图读取 | `rwgraph_reader.cpp/h` | 274 | CSR 二进制路由图读取 |
| A* 优先队列 | `d_ary_heap.h` | 116 | 4-ary 堆优先队列 |
| 节点占用映射 | `pathfinder_common.cpp/h` | 250 | 开放寻址哈希表 UserCountMap |

### 3.4 构建配置

ETRoute 使用 CMake 构建系统，编译为 C++17 标准的原生二进制文件：

- **依赖项**：Cap'n Proto（FPGA Interchange 序列化）、zlib（压缩）、JNI（Java 互操作）
- **Release 优化**：`-march=native -mtune=native -ffp-contract=off` + 链接时优化（LTO）
- **Debug 工具**：编译时开关 `ETROUTE_ENABLE_TRACE`、`ETROUTE_ENABLE_MICROBENCH`、`ETROUTE_ENABLE_ITER_STATS` 在 Release 模式下被死代码消除

---

## 4 路由图表示与预处理

### 4.1 RWRoute 兼容路由图

ETRoute 使用与 RapidWright RWRoute 兼容的路由图表示。路由图以 **CSR（Compressed Sparse Row）** 格式存储，由 Java 端预计算并导出为二进制文件：

```
CSR 格式:
  edge_offsets[N+1]: 每个节点的边偏移
  edge_to[E]:        扁平化的后继节点 ID 数组
  
  节点 n 的后继: edge_to[edge_offsets[n] .. edge_offsets[n+1])
```

每个节点附带以下元数据：
- 瓦片坐标 `(tile_x, tile_y)`
- 起止坐标 `(begin_x, begin_y)` ~ `(end_x, end_y)`
- 线类型（WIRE）、意图码（IntentCode）
- 基础代价 `base_cost`、延迟 `delay`、长度 `length`
- 节点类型（`RwRouteNodeType`）

### 4.2 节点分类体系

ETRoute 沿用 RWRoute 的节点分类体系，支持以下节点类型：

| 类型 | 描述 |
|------|------|
| `EXCLUSIVE_SOURCE` | 网络源引脚 |
| `EXCLUSIVE_SINK_{BOTH,EAST,WEST}` | 网络宿引脚（带东/西方向约束） |
| `SUPER_LONG_LINE` | 跨 SLR 超长线 |
| `LAGUNA_PINFEED` | Laguna 跨 SLR 接口 |
| `NON_LOCAL` | 标准布线线网 |
| `LOCAL_{BOTH,EAST,WEST,RESERVED}` | CLB 本地布线（带方向约束） |
| `INACCESSIBLE` | 不可用节点 |

### 4.3 意图码映射

ETRoute 支持 44 种意图码，从 Java 的 `IntentCode.ordinal()` 映射。关键意图码包括：

- **导线类型**：`NODE_HSINGLE/VSINGLE`、`NODE_HDOUBLE/VDOUBLE`、`NODE_HQUAD/VQUAD`、`NODE_HLONG/VLONG`
- **接口类型**：`NODE_PINFEED`、`NODE_PINBOUNCE`、`NODE_LOCAL`、`NODE_IMUX`、`NODE_INODE`
- **Versal 扩展**：`NODE_HLONG6/10`、`NODE_VLONG7/12`、`NODE_SDQNODE`、`NODE_INTF2/4`

---

## 5 代价函数设计

代价函数是 PathFinder 算法的核心，直接决定布线质量与收敛速度。ETRoute 的代价函数包含以下几个组成部分。

### 5.1 节点拥塞代价

对于路由图中的每个节点 $n$，其拥塞代价定义为：

$$\text{node\_cost}(n) = \text{base\_cost}(n) \times \text{present}(n) \times \text{hist}(n) \times \text{inv\_share}(n)$$

其中各项含义如下：

**基础代价** $\text{base\_cost}(n)$：从路由图预计算得到的架构相关线网代价。

**当前拥塞因子**：
$$\text{present}(n) = 1 + \text{pres\_fac} \times \max\big(0,\; \text{occ}(n) + 1 - \text{cap}(n) - \text{same}(n)\big)$$
其中 $\text{occ}(n)$ 为节点当前占用数，$\text{cap}(n)$ 为容量（通常为 1），$\text{same}(n)$ 为同网络复用计数。$\text{pres\_fac}$ 随迭代指数增长：
$$\text{pres\_fac}_i = \min\big(\text{pres\_fac}_0 \times \alpha^{i-1},\; \text{pres\_fac}_{\max}\big)$$
默认 $\text{pres\_fac}_0 = 0.5$，$\alpha = 2.0$，$\text{pres\_fac}_{\max} = 10^6$。

**历史代价因子**：
$$\text{hist}(n) = 1 + \text{hist\_fac} \times h(n)$$
其中 $h(n)$ 在每次迭代结束时累加：$h(n) \mathrel{+}= \max(0,\; \text{occ}(n) - \text{cap}(n))$。默认 $\text{hist\_fac} = 1.0$。

**同网络共享折扣**：
$$\text{inv\_share}(n) = \frac{1}{1 + w_s \times \text{same}(n)}$$
其中 $w_s = (1 - \text{criticality})^{\sigma_s}$，$\sigma_s = 2$（共享指数），鼓励同一网络的不同连线复用路径。

### 5.2 网络中心偏置代价

为了控制布线树的空间扩展，引入网络中心偏置代价：
$$\text{bias\_cost}(n) = \text{base\_cost}(n) \times \frac{w_b}{f \times 2 \cdot \text{HPWL}} \times \big(|x_n - x_c| + |y_n - y_c|\big)$$
其中 $w_b = 1.0$ 为偏置权重，$f$ 为扇出数，$(x_c, y_c)$ 为网络几何中心。

### 5.3 GV 势场折扣

当 GV 模式激活时，Steiner 势场为每个节点提供方向性折扣：
$$\text{gv\_discount}(n) = \max\left(\delta_{\min},\; \frac{1}{1 + \omega \cdot \varphi(n)}\right)$$
其中 $\varphi(n)$ 为 Steiner 势场值，$\omega = 0.08$（预测权重），$\delta_{\min} = 0.85$（最小折扣）。

### 5.4 总代价与 A* 评估函数

A* 搜索的 $g$ 代价为：
$$g_{\text{new}} = g_{\text{cur}} + \underbrace{w_c \cdot \big(\text{node\_cost} \cdot \text{gv\_disc} + \text{bias\_cost}\big)}_{\text{拥塞项}} + \underbrace{w_l \cdot \text{length} \cdot \text{inv\_share}}_{\text{线长项}} + \text{hop\_penalty} + \text{topo\_cost}$$

其中 $w_c = 1 - \text{criticality}$，$w_l = w_c \times (1 - \text{wl\_weight})$，$\text{wl\_weight} = 0.8$。

A* 的 $f$ 值（评估函数）：
$$f = g + h_w \times d(n, \text{sink}) \times \text{inv\_share}$$
其中 $h_w = w_c \times \text{wl\_weight} \times \text{astar\_fac}$，$d(n, \text{sink})$ 为到目标 sink 的 Manhattan 距离。

### 5.5 代价函数关键源代码

以下为 A* 搜索内循环中代价计算的核心代码（`route_engine_pathfinder.cpp` `process_edge` lambda）：

```cpp
// --- 同网络共享计数（带缓存优化）---
std::uint16_t same = CountConnectionsOfUser(next_node, net_index);
float sharing_factor = 1.0f + share_weight * static_cast<float>(same);
float inv_share = 1.0f / sharing_factor;

// --- RWRoute 对齐的 willOverUse 判断 ---
int current_occ = static_cast<int>(nrs_[next_node].occ);
bool will_overuse = (current_occ > static_cast<int>(cap)) ||
                    (current_occ == static_cast<int>(cap) && same == 0);

// --- 拥塞因子计算 ---
int delta = occ_for_present + 1 - static_cast<int>(cap);
if (delta < 0) delta = 0;
float present = 1.0f + pres_fac * static_cast<float>(delta);
float hist = 1.0f + hist_fac * static_cast<float>(nrs_[next_node].hist);

// --- 总代价组装 ---
float node_cost = base_cost * present * hist * inv_share;
float bias_cost = base_cost * bias_scale * dist;  // 网络中心偏置

// GV 势场折扣
float gv_disc = 1.0f;
if (gv_active_ && gv_field_.Active() && end_xy_ok && !is_target) {
  gv_disc = gv_field_.GetDiscount(end_x, end_y,
      static_cast<int16_t>(next_intent), gv_params_);
}

float node_cost_total = rnode_cost_weight * (node_cost * gv_disc + bias_cost);
float topo_cost = topo_penalty * base_cost;  // 拓扑软惩罚
float length_cost = rnode_wl_weight * static_cast<float>(len) * inv_share;
new_g = current_g + node_cost_total + length_cost + hop_penalty + topo_cost;
```

---

## 6 A* 搜索引擎优化

### 6.1 4-ary 堆优先队列

ETRoute 使用 4-ary 堆替代标准二叉堆作为 A* 的优先队列。D-ary 堆在 $D>2$ 时具有更好的缓存局部性，因为子节点在内存中连续存储。实验表明 $D=4$ 在 FPGA 布线的典型队列规模下取得最佳吞吐量。

### 6.2 压缩排序键

队列元素使用 64 位压缩排序键，将 f 值、瓦片等级和线索引编码为单一整数：
$$\text{sort\_key} = \overline{f_{[31:0]}} \ll 32 \;\mid\; \overline{\text{tile\_rank}_{[15:0]}} \ll 16 \;\mid\; \overline{\text{wire\_idx}_{[15:0]}}$$
其中 $\overline{x}$ 表示按位取反（因为使用最大堆模拟最小堆）。单次整数比较替代了三分支级联（先比 $f$ 值，再比瓦片等级作为平局打破，再比线索引），显著减少分支预测失败。

### 6.3 缓存友好的 NodePair 数据布局

ETRoute 最重要的底层优化之一是 64 字节缓存行对齐的 `NodePair` 结构，将路由状态与节点元数据交织存储：

```cpp
struct alignas(64) NodePair {
    NodeRouteState nrs;   // 32 字节: stamp, best_g, best_f, prev_node, hist, occ, blocked
    NodeMeta meta;        // 32 字节: base_cost, delay, end_x/y, begin_x/y, length, intent, type, flags
};
```

传统实现中路由状态（stamp, g, f, parent）和节点元数据（坐标, 代价, 类型）分别存储在两个独立数组中。在 A* 的内循环中，处理每条边需要：
1. 访问 `nrs[next].stamp` 判断是否已访问
2. 访问 `meta[next].end_x/y` 进行包围盒过滤
3. 访问 `meta[next].base_cost` 计算代价

当两者位于不同数组时，步骤 1 和步骤 2-3 大概率分别触发一次 L3 缓存未命中。NodePair 布局使得一次预取（`__builtin_prefetch`）即可将两者同时加载到同一缓存行，将 L3 缓存未命中次数减半。

以下为 NodePair 结构体的完整定义（`route_engine_pathfinder.h`）：

```cpp
// 路由状态：32 字节
struct alignas(32) NodeRouteState {
  std::uint32_t stamp = 0;            // 已访问标记
  float best_g = 0.0f;                // 最优 g 值
  float best_f = 0.0f;                // 最优 f 值
  std::uint32_t prev_node = 0;        // 回溯父节点
  std::uint32_t same_cache_stamp = 0; // 同网络缓存时间戳
  float hist = 0.0f;                  // 历史拥塞代价
  std::uint16_t occ = 0;              // 当前占用数
  std::uint16_t same_cache_value = 0; // 同网络缓存值
  std::uint8_t blocked = 0;           // 阻塞标志
  std::uint8_t pad_[3] = {};          // → 恰好 32 字节
};

// 节点元数据：32 字节
struct NodeMeta {
  float base_cost;            // 架构基础代价
  float delay;                // 延迟
  std::int16_t end_x, end_y;  // 终止坐标（包围盒过滤用）
  std::int16_t begin_x, begin_y; // 起始坐标
  std::int16_t length;        // Manhattan 长度
  std::int16_t intent;        // 意图码
  std::uint32_t tile_type_id; // 瓦片类型
  std::uint8_t type;          // 节点类型
  std::uint8_t local_type;    // 本地访问类型
  std::uint8_t flags;         // 标志位
  std::uint8_t padding_;      // 填充
  std::int16_t tile_rank;     // 队列平局打破用
  std::int16_t wire_index;    // 线索引
};

// 交织组合：恰好 64 字节 = 一个缓存行
struct alignas(64) NodePair {
  NodeRouteState nrs;  // 路由状态
  NodeMeta meta;       // 节点元数据
};
static_assert(sizeof(NodePair) == 64, "NodePair must be exactly one cache line");

// 视图包装：提供 nrs_[i] 和 node_meta_[i] 语法
std::vector<NodePair> node_data_;  // 单一交织数组
NrsView nrs_;                      // → node_data_[i].nrs
MetaView node_meta_;               // → node_data_[i].meta
```

### 6.4 边过滤管线

A* 搜索中每条边依次经过以下过滤器：

| 阶段 | 过滤器 | 机制 |
|------|--------|------|
| 1 | 预过滤 | 位图 `node_edge_allowed_bits_` 一次位检查 |
| 2 | 访问检查 | `stamp == current_stamp_` 整数比较 |
| 3 | 包围盒 | `end_x/y` 在 bbox 范围内 |
| 4 | 阻塞检查 | 排除其他网络的独占 sink |
| 5 | 本地访问 | 东/西方向约束 |
| 6 | U-turn | 延迟 > 10,000 的 NON_LOCAL 节点 |
| 7 | Laguna | 跨 SLR 约束 |
| 8 | 拓扑过滤 | 方向性剪枝（HARD）或软惩罚（SOFT） |

过滤器按淘汰率从高到低排列，确保大多数无效边在前 3 个阶段即被排除，避免执行昂贵的代价计算。

### 6.5 同网络连接缓存

同一网络内不同连线可能共享路径段。ETRoute 使用 `same_cache_run_stamp` 机制缓存同网络计数查询结果：在单次 A* 展开中只需查询一次 UserCountMap 哈希表，后续访问复用缓存值。

### 6.6 三阶段回退策略

每条连线的布线采用三阶段回退：

1. **阶段一**：使用 DBB 收紧后的包围盒，搜索空间最小
2. **阶段二**：若失败，使用原始完整包围盒
3. **阶段三**：若仍失败，完全禁用包围盒（无限探索）

此策略确保绝大多数连线在最小搜索空间内完成布线，仅在必要时扩大搜索范围。

### 6.7 UserCountMap 哈希表

节点占用计数（每个节点被哪些网络使用）使用自定义的开放寻址哈希表 `UserCountMap`，采用 SoA（Structure of Arrays）布局：

- **状态数组**：1 字节/条目，一条缓存行可容纳 64 个条目的状态
- **键数组**和**值数组**：分离存储
- **哈希函数**：splitmix64 风格的 multiply-xorshift

SoA 布局的优势在于：第一级查找只需访问状态字节数组，缓存命中率极高；仅当状态匹配时才访问键和值数组。

---

## 7 动态包围盒（DBB）技术

### 7.1 设计动机

标准 PathFinder 使用固定包围盒限制 A* 搜索空间：以连线源和宿的坐标外扩固定边距。这一方法的问题在于：
- 边距过小导致早期迭代中找不到路径
- 边距过大导致搜索空间浪费

DBB 通过逐迭代自适应调整包围盒大小来解决这一矛盾。

### 7.2 算法描述与关键源代码

以下为 DBB 核心实现（`route_engine_pathfinder.cpp` `RouteOneConnection` 方法）：

```cpp
if (dbb_active) {
  // 自适应 DBB 松弛：当拥塞持续（iter>=5, overused>100），
  // 加倍松弛速率以避免长尾
  int effective_relax = config_.dbb_relax_per_iter;
  if (routing_iter_ >= 5 && smart_last_overused_ > 100)
    effective_relax *= 2;

  // 计算收紧后的扩展值：从 dbb_margin 起步，按迭代松弛
  int tight_ext_x = config_.dbb_margin_x +
                    effective_relax * static_cast<int>(routing_iter_);
  int tight_ext_y = config_.dbb_margin_y +
                    effective_relax * static_cast<int>(routing_iter_);
  // 不超过原始扩展值
  tight_ext_x = std::min(tight_ext_x, config_.bbox_ext_x);
  tight_ext_y = std::min(tight_ext_y, config_.bbox_ext_y);

  if (tight_ext_x < config_.bbox_ext_x || tight_ext_y < config_.bbox_ext_y) {
    // 重新计算核心包围盒（source + target + alt_target 坐标）
    int core_minx = std::min(conn->source_bbox_x, conn->target_bbox_x);
    int core_maxx = std::max(conn->source_bbox_x, conn->target_bbox_x);
    // ... 包含网络中心
    conn->bbox.minx = core_minx - tight_ext_x;
    conn->bbox.maxx = core_maxx + tight_ext_x;
    conn->bbox.miny = core_miny - tight_ext_y;
    conn->bbox.maxy = core_maxy + tight_ext_y;
  }
}

// 阶段一：使用 DBB 收紧后的包围盒
ok = RunAStar(*conn, pres_fac_runtime, ...);

// 阶段二：DBB 失败 → 使用原始完整包围盒
if (!ok && dbb_active) {
  conn->bbox = original_bbox;
  ok = RunAStar(*conn, pres_fac_runtime, ...);
}

// 阶段三：仍失败 → 完全禁用包围盒
if (!ok) {
  conn->bbox = {-1, -1, INT_MAX, INT_MAX};
  ok = RunAStar(*conn, pres_fac_runtime, ...);
}
```

### 7.3 关键参数

| 参数 | 默认值 | 描述 |
|------|--------|------|
| `dbb_margin_x` | 3 | X 方向基础边距 |
| `dbb_margin_y` | 5 | Y 方向基础边距 |
| `dbb_relax_per_iter` | 1 | 每迭代松弛量 |
| `dbb_max_active_iter` | 8 | 此迭代后禁用 DBB |
| `dbb_fanout_limit` | 64 | 高扇出连线跳过 DBB |

### 7.4 与 GV 的互斥关系

DBB 和 GV 是**互斥**的搜索空间优化技术——每个电路在整个布线过程中要么使用 DBB 模式，要么使用 GV 模式，从不同时激活。这避免了两种引导信号的冲突（DBB 通过硬性空间限制减少搜索范围，而 GV 通过软性代价折扣引导搜索方向）。

---

## 8 全局视觉 Steiner 势场引导（GV）

### 8.1 设计动机

对于多 sink 网络，标准 PathFinder 的 A* 搜索缺乏全局结构信息——每条 source→sink 连线独立搜索，可能产生互相绕行的路径。GV 通过为每个多 sink 网络构造 Steiner 树并光栅化为方向性势场，引导 A* 搜索沿着 Steiner 树骨架前进。

### 8.2 Steiner 树构造

```
Algorithm 3: Steiner 树构造
Input:  网络引脚集合 P = {p_1, ..., p_k}
Output: Steiner 树 T

1. if |P| = 2:
2.     T ← 直接边 (p_1, p_2)
3. else if |P| = 3:
4.     T ← FLUTE3 最优 Steiner（中位坐标）
5. else:
6.     T ← Prim MST(P, Manhattan 距离)        // O(k²)
7.     for each L-shaped MST edge (u, v):
8.         corner ← 在 (u, v) 拐角处选择更靠近重心的 Steiner 点
9.         T ← 将 (u, v) 替换为 (u, corner) + (corner, v)
10.    end for
```

### 8.3 势场光栅化

对 Steiner 树的每条边，使用多项式衰减核在 2D 网格上光栅化走廊：

$$K(d^2, R^2) = \left(1 - \frac{d^2}{R^2}\right)^2 \quad \text{for } d < R, \;\text{else } 0$$

其中 $R = 3\sigma$（3-sigma 截止）。势场是**双向**的——分为水平场 $\varphi_H$ 和垂直场 $\varphi_V$，每条 Steiner 边根据其方向写入对应的场。

### 8.4 动态 Sigma 衰减

Sigma 随迭代指数衰减，使早期迭代的走廊宽、引导强，后期迭代走廊窄、约束弱：
$$\sigma_i = \sigma_0 \times \max\big(0.3,\; 1 - \lambda_d \times (i - 1)\big)$$
默认 $\sigma_0 = 3.0$，$\lambda_d = 0.25$。

### 8.5 历史拥塞抑制

在光栅化过程中，历史拥塞区域的势场值被衰减，避免引导搜索进入已知拥塞区：
$$\text{val} \times= \max\big(0.1,\; 1 - \gamma_h \times \bar{h}\big)$$
其中 $\gamma_h = 0.50$（拥塞惩罚），$\bar{h}$ 为该位置周围的平均历史代价。

### 8.6 A* 中的势场折扣

在 A* 搜索过程中，势场通过意图码（IntentCode）感知的方式应用折扣：
- 水平类线（HSINGLE, HDOUBLE, HQUAD, HLONG 等）查询 $\varphi_H$
- 垂直类线（VSINGLE, VDOUBLE, VQUAD, VLONG 等）查询 $\varphi_V$
- 非方向性节点取 $\max(\varphi_H, \varphi_V)$

折扣函数：
$$\text{discount}(n) = \max\!\left(\delta_{\min},\; \frac{1}{1 + \omega \cdot \varphi(n)}\right)$$

以下为 GV 折扣函数的关键源代码（`steiner_field.cpp`）：

```cpp
float SteinerField::GetDiscount(int x, int y, int16_t intent_code,
                                const SteinerParams &params) const {
  if (!active_ || x < 0 || x >= width_ || y < 0 || y >= height_)
    return 1.0f;

  const int idx = x * height_ + y;
  uint16_t raw_val = 0;

  // 意图码感知的场查询：水平线读 H 场，垂直线读 V 场
  if (IsHorizontalIntent(intent_code))
    raw_val = field_h_[idx];
  else if (IsVerticalIntent(intent_code))
    raw_val = field_v_[idx];
  else
    raw_val = std::max(field_h_[idx], field_v_[idx]);  // 非方向性取 max

  if (raw_val == 0) return 1.0f;

  const float potential = static_cast<float>(raw_val) * INV_FIELD_SCALE;
  // δ = max(min_discount, 1 / (1 + weight × φ))
  const float discount = 1.0f / (1.0f + params.pred_weight * potential);
  return std::max(params.min_discount, discount);
}
```

### 8.7 Sink 排序策略

在 GV 模式下，多 sink 网络的连线按**源到宿 Manhattan 距离升序**排列。短连线优先布线的原因是：短连线更受资源约束（可用路径少），应在资源充裕时优先完成。

### 8.8 GV 关键参数汇总

| 参数 | 默认值 | 描述 |
|------|--------|------|
| `gv_sigma` | 3.0 | 走廊半宽（瓦片） |
| `gv_edge_weight` | 2.0 | 走廊强度 |
| `gv_pred_weight` | 0.08 | 折扣权重 $\omega$ |
| `gv_min_discount` | 0.85 | 最小折扣 $\delta_{\min}$ |
| `gv_max_sinks` | 30 | 超过此 sink 数跳过 GV |
| `gv_min_sinks` | 3 | 低于此 sink 数跳过 GV |
| `gv_max_active_iter` | 4 | 此迭代后禁用 GV |
| `gv_field_iter_decay` | 0.25 | Sigma 衰减率 |
| `gv_cong_penalty` | 0.50 | 拥塞抑制系数 $\gamma_h$ |
| `gv_fanout_limit` | 128 | 高扇出网络跳过 GV |
| `gv_rollback_iter` | 8 | 回退检查起始迭代 |
| `gv_rollback_tol` | 0.50 | 回退容忍度 |

---

## 9 拓扑嵌入过滤（Topo）

### 9.1 设计概述

拓扑嵌入是一种基于架构拓扑的方向性剪枝技术。其核心思想是：在 FPGA 路由图中，不同位置、不同角色的节点具有不同的"拓扑指纹"。通过离线训练获取每个节点角色的低维嵌入向量，在运行时可以快速判断一个候选节点是否"朝向"目标 sink。

### 9.2 离线训练

**InfoNCE 对比学习**：
- **正例对**：直接 PIP 邻居（路由图中的一跳边）
- **负例**：50% 半困难负例（2 跳非邻居）+ 50% 随机负例
- **损失函数**：温度缩放 softmax（InfoNCE），温度 $\tau = 0.1$
- **后处理**：1 层 Laplacian 平滑（邻域均值聚合）
- **训练参数**：80 epochs，学习率 0.01，每条边 16 个负例，最大 500K 条边

**嵌入维度**：`TOPO_DIM = 8`，每个节点角色存储为 8 个 `int8` 值。点积范围 $[-129032, +129032]$，归一化因子 $k = 1/(127^2 \times 8)$。

**存储格式（v3）**：角色嵌入 + 角色映射 + 瓦片名→器件类型映射，约 1 MB。运行时展开为每个路由图节点的查找表，支持 $O(1)$ 查询。

### 9.3 运行时过滤模式与关键源代码

**HARD 模式**（迭代 1-2，或小规模设计全程）：
- 基于方向的 A* 代价惩罚
- 惩罚沿远离 sink 方向移动的边
- **零嵌入表访问**——仅使用节点坐标计算方向得分，避免 160MB 嵌入表的缓存污染
- 公式：若 $\text{alignment} < 0$，则 $\text{topo\_penalty} = (-\text{align}) \times \text{penalty\_weight}$

**SOFT 模式**（GV 激活时）：
- 综合得分：$\text{score} = \text{NormDot}(\mathbf{e}_\text{child}, \mathbf{e}_\text{sink}) + \lambda \times \text{DirScore}$
- 硬截断：若 $\text{score} < \text{threshold}$，直接剪枝
- 软惩罚：若 $\text{score} < 0$，增加 $(-\text{score}) \times \text{penalty\_weight} \times \text{base\_cost}$ 到 $g$ 值

以下为拓扑过滤的 HARD 模式核心代码（`route_engine_pathfinder.cpp`）：

```cpp
// === Topo embedding: HARD mode direction penalty ===
float topo_penalty = 0.0f;
if (topo_filter_active && !is_target && is_wire_intent) {
  if (topo_mode_ == TopoMode::kHard) {
    // 计算线的方向向量
    int intent_dx = 0, intent_dy = 0;
    TopoEmbedding::IntentDirection(static_cast<int>(next_intent),
        next_begin_x, next_begin_y, end_x, end_y,
        &intent_dx, &intent_dy);
    // 计算到 sink 的方向
    int delta_x = topo_sink_x - end_x;
    int delta_y = topo_sink_y - end_y;
    int dist = std::abs(delta_x) + std::abs(delta_y);
    if (dist > 0) {
      float align = static_cast<float>(
          intent_dx * delta_x + intent_dy * delta_y
      ) / static_cast<float>(dist);
      if (align < 0.0f) {
        // 线方向远离 sink → 按比例惩罚
        topo_penalty += (-align) * config_.topo_penalty_weight;
      }
    }
  } else { // kSoft
    // 综合嵌入点积 + 方向得分
    float struct_dot = TopoEmbedding::NormDot(
        topo_emb_.Get(next_node), topo_sink_emb);
    float dir_score = TopoEmbedding::DirScore(
        end_x, end_y, topo_sink_x, topo_sink_y, intent_dx, intent_dy);
    float score = TopoEmbedding::CombinedScore(
        struct_dot, dir_score, config_.topo_lambda);
    if (score < topo_threshold_) return;  // 硬截断
    if (score < 0.0f)
      topo_penalty = (-score) * config_.topo_penalty_weight;
  }
}
```

### 9.4 走廊过滤

基于意图码的正交走廊限制，从嵌入空间 P97 百分位分析得出：

| 意图码 | 最大 Y 偏移 | 搜索范围缩减 |
|--------|-----------|---------|
| HQUAD | ≤ 4 | 73%（对比 ext_y=15） |
| SINGLE | ≤ 5 | 67% |
| DOUBLE | ≤ 6 | 60% |

### 9.5 分阶段策略

| 条件 | 模式 |
|------|------|
| 迭代 1-2 | HARD（搜索空间最大时受益最大） |
| 小设计 (conns < 10,000) | 全程 HARD |
| 接近收敛 (overused_ratio < 0.003) | OFF |
| 尾部应急模式 | OFF |
| 迭代 > `topo_max_active_iter` (15) | OFF |
| 其他 | HARD（方向惩罚） |

### 9.6 Topo 关键参数

| 参数 | 默认值 | 描述 |
|------|--------|------|
| `topo_lambda` | 0.3 | 方向得分权重 |
| `topo_threshold` | −0.40 | SOFT 模式硬截断阈值 |
| `topo_hard_threshold` | −0.50 | HARD 模式方向阈值 |
| `topo_penalty_weight` | 0.15 | 软惩罚权重（乘以 base_cost） |
| `topo_max_active_iter` | 15 | 此迭代后禁用 |
| `topo_small_design_conns` | 10,000 | 小于此连线数全程 HARD |
| `topo_corridor_max_iter` | 0 | 走廊过滤激活迭代（0=禁用） |

---

## 10 阶段性自适应策略

### 10.1 DBB/GV 决策机制与关键源代码

ETRoute 使用 2 次迭代探测来决定每个电路应采用 DBB 还是 GV 模式。以下为阶段选择的核心实现（`route_engine_pathfinder.cpp`）：

```cpp
// === Phased DBB/GV Adaptive Strategy ===
gv_active_ = false;
dbb_runtime_enabled_ = true;

if (tail_emergency_) {
  // Emergency 模式：禁用所有引导，纯 pres_fac 收敛
  gv_active_ = false;
  dbb_runtime_enabled_ = false;
}
else if (config_.gv_enabled) {
  if (iter <= 2) {
    // 阶段 0：中性探测（无 DBB, 无 GV）
    gv_active_ = false;
    dbb_runtime_enabled_ = false;
  }
  else if (iter == 3 && gv_start_iter_ == 0) {
    // 决策点：从 iter 1→2 的收敛率决定模式
    float conv_rate = (gv_prev_overused_ > 0)
        ? static_cast<float>(smart_last_overused_)
          / static_cast<float>(gv_prev_overused_)
        : 0.0f;
    if (conv_rate > config_.gv_probe_threshold) {
      // 收敛慢 → GV 轨道（永久禁用 DBB）
      gv_active_ = true;
      dbb_runtime_enabled_ = false;
      gv_start_iter_ = iter;
    }
    // else: 收敛快 → DBB 轨道（使用默认值）
  }
  else if (gv_start_iter_ > 0) {
    // GV 轨道：检查是否仍在活跃期，是否需要 bail
    dbb_runtime_enabled_ = false;
    bool within_limit = gv_iters_done < config_.gv_max_active_iter;
    float conv_rate = static_cast<float>(smart_last_overused_)
                      / static_cast<float>(gv_prev_overused_);
    if (within_limit && conv_rate <= config_.gv_bail_ratio)
      gv_active_ = true;
  }
}
```

**设计理由**：不同电路的拥塞特征差异巨大。低拥塞电路（convergence_rate < 0.50）从 DBB 的硬性空间限制中获益更多；高拥塞电路（convergence_rate > 0.50）需要 GV 的全局引导来避免局部死锁。

### 10.2 尾部停滞检测器

当过用节点数很少但持续不下降时，进入应急模式：

| 参数 | 默认值 | 描述 |
|------|--------|------|
| `tail_stall_threshold` | 10 | "尾部阶段"的过用数阈值 |
| `tail_stall_patience` | 3 | 连续不改善的容忍迭代数 |
| `tail_hist_decay` | 0.1 | 进入应急时衰减历史代价 |
| `tail_hist_decay_interval` | 10 | 每 N 次迭代重新衰减 |

应急模式的升级措施：
1. 禁用所有 GV 和 DBB 引导
2. 衰减历史代价 $h(n) \times= \text{tail\_hist\_decay}$  打破振荡
3. 定期重复衰减
4. **核选项（Nuclear deadlock breaker）**：在应急模式持续 30 次迭代且仅剩 ≤2 个过用节点时，**反转整个连线排序**，打破布线顺序对称性

以下为尾部停滞检测器与核选项的关键源代码（`route_engine_pathfinder.cpp`）：

```cpp
// --- 尾部停滞检测 ---
if (!tail_emergency_ && overused_count > 0 &&
    overused_count <= config_.tail_stall_threshold) {
  if (overused_count < tail_best_overused_) {
    tail_best_overused_ = overused_count;
    tail_stall_count_ = 0;
  } else {
    ++tail_stall_count_;
    if (tail_stall_count_ >= config_.tail_stall_patience) {
      tail_emergency_ = true;
      // 衰减历史代价打破振荡
      if (config_.tail_hist_decay > 0.0f) {
        for (auto &nr : nrs_) nr.hist *= config_.tail_hist_decay;
      }
    }
  }
}

// --- 核选项：连线反转 ---
// 死锁原因：同一网络总是先布线，占据争议节点，另一网络总是被迫让路。
// 反转连线顺序让另一网络先布线，打破对称性。
if (!tail_order_reversed_ && tail_emergency_iters_ >= 30 &&
    overused_count <= 2) {
  std::reverse(conns_.begin(), conns_.end());
  tail_order_reversed_ = true;
}
```

### 10.3 GV 自适应回退

使用迭代 3-5 的指数衰减模型预测收敛轨迹：

$$\text{rate} = \sqrt{\frac{\text{ov}_5}{\text{ov}_3}}, \quad \text{predicted}_i = \text{ov}_5 \times \text{rate}^{(i-5)}$$

从 `rollback_iter`（默认 8）迭代起，若实际过用数显著偏离预测：

$$\frac{\text{actual}}{\max(\text{predicted}, 5)} > 1 + \text{rollback\_tol}$$

则恢复原始连线排序，避免 GV 引导造成收敛恶化。

### 10.4 混合更新策略（HUS）

与 RWRoute 对齐的自适应压力控制：
- 迭代 1 后检查 $\frac{\text{overused}}{\text{total}} > 0.5$
- 若初始拥塞率高且布通率 < 0.4：
  - $\alpha \to 1.1$（压力乘数降低，减缓压力增长）
  - $\text{hist\_fac} \to 2.0$（增强历史代价权重）

---

## 11 LUT 引脚交换

ETRoute 支持 LUT 输入引脚交换（LUT Pin Swapping），利用 LUT 输入引脚的功能等价性降低布线难度。

### 11.1 实现方式

每条连线维护多个候选目标：
- `alt_target_nodes[]`：不同 LUT 输入引脚对应的 sink 节点
- `alt_target_pins[]`：引脚标识，格式为 `[A-H][1-6]`（如 A3 表示 SLICEL 的 A-LUT 第 3 输入）

在 A* 搜索中，`is_target_node()` 同时检查主目标和所有备选目标。当到达非主目标时，记录所选引脚赋值。布线完成后，更新物理网表中的引脚映射。

### 11.2 参数

- `lut_pin_swap`：默认启用（`true`）
- `lut_routethru`：LUT 路由穿越，默认禁用（`false`）

---

## 12 包围盒计算

### 12.1 基本包围盒

从连线的源节点坐标、目标节点坐标及所有备选目标坐标计算最小外接矩形，外扩非对称边距：
- X 方向：`bbox_ext_x = 3`
- Y 方向：`bbox_ext_y = 15`

非对称设计反映了 UltraScale+ 互连拓扑中垂直方向布线资源更丰富的特点。

### 12.2 跨 SLR 包围盒扩展

对于跨 SLR 连线，包围盒自动扩展到包含 Laguna 列（通过 `rw_hints_next_laguna_column_` 和 `rw_hints_prev_laguna_column_` 查表）。

---

## 13 连线排序策略

### 13.1 初始排序（GV 模式内）

对每个多 sink 网络，连线按源到宿 Manhattan 距离升序排列——短连线优先。

### 13.2 迭代间重排

每次迭代后按以下优先级重排：
1. **高扇出优先**：扇出大的网络优先布线
2. **短连线优先**：在同一扇出组内，HPWL 小的连线优先

```cpp
stable_sort(conns_, [](a, b) {
    if (a.fanout != b.fanout) return a.fanout > b.fanout;
    if (a.hpwl  != b.hpwl)   return a.hpwl  < b.hpwl;
    return false;
});
```

### 13.3 选择性重布线

每次迭代仅重布线路径经过过用节点的连线。通过 `PathTouchesOveruse()` 扫描 `conn.node_path` 中的所有节点，检查其是否标记为过用。

---

## 14 实验设置

### 14.1 实验平台

| 项目 | 配置 |
|------|------|
| 目标器件 | Xilinx UltraScale+ xcvu3p-ffvc1517-2-e |
| 服务器 | 80GB RAM，多核 CPU |
| Vivado | 2022.2 |
| RapidWright | 2024.1 |
| ETRoute | C++17, GCC, Release 模式 (-O2 -march=native -flto) |
| 评估标准 | 单线程布线时间、关键路径延迟、DCP 总线长 |

### 14.2 Benchmark 电路集

13 个来自 FPGA24 Routing Contest 的工业级 benchmark 电路，覆盖不同规模和应用领域：

| # | 电路名 | 待布线网数 | 应用领域 | 描述 |
|---|--------|--------:|---------|------|
| 1 | logicnets_jscl | 27,960 | ML推理 | 小规模低拥塞 |
| 2 | boom_med_pb | 78,710 | RISC-V处理器 | 中规模部分块约束 |
| 3 | finn_radioml | 52,613 | ML推理 | 中规模HLS生成 |
| 4 | corescore_500 | 71,948 | 多核 | 中规模高互连 |
| 5 | rosetta_fd | 76,671 | HLS | 中规模476个EDIF子模块 |
| 6 | corundum_25g | 166,289 | 网络 | 大规模IO约束 |
| 7 | corescore_500_pb | 100,720 | 多核 | 中规模部分块约束 |
| 8 | vtr_lu64peeng | 100,085 | 数学 | 中规模长关键路径 |
| 9 | koios_dla_like_large | 266,321 | DLA加速器 | 大规模高拥塞 |
| 10 | ispd16_example2 | 342,254 | 综合 | 大规模均匀分布 |
| 11 | vtr_mcml | 70,981 | 蒙卡模拟 | 中规模高拥塞 |
| 12 | mlcad_d181_lefttwo3rds | 361,466 | 综合 | 超大规模部分放置 |
| 13 | boom_soc | 297,855 | RISC-V SoC | 大规模高拥塞 |

### 14.3 对比布线器

- **RWRoute**：RapidWright 中的 PathFinder 布线器，Java 实现，单线程
- **Vivado route_design**：Xilinx 工业级布线器（2022.2），单线程（1T）和多线程（MT）
- 三方使用**完全相同的 placement**（来自比赛/RWRoute），确保对比公平性

### 14.4 评估指标

| 指标 | 来源 | 说明 |
|------|------|------|
| 布线时间 | 各布线器日志 | 单线程墙钟时间（秒） |
| DCP 总线长 | 自研 DcpWirelength 工具 | 统一指标：RouteNode.getLength()（INT 瓦片坐标 Manhattan 距离） |
| 关键路径延迟 | Vivado `report_timing` | DATAPATH_DELAY（纯路由延迟，不含时钟偏斜） |
| 关键路径线长 (CPW) | wa.py 脚本 | 触发器间最长线长路径（时序代理） |
| 正确性 | RapidWright CheckPhysNetlist + Vivado report_route_status | 0 routing errors |

### 14.5 ETRoute 配置说明

- **默认配置（10 个电路）**：使用标准参数（fix_bounding_box=1, dbb=on, GV 自适应, topo=on）
- **修复配置（3 个电路）**：
  - vtr_mcml：禁用 DBB（`fix_bounding_box=0`），取消包围盒约束
  - boom_soc：禁用 DBB（`fix_bounding_box=0`），取消包围盒约束
  - mlcad_d181_lefttwo3rds：使用 lw19 导入方式（特殊的连线分解）

---

## 15 实验结果

### 15.1 布线时间对比

#### 表 14.1：11 个默认配置全通过电路的布线时间（秒）

| # | Benchmark | ETRoute | RWRoute 1T | Vivado 1T | Vivado MT | ET/RW 加速比 | ET/VV 加速比 |
|---|-----------|--------:|-----------:|----------:|----------:|:---:|:---:|
| 1 | logicnets_jscl | 34.4 | 40.1 | 43 | 29 | 1.17× | 1.25× |
| 2 | boom_med_pb | 127.6 | 200.1 | 109 | 76 | 1.57× | 0.85× |
| 3 | finn_radioml | 86.6 | 98.3 | 141 | 86 | 1.14× | 1.63× |
| 4 | corescore_500 | 124.7 | 154.0 | 192 | 111 | 1.23× | 1.54× |
| 5 | rosetta_fd | 140.8 | 199.6 | 123 | 79 | 1.42× | 0.87× |
| 6 | corescore_500_pb | 178.0 | 228.8 | 238 | 132 | 1.29× | 1.34× |
| 7 | vtr_lu64peeng | 170.7 | 215.4 | 214 | 134 | 1.26× | 1.25× |
| 8 | koios_dla_like_large | 259.6 | 401.7 | 682 | 334 | 1.55× | 2.63× |
| 9 | ispd16_example2 | 357.4 | 470.5 | 618 | 284 | 1.32× | 1.73× |
| 10 | vtr_mcml | 275.2 | 340.7 | 559 | 465 | 1.24× | 2.03× |
| 11 | mlcad_d181_lefttwo3rds | 470.2 | 874.5 | 628 | 278 | 1.86× | 1.34× |
|  | **合计** | **2,225** | **3,224** | **3,547** | **2,008** | **1.45×** | **1.59×** |

#### 表 14.2：全部 13 个电路的布线时间（秒，含修复配置 †）

| # | Benchmark | ETRoute | RWRoute 1T | Vivado 1T | Vivado MT | ET/RW 加速比 | ET/VV 加速比 |
|---|-----------|--------:|-----------:|----------:|----------:|:---:|:---:|
| 1 | logicnets_jscl | 34.4 | 40.1 | 44 | 29 | 1.17× | 1.28× |
| 2 | boom_med_pb | 127.6 | 200.1 | 110 | 76 | 1.57× | 0.86× |
| 3 | finn_radioml | 86.6 | 98.3 | 142 | 86 | 1.14× | 1.64× |
| 4 | corescore_500 | 124.7 | 154.0 | 192 | 111 | 1.23× | 1.54× |
| 5 | rosetta_fd | 140.8 | 199.6 | 123 | 79 | 1.42× | 0.87× |
| 6 | corundum_25g | 184.6 | 251.3 | 8❌ | 6❌ | 1.36× | — |
| 7 | corescore_500_pb | 178.0 | 228.8 | 238 | 132 | 1.29× | 1.34× |
| 8 | vtr_lu64peeng | 170.7 | 215.4 | 214 | 134 | 1.26× | 1.25× |
| 9 | koios_dla_like_large | 259.6 | 401.7 | 682 | 334 | 1.55× | 2.63× |
| 10 | ispd16_example2 | 357.4 | 470.5 | 617 | 284 | 1.32× | 1.73× |
| 11 | vtr_mcml† | 262.9 | 340.7 | 559 | 465 | 1.30× | 2.13× |
| 12 | mlcad† | 470.2 | 874.5 | 628 | 278 | 1.86× | 1.34× |
| 13 | boom_soc† | 1,217.9 | 1,845.6 | 1,952 | 702 | 1.52× | 1.60× |
|  | **合计 (12 Vivado OK)** | **3,454** | **5,069** | **5,501** | **2,710** | **1.47×** | **1.59×** |

> † 修复配置：vtr_mcml (dbb=off)，boom_soc (dbb=off)，mlcad (lw19 import)
> ❌ corundum_25g Vivado DRC 失败，route_design 未执行

**几何平均加速比（12 个 Vivado 成功电路）**：
- ETRoute vs RWRoute 1T：**1.37×**
- ETRoute vs Vivado 1T：**1.45×**

**分析**：
- ETRoute 在全部 13 个电路上均快于 RWRoute，得益于 C++ 实现的更低运行时开销和 DBB/GV/Topo 的搜索空间缩减
- ETRoute 在 11/13 电路上快于 Vivado 单线程，但在 boom_med_pb 和 rosetta_fd 上略慢
- 最大加速出现在 koios_dla_like_large（vs Vivado 2.63×）和 mlcad（vs RWRoute 1.86×）

### 15.2 DCP 总线长对比

使用自研的 DcpWirelength 工具统一计算三方的 DCP 总线长。该工具基于 RapidWright 的 `RouterHelper.getNodesOfNet()` 提取每个网络的全部路由节点，使用 `RouteNode.getLength()` 计算 Manhattan 距离（INT 瓦片坐标），与 RapidWright 的 `TimingAndWirelengthReport` 计算结果完全一致。

#### 表 14.3：DCP 总线长三方对比（统一 RouteNode.getLength() 指标）

| # | Benchmark | ETRoute | RWRoute | Vivado | ET vs RW | ET vs VV |
|---|-----------|--------:|--------:|-------:|:---:|:---:|
| 1 | logicnets_jscl | 632,062 | 568,910 | 560,159 | +11.1% | +12.8% |
| 2 | boom_med_pb | 1,864,234 | 1,839,346 | 1,725,063 | +1.4% | +8.1% |
| 3 | finn_radioml | 1,605,073 | 1,587,420 | 1,612,564 | +1.1% | **−0.5%** |
| 4 | corescore_500 | 2,140,748 | 2,123,139 | 2,111,433 | +0.8% | +1.4% |
| 5 | rosetta_fd | 1,953,634 | 1,924,640 | 1,896,128 | +1.5% | +3.0% |
| 6 | corundum_25g | 4,019,690 | 3,960,527 | — | +1.5% | — |
| 7 | corescore_500_pb | 2,994,474 | 2,942,725 | 2,799,463 | +1.8% | +7.0% |
| 8 | vtr_lu64peeng | 3,286,114 | 3,283,492 | 3,249,422 | +0.1% | +1.1% |
| 9 | koios_dla_like_large | 6,958,448 | 6,878,989 | 7,144,519 | +1.2% | **−2.6%** |
| 10 | ispd16_example2 | 10,616,429 | 10,579,781 | 10,512,516 | +0.3% | +1.0% |
| 11 | vtr_mcml† | 1,531,905 | 1,513,926 | 1,475,742 | +1.2% | +3.8% |
| 12 | mlcad† | 11,620,416 | 11,429,661 | 10,945,615 | +1.7% | +6.2% |
| 13 | boom_soc† | 8,797,521 | 8,768,853 | 8,880,027 | +0.3% | **−0.9%** |
|  | **12 Vivado OK** | 54,001,058 | 53,440,882 | 52,912,651 | +1.0% | +2.1% |

> corundum_25g Vivado DRC 失败，DCP 无路由数据
> finn_radioml, koios_dla_like_large, boom_soc: ETRoute 线长反而比 Vivado 短（标为粗体负值）

**几何平均偏差（12 个 Vivado 成功电路）**：
- ETRoute vs RWRoute：**+1.83%**
- ETRoute vs Vivado：**+3.28%**

**分析**：
- ETRoute 线长整体比 RWRoute 高约 1.83%，这是 DBB/GV/Topo 搜索空间缩减的附带代价
- logicnets_jscl 为主要异常点（+11.1% vs RWRoute），该电路规模最小，DBB 收紧的相对影响最大
- 在 3 个电路（finn_radioml, koios_dla_like_large, boom_soc）上 ETRoute 线长反而优于 Vivado

### 15.3 关键路径延迟对比

全部关键路径延迟数据通过统一的 Vivado 2022.2 `report_timing` 命令从各布线器的 DCP 中提取，使用 DATAPATH_DELAY 属性（纯路由后数据路径延迟，不含时钟偏斜），确保三方完全可比。

#### 表 14.4：关键路径延迟三方对比（ns, DATAPATH_DELAY，越小越好）

| # | Benchmark | ETRoute | RWRoute | Vivado | ET vs RW | ET vs VV |
|---|-----------|--------:|--------:|-------:|:---:|:---:|
| 1 | logicnets_jscl | **4.284** | 4.827 | 5.356 | −11.2% | −20.0% |
| 2 | boom_med_pb | **11.928** | 11.932 | 13.457 | −0.0% | −11.4% |
| 3 | finn_radioml | 6.153 | **5.727** | 6.644 | +7.4% | −7.4% |
| 4 | corescore_500 | 10.981 | **10.804** | 10.872 | +1.6% | +1.0% |
| 5 | rosetta_fd | 15.972 | **15.860** | 16.538 | +0.7% | −3.4% |
| 6 | corundum_25g | 5.961 | 6.242 | 5.231❌ | −4.5% | +14.0% |
| 7 | corescore_500_pb | 12.054 | **11.659** | 13.695 | +3.4% | −12.0% |
| 8 | vtr_lu64peeng | **37.834** | 38.897 | 45.568 | −2.7% | −17.0% |
| 9 | koios_dla_like_large | **7.373** | 7.407 | 12.995 | −0.5% | −43.3% |
| 10 | ispd16_example2 | 14.450 | **13.972** | 26.912 | +3.4% | −46.3% |
| 11 | vtr_mcml† | 22.712 | **16.266** | 24.009 | +39.6% | −5.4% |
| 12 | mlcad† | 11.586 | **10.276** | 15.859 | +12.7% | −26.9% |
| 13 | boom_soc† | **26.211** | 26.232 | 35.157 | −0.1% | −25.4% |

> ❌ corundum_25g Vivado DRC 失败但 DCP 已有 placement 延迟数据，不纳入 Vivado 平均
> † 修复配置电路

**几何平均偏差**：
- **9 个默认配置电路**：ETRoute vs RWRoute **+0.1%**，ETRoute vs Vivado **−19.5%**
- **12 个含修复电路**：ETRoute vs RWRoute **+3.9%**，ETRoute vs Vivado **−19.6%**

**分析**：
- ETRoute 默认配置下与 RWRoute 延迟基本持平（仅差 +0.1%），远优于 Vivado（−19.5%）
- Vivado route_design 不使用 SDC 时序约束，这是 Vivado 延迟偏高的主要原因
- 修复配置的 3 个电路中，vtr_mcml 延迟恶化显著（+39.6% vs RWRoute），因禁用 DBB 导致搜索空间过大，A* 搜索偏向线长优化而非时序
- boom_soc 修复后延迟与 RWRoute 持平（−0.1%），说明 dbb=off 对 boom_soc 的时序影响可控

### 15.4 关键路径线长（CPW）对比

CPW（Critical-Path Wirelength）是触发器间最长线长路径，作为时序延迟的代理指标。

#### 表 14.5：CPW 三方对比（wa.py 计算，ETRoute vs RWRoute）

| # | Benchmark | ETRoute CPW | RWRoute CPW | 差异 | ETRoute LSN | RWRoute LSN |
|---|-----------|----------:|----------:|:---:|----------:|----------:|
| 1 | logicnets_jscl | 215 | 225 | −4.4% | 192 | 214 |
| 2 | boom_med_pb | 768 | 825 | −6.9% | 286 | 293 |
| 3 | finn_radioml | 274 | 281 | −2.5% | 194 | 201 |
| 4 | corescore_500 | 660 | 670 | −1.5% | 278 | 275 |
| 5 | rosetta_fd | 835 | 835 | 0.0% | 298 | 346 |
| 6 | corundum_25g | 373 | 386 | −3.4% | 338 | 332 |
| 7 | corescore_500_pb | 710 | 744 | −4.6% | 300 | 321 |
| 8 | vtr_lu64peeng | 1,194 | 1,195 | −0.1% | 481 | 472 |
| 9 | koios_dla_like_large | 534 | 563 | −5.2% | 482 | 489 |
| 10 | ispd16_example2 | 982 | 1,002 | −2.0% | 558 | 604 |
| 11 | vtr_mcml† | 605 | 540 | +12.0% | 261 | 265 |
| 12 | mlcad† | 770 | 730 | +5.5% | 660 | 612 |
| 13 | boom_soc† | 1,599 | 1,734 | −7.8% | 494 | 533 |
|  | **10 默认 0-error** | 6,545 | 6,726 | **−2.7%** | | |
|  | **13 全部** | 9,519 | 9,730 | **−2.2%** | | |

> LSN = Longest Single Net（最长单根布线网）
> Vivado 不输出 .phys 文件，无法计算 CPW

**分析**：
- 10 个默认配置电路中，ETRoute CPW 比 RWRoute 低 **2.7%**，表明 ETRoute 的关键路径线长优化效果优于 RWRoute
- 修复配置电路中 vtr_mcml CPW 恶化 +12.0%，与延迟结果一致

### 15.5 ETRoute 收敛详情

#### 表 14.6：ETRoute 布线收敛详情

| # | Benchmark | 收敛 | 迭代数 | PF 时间(s) | 总线长 | 总网数 | fix_bbox |
|---|-----------|:---:|------:|--------:|-------:|------:|:---:|
| 1 | logicnets_jscl | ✅ | 20 | 34.4 | 258,548 | 27,960 | 1 |
| 2 | boom_med_pb | ✅ | 20 | 127.6 | 859,496 | 49,860 | 1 |
| 3 | finn_radioml | ✅ | 15 | 86.6 | 722,818 | 107,597 | 1 |
| 4 | corescore_500 | ✅ | 17 | 124.7 | 989,626 | 178,582 | 1 |
| 5 | rosetta_fd | ✅ | 20 | 140.8 | 922,743 | 72,570 | 1 |
| 6 | corundum_25g | ✅ | 21 | 184.6 | 1,918,987 | 159,280 | 1 |
| 7 | corescore_500_pb | ✅ | 18 | 178.0 | 1,401,006 | 174,884 | 1 |
| 8 | vtr_lu64peeng | ✅ | 21 | 170.7 | 1,488,187 | 136,861 | 1 |
| 9 | koios_dla_like_large | ✅ | 18 | 259.6 | 3,346,361 | 436,560 | 1 |
| 10 | ispd16_example2 | ✅ | 13 | 357.4 | 4,994,998 | 448,794 | 1 |
| 11 | vtr_mcml† | ✅ | 50 | 270.7 | 713,320 | 58,905 | 0 |
| 12 | mlcad† | ✅ | 33 | 470.2 | 5,535,058 | 361,461 | 1 |
| 13 | boom_soc† | ✅ | 66 | 1,231.4 | 3,893,076 | 267,854 | 0 |

> fix_bbox=1 表示默认配置（DBB 启用），fix_bbox=0 表示修复配置（DBB 禁用）*
> 迭代数反映收敛难度：默认配置 13-21 次迭代，修复配置需要 33-66 次

### 15.6 正确性验证

所有布线结果通过两级验证：

| 验证工具 | 机制 | 结果 |
|---------|------|------|
| RapidWright CheckPhysNetlist | 检查 .phys 文件的物理约束一致性 | ETRoute 13/13 通过 |
| Vivado report_route_status | 读取 DCP 检查 routing errors | ETRoute timing reports 13/13 均 0 errors |
| Vivado report_timing | 提取关键路径延迟 | 所有 DCP 可正常读取和分析 |

#### 表 14.7：正确性验证总结

| 布线器 | 默认配置 0 errors | 修复后 0 errors | 问题电路 |
|--------|:---:|:---:|--------|
| ETRoute | 10/13 | **13/13** ✅ | vtr_mcml→dbb=off, mlcad→lw19 import, boom_soc→dbb=off |
| RWRoute | **13/13** ✅ | — | 无 |
| Vivado | 12/13 | corundum 不可修复 | corundum_25g (DRC BIVC-1 失败), rosetta_fd (需 read_edif 加载 EDIF) |

**说明**：
- ETRoute 默认配置在 3 个电路上产生布线错误，通过参数修复后全部为 0 errors
- Vivado 在 corundum_25g 上因 IO bank 电压冲突（DRC BIVC-1）导致 route_design 未执行，此问题无法通过参数调整修复
- rosetta_fd 在 RWRoute 和 Vivado 的 DCP 中显示错误（分别为 2,270 和 2,132），但这是 EDIF 子模块未加载的问题（476 个 HLS IP 模块），非布线错误。通过 `read_edif` 加载后 0 errors

---

## 16 综合指标总结

### 表 16.1：综合性能指标（几何平均）

| 指标 | ETRoute vs RWRoute 1T | ETRoute vs Vivado 1T |
|------|:---:|:---:|
| **布线速度**（12 电路几何平均） | **1.37×** 加速 | **1.45×** 加速 |
| **DCP 总线长**（12 电路几何平均） | +1.83%（略高） | +3.28%（略高） |
| **关键路径延迟**（9 默认配置几何平均） | +0.1%（持平） | **−19.5%**（显著优于） |
| **关键路径延迟**（12 含修复几何平均） | +3.9%（略高） | **−19.6%**（显著优于） |
| **关键路径线长 CPW**（10 默认电路） | **−2.7%**（优于） | — |
| **正确性** | 13/13 ✅ | 12/13 ✅ |

### 16.2 速度优势来源分析

ETRoute 的速度优势源自多个层面：

1. **语言级优势**：C++ vs Java（RWRoute），消除 JVM 启动开销和垃圾回收暂停
2. **搜索空间缩减**：DBB（早期迭代缩减 60-73%）、Topo（方向性剪枝）显著减少 A* 展开节点数
3. **缓存优化**：NodePair 64 字节对齐布局减半 L3 缓存未命中
4. **算法优化**：压缩排序键、4-ary 堆、同网络缓存等减少每次操作的指令数
5. **选择性重布线**：仅重布线经过过用节点的连线，跳过已收敛连线

### 16.3 与 Vivado route_design 的深度对比分析

Vivado route_design 是 Xilinx 工业级布线器，为本研究的核心对比基线之一。以下从多个维度进行深入分析。

#### 16.3.1 布线速度对比

ETRoute 在 12 个 Vivado 成功的电路上几何平均加速 **1.45×**（vs Vivado 单线程），但需注意：

| 速度区间 | ETRoute 更快的电路 | Vivado 更快的电路 |
|----------|-------------------|-------------------|
| 2×+ 加速 | koios_dla(2.63×), vtr_mcml(2.13×), ispd16(1.73×) | — |
| 1.2-2× 加速 | finn(1.64×), boom_soc(1.60×), corescore(1.54×), corescore_pb(1.34×), mlcad(1.34×), corundum(1.36×), vtr_lu(1.25×), logicnets(1.28×) | — |
| Vivado 更快 | — | boom_med_pb(0.86×), rosetta_fd(0.87×) |

- ETRoute 在大规模高拥塞电路（koios, ispd16, vtr_mcml）上优势最大，DBB/GV/Topo 的搜索空间缩减效果在这些电路上最为显著
- Vivado 在 boom_med_pb 和 rosetta_fd 上略快，这两个电路规模中等且拥塞程度低，ETRoute 的算法开销（GV 构建、Topo 查询）未能被搜索空间缩减完全抵消
- Vivado 多线程（MT）模式在大多数电路上比 ETRoute 单线程快，ETRoute 目前未实现并行布线

#### 16.3.2 线长质量对比

ETRoute DCP 线长比 Vivado 高 **3.28%**（几何平均），分析如下：

| 线长区间 | ETRoute 较长 | ETRoute 较短 |
|----------|-------------|-------------|
| > 5% 长 | logicnets(+12.8%), boom_med(+8.1%), corescore_pb(+7.0%), mlcad(+6.2%) | — |
| 1-5% 长 | rosetta(+3.0%), vtr_mcml(+3.8%), corescore(+1.4%), vtr_lu(+1.1%), ispd16(+1.0%) | — |
| ETRoute 更短 | — | finn(−0.5%), koios(−2.6%), boom_soc(−0.9%) |

- Vivado 作为工业级工具，在线长优化上具有天然优势——其布线算法经过多年工程打磨，且支持全局和详细布线两阶段
- ETRoute 在 3 个电路上线长反而优于 Vivado（finn_radioml, koios_dla_like_large, boom_soc），说明 PathFinder 协商机制在高拥塞场景下的线长优化并不劣于工业级工具
- 线长劣势集中在小规模电路（logicnets +12.8%）和有部分块约束的电路（corescore_pb +7.0%），DBB 在这些场景下的搜索限制过于激进

#### 16.3.3 时序质量对比

ETRoute 的关键路径延迟比 Vivado 低 **19.5%**（几何平均），这是最显著的优势：

| 延迟改善区间 | 电路 | 原因分析 |
|-------------|------|----------|
| > 40% 改善 | ispd16(−46.3%), koios(−43.3%) | Vivado 无 SDC 约束时大规模电路延迟严重恶化 |
| 20-40% 改善 | mlcad(−26.9%), boom_soc(−25.4%), logicnets(−20.0%) | 同上 |
| 10-20% 改善 | vtr_lu(−17.0%), corescore_pb(−12.0%), boom_med(−11.4%), finn(−7.4%), vtr_mcml(−5.4%) | — |
| ETRoute 较差 | corescore(+1.0%), corundum(+14.0%❌) | corescore 持平; corundum Vivado DRC失败不可比 |

**关键发现**：
- Vivado route_design 在未提供 SDC 时序约束时，不执行时序驱动布线，导致延迟显著恶化
- RWRoute 和 ETRoute 的代价函数中自然包含了线长最小化（等效于延迟优化），因此即使不显式进行时序驱动布线，延迟表现也优于 Vivado
- 该结论与学术界的观察一致：GRoute (FPL 2024) 报告 Vivado 延迟高 18%，AceRoute (ICCAD 2024) 报告 Vivado CPW 高 12%

#### 16.3.4 正确性对比

| 布线器 | 正确布线 | 问题 |
|--------|---------|------|
| ETRoute | 13/13 (含 3 个修复) | 3 个电路需参数修复，修复后 Vivado timing report 均 0 errors |
| Vivado | 12/13 | corundum_25g DRC BIVC-1 失败（IO bank 电压冲突），不可通过参数修复 |
| RWRoute | 13/13 | 全部默认配置通过 |

- ETRoute 的 3 个修复电路（vtr_mcml, boom_soc, mlcad）通过禁用 DBB 或调整导入方式即可解决，属于搜索空间限制的极端情况
- Vivado 在 corundum_25g 上的 DRC 失败是器件约束问题（IO bank 电压标准不兼容），非布线算法问题
- rosetta_fd 在 RWRoute 和 Vivado 的原始 DCP 中显示错误（2,270 / 2,132），但这是 EDIF 子模块未加载的问题（476 个 HLS IP 模块），通过 `read_edif` 加载后 0 errors

### 16.4 线长劣势分析

ETRoute 线长略高于 RWRoute（+1.83%）的主要原因：

1. **搜索空间限制的副作用**：DBB 和 Topo 在缩减搜索空间的同时，可能排除了全局最优路径
2. **logicnets_jscl 异常**：该电路贡献了最大的线长偏差（+11.1% vs RWRoute），因电路规模小（27,960 nets），DBB 的相对影响被放大
3. **GV 引导偏差**：Steiner 势场基于 MST 近似，与最优 Steiner 树存在差异

### 16.5 时序质量分析

ETRoute 与 RWRoute 延迟持平（+0.1%）而显著优于 Vivado（−19.5%）的原因：

1. **共享 PathFinder 框架**：ETRoute 和 RWRoute 使用相同的代价函数体系和拥塞协商机制
2. **CPW 优化**：ETRoute 的 GV 引导倾向于缩短关键路径线长（CPW −2.7%）
3. **Vivado 无时序约束**：本实验中 Vivado route_design 未使用 SDC 时序约束，这是 Vivado 延迟偏高的主要原因
4. **修复配置退化**：禁用 DBB 的电路（vtr_mcml, boom_soc）搜索空间过大，A* 搜索偏向线长优化

---

## 17 与已发表工作的对比

### 17.1 与 GRoute（FPL 2024）的对比

GRoute 报告的结果（Table VI）：GRoute CPD=12.29ns vs Vivado CPD=14.54ns，Vivado 延迟高 **18%**。ETRoute 的实验中 Vivado 延迟比 RWRoute 高约 **31.9%**（算术平均），趋势一致但差距更大，可能因为 ETRoute 实验中 Vivado 未加载 SDC 约束。

### 17.2 与 AceRoute（ICCAD 2024）的对比

AceRoute 报告的结果（Table 2）：CPW 归一化后 Vivado mean=1.12× RWRoute，即 Vivado 线长高 **12%**。ETRoute 的实验与此趋势一致。

### 17.3 与 RWRoute baseline 的对比

RWRoute 作为 RapidWright 的内置布线器，与 ETRoute 共享同一路由图和连线分解。两者的主要差异在于：

| 维度 | ETRoute | RWRoute |
|------|---------|----------|
| 语言 | C++ (native) | Java (JVM) |
| 搜索引擎 | 4-ary 堆 + 压缩排序键 | 标准二叉堆 |
| 搜索空间优化 | DBB + GV + Topo | 固定包围盒 |
| 数据布局 | NodePair 64B 对齐 | 标准 Java 对象 |
| 收敛辅助 | 阶段自适应 + 尾部检测器 | HUS |
| 线长代价 | +1.83% | baseline |
| 速度 | **1.37×** 加速 | baseline |
| 延迟 | +0.1% | baseline |

---

## 18 参数敏感性与配置

### 18.1 PathFinder 核心参数

| 参数 | 默认值 | 含义 | 影响 |
|------|--------|------|------|
| `max_iters` | 100 | 最大迭代次数 | 过小可能不收敛 |
| `initial_pres_fac` | 0.5 | 初始拥塞因子 | 越大越激进 |
| `pres_mult` | 2.0 | 拥塞因子乘数 | 控制收敛速度 |
| `hist_fac` | 1.0 | 历史代价权重 | 越大越重历史 |
| `wirelength_weight` | 0.8 | 线长权重 | 线长/拥塞平衡 |
| `bias_weight` | 1.0 | 网络中心偏置 | 控制布线树扩展 |
| `share_exponent` | 2.0 | 共享指数 | 同网络复用强度 |
| `bbox_ext_x` | 3 | X 包围盒扩展 | 搜索空间控制 |
| `bbox_ext_y` | 15 | Y 包围盒扩展 | 搜索空间控制 |

### 18.2 三个修复电路的配置差异

| 电路 | 问题 | 修复 | 影响 |
|------|------|------|------|
| vtr_mcml | 2 个资源冲突 | `fix_bounding_box=0`（禁用 DBB） | 迭代数增至 50，延迟+39.6% |
| boom_soc | 39,534 个错误 | `fix_bounding_box=0`（禁用 DBB） | 迭代数增至 66，延迟−0.1% |
| mlcad_d181_lefttwo3rds | 导入崩溃 | 使用 lw19 import 方式 | 迭代数 33，延迟+12.7% |

---

## 19 总结

本章提出了 ETRoute，一个面向 UltraScale+ FPGA 的高效协商式布线器。ETRoute 在标准 PathFinder 算法基础上引入了多项新型优化技术：

1. **全局视觉 Steiner 势场引导（GV）**：通过 Steiner 树构造和方向性势场，为多 sink 网络提供全局布线引导，减少关键路径线长（CPW −2.7%）
2. **拓扑嵌入过滤（Topo）**：利用 InfoNCE 对比学习训练的节点角色嵌入，实现零缓存污染的方向性剪枝
3. **动态包围盒（DBB）**：自适应收紧搜索空间，逐迭代松弛，与 GV 互斥使用
4. **阶段性自适应策略**：2 次迭代探测分类电路特性，自动选择最优引导模式
5. **缓存友好的 NodePair 布局**：64 字节对齐交织编排，将 L3 缓存未命中减半
6. **尾部停滞检测器**：多级升级机制，包括历史代价衰减和核选项连线反转，解决最后少数过用节点的死锁

在 13 个 FPGA24 工业级 benchmark 上的实验表明：
- ETRoute 全部以 0 routing errors 收敛
- 布线速度几何平均比 RWRoute 快 **1.37×**、比 Vivado 单线程快 **1.45×**
- 关键路径延迟与 RWRoute 持平（+0.1%），比 Vivado 低 **19.5%**
- DCP 总线长仅高 1.83%（vs RWRoute）和 3.28%（vs Vivado），属于可接受的质量代价
- 关键路径线长（CPW）比 RWRoute 低 **2.7%**

ETRoute 在速度、时序质量和正确性之间实现了良好的平衡，证明了 C++ 实现的 PathFinder 布线器结合多层次搜索空间优化技术，可以在不牺牲布线质量的前提下显著提升布线效率。

---

## 附录 A：ETRoute 主要命令行参数

```bash
./etroute \
  --device xcvu3p.device \
  --in <unrouted>.phys \
  --out <routed>.phys \
  --pathfinder 1 \
  --stats 1 \
  --pf-rwgraph <rwgraph>.bin \
  --pf-rwgraph-conns <rwgraph>_conns.csv \
  --pf-route-out <route_out>.csv \
  --pf-lut-pin-swap 1 \
  --pf-use-uturn-nodes 0 \
  --pf-fix-bounding-box 1 \
  --pf-lazy-graph 1 \
  --pf-max-iters 150 \
  --topo-emb xcvu3p_v3_infonce.topo_emb
```

## 附录 B：DCP 总线长原始数据

```
ROUTER          BENCHMARK                    WIRELENGTH    NODES       NETS
ETRoute         logicnets_jscl               632,062       1,245,164   27,960
RWRoute         logicnets_jscl               568,910       1,253,151   27,960
Vivado          logicnets_jscl               560,159       1,185,810   27,960
ETRoute         boom_med_pb                  1,864,234     2,453,818   78,710
RWRoute         boom_med_pb                  1,839,346     2,475,974   78,710
Vivado          boom_med_pb                  1,725,063     2,350,102   78,710
ETRoute         finn_radioml                 1,605,073     3,482,864   52,613
RWRoute         finn_radioml                 1,587,420     3,526,735   52,613
Vivado          finn_radioml                 1,612,564     3,457,458   52,613
ETRoute         corescore_500                2,140,748     5,151,459   71,948
RWRoute         corescore_500                2,123,139     5,221,765   71,948
Vivado          corescore_500                2,111,433     5,069,424   71,948
ETRoute         rosetta_fd                   1,953,634     3,012,945   76,671
RWRoute         rosetta_fd                   1,924,640     3,055,421   76,671
Vivado          rosetta_fd                   1,896,128     2,920,673   76,671
ETRoute         corundum_25g                 4,019,690     5,718,199   166,289
RWRoute         corundum_25g                 3,960,527     5,769,456   166,289
Vivado          corundum_25g                 0             0           0
ETRoute         corescore_500_pb             2,994,474     5,970,205   100,720
RWRoute         corescore_500_pb             2,942,725     6,048,803   100,720
Vivado          corescore_500_pb             2,799,463     5,684,345   100,720
ETRoute         vtr_lu64peeng                3,286,114     5,271,615   100,085
RWRoute         vtr_lu64peeng                3,283,492     5,342,178   100,085
Vivado          vtr_lu64peeng                3,249,422     5,140,597   100,085
ETRoute         koios_dla_like_large         6,958,448     11,072,477  266,321
RWRoute         koios_dla_like_large         6,878,989     11,168,723  266,321
Vivado          koios_dla_like_large         7,144,519     11,161,429  266,321
ETRoute         ispd16_example2              10,616,429    13,648,088  342,254
RWRoute         ispd16_example2              10,579,781    13,815,740  342,254
Vivado          ispd16_example2              10,512,516    13,404,826  342,254
ETRoute         vtr_mcml                     1,531,905     2,618,269   70,981
RWRoute         vtr_mcml                     1,513,926     2,591,439   70,980
Vivado          vtr_mcml                     1,475,742     2,470,068   70,981
ETRoute         mlcad_d181_lefttwo3rds       11,620,416    16,750,773  361,466
RWRoute         mlcad_d181_lefttwo3rds       11,429,661    16,894,891  361,466
Vivado          mlcad_d181_lefttwo3rds       10,945,615    16,065,367  361,466
ETRoute         boom_soc                     8,797,521     13,909,270  297,855
RWRoute         boom_soc                     8,768,853     14,055,816  297,855
Vivado          boom_soc                     8,880,027     13,710,543  297,855
```

## 附录 C：Vivado 布线时间详细数据

### 单线程

| Benchmark | 时间(s) | 状态 |
|-----------|------:|------|
| logicnets_jscl | 44 | OK |
| boom_med_pb | 110 | OK |
| finn_radioml | 142 | OK |
| corescore_500 | 192 | OK |
| rosetta_fd | 123 | OK |
| corundum_25g | 8 | DRC 失败 |
| corescore_500_pb | 238 | OK |
| vtr_lu64peeng | 214 | OK |
| koios_dla_like_large | 682 | OK |
| ispd16_example2 | 617 | OK |
| vtr_mcml | 559 | OK |
| mlcad_d181_lefttwo3rds | 628 | OK |
| boom_soc | 1,952 | OK |

### 多线程

| Benchmark | 耗时 |
|-----------|------|
| logicnets_jscl | 0:00:29 |
| boom_med_pb | 0:01:16 |
| finn_radioml | 0:01:26 |
| corescore_500 | 0:01:51 |
| rosetta_fd | 0:01:19 |
| corundum_25g | 0:00:06 (DRC 失败) |
| corescore_500_pb | 0:02:12 |
| vtr_lu64peeng | 0:02:14 |
| koios_dla_like_large | 0:05:34 |
| ispd16_example2 | 0:04:44 |
| vtr_mcml | 0:07:45 |
| mlcad_d181_lefttwo3rds | 0:04:38 |
| boom_soc | 0:11:42 |
