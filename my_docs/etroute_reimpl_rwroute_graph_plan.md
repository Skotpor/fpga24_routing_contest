# 在 C++ 中重实现 RWRoute RouteNodeGraph/RouteNodeInfo 逻辑 — 详细方案

目标：在 C++ ETRoute 内部“动态/按需”构建与 RWRoute 等价的 RRG（Routing Resource Graph），并复刻 `RouteNodeGraph` + `RouteNodeInfo` 的全部规则与分支逻辑，尽量让 ETRoute 与 RWRoute 在节点/边生成、过滤、类型识别与代价模型上对齐。

> 说明：本文仅给出“设计与实现方案”，不包含实际代码改动。

---

## 0. 背景与问题定义

RWRoute 的 RRG 具备以下特征：
- **懒构建**：只有访问到的节点才会创建 `RouteNode`，children 也是首次访问时才生成。
- **连接相关过滤**：`RouteNodeGraph.isAccessible()` 依赖 sink 类型、SLR、Laguna 列等。
- **设计/平台相关规则**：Versal/US/US+ 有不同意图与局部规则。
- **动态类型修正**：如 Versal `LOCAL_RESERVED` 在 `initializeRouting()` 中按连接动态生成。

ETRoute 当前采用“静态构图 + 过滤”的方式，无法表达 RWRoute 的动态语义，因此出现 iter 级统计差异与规模差异。

---

## 1. 设计总览

### 1.1 设计方向
在 C++ 里重实现 RWRoute 的两层核心逻辑：
- **RouteNodeInfo**：从 `Device` 的 `Node` 解析出 type、intent、length、begin/end 坐标、是否 pinfeed、是否 uturn 等。
- **RouteNodeGraph**：
  - 维护按 tile+wire 懒创建的 rnode 缓存
  - 动态生成 children（下游）并执行 `isExcluded()`/`isAccessible()`
  - 维护与 RWRoute 一致的 `local_*`、`exclusive_sink`、`pinfeed` 与 `inaccessible` 规则

### 1.2 输出目标
- 在 **相同连接/相同迭代** 情况下，ETRoute 生成的节点集合与 RWRoute 的节点集合尽可能一致。
- 在 **相同连接** 的边展开上，ETRoute 与 RWRoute 的 `getChildren()` 输出一致。
- 使 iter=1 的 pops/pushes/overuse 等统计显著靠拢。

---

## 2. 模块划分与文件规划

### 2.1 C++ 新增/改造模块
建议在 `routers/etroute/src/` 下增加以下模块（或合并进现有目录）：

1) `rwroute_node_info.h/.cpp`
- 目的：复刻 `RapidWright/src/com/xilinx/rapidwright/rwroute/RouteNodeInfo.java`
- 输出：
  - `type`（RouteNodeType）
  - `intent`（IntentCode）
  - `length`
  - `begin/end` 坐标
  - `local_type`（E/W/BOTH/RESERVED）
  - `is_pinfeed` / `is_pinbounce` / `is_inaccessible` / `is_uturn` 等

2) `rwroute_node_graph.h/.cpp`
- 目的：复刻 `RouteNodeGraph` 的关键行为
- 包含：
  - `getOrCreate(node)` 懒构建
  - `getChildren(node)`
  - `isExcluded(parent, child)`
  - `isAccessible(child, conn)`
  - `preserved`、`laguna`、`local` 等辅助缓存

3) `rwroute_node.h/.cpp`
- 目的：C++ 侧 rnode 对象，携带 RWRoute 风格字段：
  - `type`、`length`、`baseCost`、`delay`、`children`、`prev`、`visited`…

### 2.2 与现有 ETRoute 逻辑的衔接
- `RouteEnginePathfinder` 中的 `BuildRoutingEdgeCache()` 和 `IsRoutingEdge()` 的工作被替换或降级
- 在扩展节点时直接调用 `RwRouteNodeGraph.getChildren(conn)`
- **不再依赖** RWGraph 的全量 children

---

## 3. 详细功能对齐清单（必须逐条对齐）

### 3.1 RouteNodeInfo 对齐
需要严格对齐 `RouteNodeInfo.get(node, routingGraph)` 逻辑，包括：
- `intent` 与 `RouteNodeType` 的映射（各系列差异）
- 识别 `LOCAL_*`：
  - US/US+ 的 `INT_NODE_SDQ_*` 特殊处理
  - Versal 的 `NODE_CLE_BNODE` / `NODE_CLE_CNODE`
- 识别 `LAGUNA_PINFEED`、`SUPER_LONG_LINE`
- `length` 规则（包括 horizontal/vertical uturn 的 length 处理）
- `begin/end` 坐标解析
- `baseCost` 对齐（如 SLL/Pinfeed 等特殊 cost）

**关键参考**：
- `RapidWright/src/com/xilinx/rapidwright/rwroute/RouteNode.java`
- `RapidWright/src/com/xilinx/rapidwright/rwroute/RouteNodeInfo.java`

### 3.2 RouteNodeGraph.isExcluded() 对齐
- 复刻 `RouteNodeGraph.isExcluded()` 与子类 `ExportRouteNodeGraph.isExcluded()` 的逻辑
- tile 排除规则（`RouteNodeGraph.isExcludedTile()`）
- 因 LUT routethru 的可用/不可用判断

### 3.3 RouteNodeGraph.isAccessible() 对齐
必须对齐 Versal/US/US+ 所有分支：
- `LOCAL_*` 在非 LUT routethru 的限制
- SLR + Laguna 访问规则
- `EXCLUSIVE_SINK_EAST/WEST/BOTH` 与 local 方向一致性
- Versal CTRL/INT/LOCAL_RESERVED 分支

### 3.4 路由前动态调整
- `initializeRouting()` 中的 **Versal exclusive sink 上行保留**（LOCAL_RESERVED）
- 对 preserved nets 的处理

### 3.5 节点缓存与多线程一致性
- RWRoute 在 `RouteNodeGraph` 中使用 `nodesMap[tile][wire]` lazily create
- ETRoute C++ 必须保证同一 tile/wire 的共享对象一致

---

## 4. 逐步落地方案

### 阶段 A：NodeInfo 移植与单元验证
1. 移植 `RouteNodeInfo` 逻辑到 C++
2. 用现有 `DeviceReader` / `DeviceIndex` 实现 `getNodeInfo(node)`
3. 在 C++ 加入 `--pf-dump-nodes` 输出对比
4. 与 RWRoute `RWROUTE_BBOX_DUMP` 做局部 node 对比

### 阶段 B：NodeGraph 子系统
1. C++ 实现 `getOrCreate()` 与缓存结构
2. 实现 `getChildren()`：
   - 枚举 downhill nodes
   - 走 `isExcluded()`
   - 生成/缓存 children
3. 用最小 net 做 trace 对比

### 阶段 C：连接相关过滤
1. 接入 `isAccessible()` 完整逻辑
2. 结合 `Connection` 对象，确保 local/exclusive sink 与 SLR 规则一致

### 阶段 D：接入 Pathfinder
1. Pathfinder expansion 不再走 `routing_edges_flat_`
2. 直接取 `children` 并进行 cost/queue
3. iter=1 stats 对比

### 阶段 E：收敛与精度对齐
- 对比 `pops/pushes/overuse` 与 `local_access` 等统计
- 修正 cost 细节：`base/present/hist/length`、`float` 精度

---

## 5. 验证策略

### 5.1 局部验证（单连接）
- 使用 RWRoute 的 `RWROUTE_BBOX_DUMP` 与 ETRoute 的 `DumpBBoxCompare`
- 逐节点比较 prefilter/local_access/exclusive_sink 统计

### 5.2 全局 iter=1 对比
- 比较 iter=1 的：
  - pops/pushes
  - overuse_sum/overuse_max
  - filter 统计（local_access、rwgraph、exclusive_sink）

### 5.3 功能回归
- 多个 net 测试
- 同时测试 Versal/US+/US（若设备数据可用）

---

## 6. 风险与注意点

1) **DeviceIndex 与 RWRoute 的 Node 语义不完全一致**
- Node 解析要基于 tile/wire 的真实 node 边界

2) **Versal 系列逻辑复杂**
- `LOCAL_RESERVED`/CTRL/INTF 逻辑必须谨慎

3) **性能风险**
- 动态生成 children 的代价明显高于预构图
- 需要额外缓存策略避免过度重复

---

## 7. 产出清单（可交付件）

- C++ `rwroute_node_info.*` 实现
- C++ `rwroute_node_graph.*` 实现
- Pathfinder 接入与替换边展开逻辑
- 对比脚本或日志分析工具
- 文档：迭代统计对齐报告

---

---

## 9. 参考文件（当前仓库）

- `RapidWright/src/com/xilinx/rapidwright/rwroute/RouteNodeInfo.java`
- `RapidWright/src/com/xilinx/rapidwright/rwroute/RouteNodeGraph.java`
- `RapidWright/src/com/xilinx/rapidwright/rwroute/RouteNode.java`
- `routers/etroute/src/route_engine_pathfinder.cpp`
- `routers/etroute/src/route_graph.h`
- `routers/etroute/src/device_index.h`

