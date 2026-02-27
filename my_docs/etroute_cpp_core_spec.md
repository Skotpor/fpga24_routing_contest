# ETRoute C++ 布线核心（目标/输入输出/接入方式/实现计划）

## 1) 目标定义

### 1.1 核心目标
- **ETRoute C++ 仅承担“寻路迭代核心”**：即所有轮次的 A* 搜索、拥塞更新与收敛判断。
- **上下游完全由 Java（RapidWright/RWRoute）决定并对齐**：
  - Java 负责图构建/过滤范围的定义；
  - Java 负责连接对象（要路由哪些 net/connection，source/sink/alt/ bbox等）；
  - Java 负责最终写回与合法性检查。

### 1.2 功能等价标准（非逐 PIP）
- **设备范围**：UltraScale / UltraScale+。
- **模式**：非 timing-driven（默认需强制一致）。
- **输出合法**：无资源冲突、所有可路由连接完成。
- **指标接近**：push/pop、总线长、关键路径线长、布线迭代时间与 RWRoute 接近（容差可设为 ±10~20%）。

---

## 2) 输入/输出定义

### 2.1 输入（由 Java 生成）
1) **Graph（搜索范围图）**
   - 由 Java 使用 RWRoute 既有的 `RouteNodeGraph` 生成。
   - 图已包含 Java 过滤后的有效范围（C++ 不再二次过滤）。
   - 节点包含：tile/wire 标识、坐标、length、intent、base_cost、类型（exclusive/local 等）。
   - 边包含：child node id + pip 元信息（tile/pipId/方向）。

2) **Connections（连接对象列表）**
   - 由 Java 生成，包含 signal / clock / static 全部要路由对象。
   - 每条连接包含：
     - net 名称或 net id
     - source node id
     - sink node id（+ alt sink）
     - bbox / center / hpwl
     - exclusive sink 类型 / local side / 其他必要属性

3) **配置参数**
   - 完全来自 `RWRouteConfig`，Java 传给 C++：
     - max iters / pres_fac / pres_mult / hist_fac
     - wirelengthWeight / shareExponent
     - bbox margin / bbox ext / use_bbox
     - uturn / lutPinSwap / lutRoutethru
     - hus 参数（如启用）

> 关键要求：C++ 只信任 Java 输入，不再解析 PhysNetlist 或自行构图/过滤。

### 2.2 输出（给 Java 回写）
- **RouteResult**（每条连接一条结果）：
  - 推荐输出 **PIP 序列**（tile_id + pip_id + forward），便于 Java 直接写回。
  - 也可输出 node path，但 Java 需二次映射为 PIP（复杂且容易出错）。

---

## 3) 上下游接入方式（Java <-> C++）

### 3.1 Java → C++（输入）
- 新增/扩展 Java 侧导出器：
  - 直接基于 **RWRoute 已构建的 `RouteNodeGraph`** 导出图。
  - 直接基于 **RWRoute 的 `Connection` 列表** 导出连接对象。
- 建议：导出二进制格式（紧凑、加载快）。

### 3.2 C++ → Java（输出）
- C++ 输出 RouteResult（pip 序列）。
- Java 接收后：
  - 使用 RapidWright Design API 写回 PIPs；
  - `DesignTools.updatePinsIsRouted()` 更新 routed 标志；
  - `ReportRouteStatus` 进行合法性检查。

---

## 4) 基于现有代码的实现计划（尽量复用）

### Phase A：Java 侧（尽量复用 RWRoute/RapidWright）

1) **复用 RWRoute 的图与连接生成**
- 直接使用 `RWRoute.initialize()` 生成 `routingGraph` 与 `Connection` 列表。
- 不再让 C++ 解析 phys 或自行生成连接。

2) **扩展图导出（复用 RWGraphExporter 思路）**
- 现有 `RWGraphExporter` 可作为起点，但需改为：
  - 直接读取 `RWRoute` 内部 `routingGraph`。
  - 保留 Java 已过滤的范围，导出节点/边/PIP。

3) **连接对象导出**
- 基于 RWRoute `Connection` 序列直接导出。
- 包含 source/sink/alt/bbox/center/exclusive sink 信息。

4) **写回结果**
- Java 读 C++ 结果，将 pip 序列写回 Design。
- 复用现有写回工具和路由状态检查。

### Phase B：C++ 侧（尽量复用 ETRoute）

1) **保留 RouteEnginePathfinder 的核心寻路逻辑**
- A* / 拥塞更新 / 迭代逻辑已存在，可复用。

2) **替换输入源**
- 删除/禁用：
  - `BuildConnList()` 里 PhysNetlist 解析。
  - `LoadRwGraph` 自构/自过滤逻辑。
- 改为：
  - 直接读取 Java 输出的 Graph/Connections。

3) **输出 RouteResult**
- 将 `conn.steps` 输出为 pip 序列，供 Java 写回。

### Phase C：参数对齐
- Java 完整映射 `RWRouteConfig` → C++
- C++ 不要“默认修改参数”（除非明确告知 Java）

---

## 5) 验证策略（功能等价）

1) **合法性**
- `ReportRouteStatus` / `assertAllPinsRouted` 必须通过。

2) **指标接近**
- push/pop（RWRoute vs ETRoute）
- 总线长 / 关键路径线长
- 迭代轮次与运行时间

3) **A/B 回归**
- 同 device、同 design、同 config
- RWRoute vs ETRoute 输出指标差距在容差内

---

## 6) 关键注意事项
- Java 决定搜索范围 ⇒ C++ 不再二次过滤。
- C++ 仅执行寻路迭代 ⇒ 不再解析 phys 或重建连接。
- 输出 pip 序列是最稳妥的写回方式。

---

## 7) 建议的最小落地路线
1) Java 导出图（基于 routingGraph）+ 连接对象（基于 Connection）。
2) C++ 读取图/连接，保留现有迭代逻辑。
3) C++ 输出 pip 序列，Java 写回并验证。
4) 指标对齐后再优化性能。

