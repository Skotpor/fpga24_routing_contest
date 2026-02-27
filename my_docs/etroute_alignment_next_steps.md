# ETRoute 与 RWRoute 图/过滤对齐：修改清单 + 计划

## 目标与前提
- **目标**：确保 C++ 端 ETRoute 的“搜索图”与 Java 侧 RWRoute 的图完全一致。C++ 仅执行寻路迭代，不做构图/修图/图级过滤。
- **前提**：Java 侧负责生成最终图与连接对象（含 bbox/alt sink/Exclusive 信息），C++ 只读输入并按连接执行搜索。

---

## 必须遵守的边界
1) **图不可变**（C++ 不得构图/修图/删边/删节点）
2) **bbox 属于连接状态**（可以在 C++ 使用/扩展，但不能用来改图）
3) **过滤仅允许“搜索过程过滤”**（即边级/节点级条件判断，不能改变图结构）

---

## 需要修改的代码（重点对齐差异）

### A. C++：搜索过滤逻辑必须完全复刻 RWRoute
**文件**：`routers/etroute/src/route_engine_pathfinder.cpp`

1) **local_access 过滤**
- 现状：只对 LOCAL + exclusive sink 进行限制，范围明显小于 RWRoute。
- 目标：完全复刻 `RouteNodeGraph.isAccessible()` 的逻辑。
- 需要做：
  - 将 C++ 的 `AllowLocalAccessImpl()` 改为与 Java `RouteNodeGraph.isAccessible()` 一致（包含 NON_LOCAL 的限制；包含 Versal 与 UltraScale 的分支细节）。
  - 在搜索时，对 LOCAL/NON_LOCAL 都调用该访问性判断。

2) **pinfeed 排除规则**
- 现状：C++ 缺少 `RWRoute.isPinfeedExcluded()` 的过滤。
- 目标：实现与 Java 侧相同的 pinfeed 排除逻辑。
- 需要做：
  - 新增 `IsPinfeedExcluded()`（参数可用 node intent + tile/wire 索引 + laguna map + lutRoutethru 状态）。
  - 在搜索邻接边时，若命中排除则过滤。

3) **exclusive_sink 访问一致性**
- 现状：C++ 的 exclusive 逻辑与 Java 仍有小差异（尤其在 LOCAL/RESERVED 的规则）。
- 目标：逐条对齐 RWRoute 中 `exclusive` 相关判断。
- 需要做：
  - 对照 Java 的 `RouteNodeGraph.isAccessible()` 和 `RWRoute` 中的 exclusive 过滤，逐条同步。

> 以上三项是 overuse 爆涨的主要来源，优先级最高。

---

### B. C++：禁止图级过滤/修图
**文件**：`routers/etroute/src/route_engine_pathfinder.cpp`

1) **禁用任何“图级过滤/修图”入口**
- 禁止：对 rwgraph 进行二次过滤、掩码、删节点。
- 保留：仅用于搜索时的边级过滤。

2) **`BuildNodeEdgeAllowed()` 仅用于“输入一致性校验”**
- 如果需要保留，只做 “是否在 rwgraph” 的校验，不做逻辑过滤。

---

### C. Java：bbox 由 Java 统一输出（推荐方案）
**文件**：`RapidWright/src/com/xilinx/rapidwright/rwroute/RWGraphExporter.java`

- 连接导出时已经包含 bbox (xmin/xmax/ymin/ymax)。
- C++ 只使用，不再重算（除非启用动态扩展）。
- 若启用动态 bbox 扩展：需要明确由 C++ 复刻 `Connection.enlargeBoundingBox()` 逻辑。

---

## 对齐验证清单
1) **图一致性验证**
- Java 导出 graph 时打印 `node_count/edge_count/hash`。
- C++ 加载时打印相同指标，必须一致。

2) **过滤一致性验证**
- 选 1~3 个连接，开启 `trace`，输出过滤原因统计（bbox/local_access/pinfeed/exclusive）。
- 与 RWRoute `RWROUTE_BBOX_DUMP` 输出逐条比对。

3) **回归对比**
- logicnets_jscl
- RWRoute vs ETRoute 3 iter：
  - overuse_sum / overuse_max
  - iter_pops / iter_pushes
  - routed connections

---

## 实施计划（按顺序）

### Step 1：local_access 过滤对齐
- 将 C++ 的 `AllowLocalAccessImpl()` 逻辑改为 Java `RouteNodeGraph.isAccessible()` 的等价实现。
- 重点：
  - LOCAL vs NON_LOCAL
  - Exclusive sink 的访问规则
  - Versal 与 UltraScale 分支

### Step 2：pinfeed 排除规则补齐
- 实现 `IsPinfeedExcluded()`
- 搜索邻接时过滤 pinfeed

### Step 3：exclusive_sink 访问一致性复核
- 确认 Local/Reserved 等路径规则与 Java 对齐

### Step 4：graph 一致性校验输出
- Java/C++ 打印 node/edge/hash

### Step 5：迭代对比回归
- RWRoute/ETRoute 在 `RWROUTE_MAX_ITERS=3` 下对比 overuse

---

## 备注
- bbox 若固定（`--fixBoundingBox`），可完全由 Java 一次性传入，不需要 C++ 每轮重算。
- 若启用动态 bbox 扩展，必须复刻 Java `Connection.enlargeBoundingBox()` 的逻辑，且只改变 bbox，不改图。

