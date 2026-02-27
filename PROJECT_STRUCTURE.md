# FPGA24 路由竞赛项目完整文件结构详解

## 项目信息

- **项目名称**：FPGA24 国际FPGA路由竞赛
- **项目路径**：`/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest`
- **项目类型**：FPGA EDA工具（路由器设计竞赛）
- **主要技术**：Java, C++, Python, FPGA设计
- **构建工具**：Gradle, CMake, Make

---

## 完整目录结构

### 1. **根目录文件**

| 文件名 | 类型 | 描述 |
|--------|------|------|
| `build.gradle` | Gradle配置 | 主项目的Gradle构建配置文件 |
| `settings.gradle` | Gradle配置 | Gradle项目设置（多项目构建） |
| `gradlew` | 脚本 | Unix/Linux Gradle包装脚本 |
| `Makefile` | Make配置 | 替代构建配置 |
| `requirements.txt` | Python | Python依赖文件列表 |
| `compute-score.py` | Python脚本 | 评分计算主脚本 |
| `README.md` | 文档 | 项目主说明文档 |
| `LICENSE.MIT` | 许可证 | MIT开源许可证 |
| `LICENSE-BENCHMARKS.txt` | 许可证 | 基准测试许可证 |

### 2. **alpha_submission/** - Alpha阶段提交

```
alpha_submission/
├── README.md
├── nxroute-poc_container.def          # NetworkX PoC路由器Docker配置
├── rwroute_container.def              # RWRoute路由器Docker配置
└── opencl_example/
    └── opencl_example_container.def   # OpenCL示例容器定义
```

**用途**：第一阶段竞赛提交，包含两个路由器实现的容器定义

### 3. **final_submission/** - 最终提交

```
final_submission/
├── README.md                           # 最终提交说明
├── nxroute-poc_container.def          # （链接指向alpha_submission）
├── rwroute_container.def
└── opencl_example/                    # 符号链接指向alpha_submission
```

**用途**：最终竞赛提交物

### 4. **bin/** - 编译输出目录

```
bin/
└── main/
    └── com/
        └── xilinx/                    # Xilinx Java包结构
```

**内容**：编译后的Java类文件和可执行文件

### 5. **build/** - Gradle构建产物

```
build/
├── classes/                           # 编译的Java类文件
│   └── java/
│       └── main/
├── generated/                         # 生成的源代码和头文件
│   └── sources/
│       ├── annotationProcessor/
│       └── headers/
├── reports/                           # 构建报告
│   └── problems/
│       └── problems-report.html      # 问题报告（HTML）
└── tmp/                              # 临时构建文件
    └── compileJava/
        └── previous-compilation-data.bin
```

**用途**：Gradle自动化构建的输出目录，包含编译产物和报告

### 6. **docs/** - 项目文档（Jekyll静态站点）

```
docs/
├── _config.yml                       # Jekyll配置文件
├── _layouts/
│   └── default.html                 # HTML模板
├── 文档文件：
│   ├── index.md                     # 首页
│   ├── start.md                     # 快速开始指南
│   ├── details.md                   # 详细技术说明
│   ├── advanced.md                  # 高级用法
│   ├── benchmarks.md                # 基准测试信息
│   ├── results.md                   # 结果展示
│   ├── score.md                     # 评分规则
│   ├── alpha_submission.md          # Alpha提交说明
│   ├── final_submission.md          # 最终提交说明
│   ├── contact.md                   # 联系方式
│   └── FAQ.md                       # 常见问题
├── 图像文件：
│   ├── flow-simple.png              # 简化流程图
│   ├── flow-detailed.png            # 详细流程图
│   ├── vivado-conflict.png          # Vivado冲突示例
│   ├── AMD_E_Wh_RGB.jpg            # AMD Logo
│   └── fpga24-contest-slides.pdf    # 竞赛演讲PPT
```

**用途**：项目官方文档，使用Jekyll生成静态网站

### 7. **fpga-interchange-schema/** - FPGA Interchange标准

```
fpga-interchange-schema/
├── LICENSE                           # 许可证
├── README.md
├── cmake/
│   └── cxx_static/                  # CMake静态库配置
│       └── CMakeLists.txt
├── docs/                            # Sphinx文档
│   ├── conf.py
│   ├── requirements.txt
│   ├── Makefile
│   ├── index.rst                   # 文档主页
│   ├── device_resources.md         # 设备资源文档
│   ├── bel_and_site_design.md     # BEL和Site设计
│   ├── pseudo_cells.md             # 伪单元说明
│   ├── environment.yml             # Conda环境配置
│   └── _static/                   # 静态文件
└── interchange/                    # Cap'n Proto格式定义
    ├── capnp/
    │   └── java.capnp             # Java Cap'n Proto定义
    ├── DeviceResources.capnp      # 设备资源格式
    ├── LogicalNetlist.capnp       # 逻辑网表格式
    ├── PhysicalNetlist.capnp      # 物理网表格式
    └── References.capnp           # 参考格式
```

**用途**：FPGA Interchange开放格式标准定义，使用Cap'n Proto序列化格式

### 8. **gradle/** - Gradle包装工具

```
gradle/
└── wrapper/
    ├── gradle-wrapper.jar          # Gradle包装JAR
    └── gradle-wrapper.properties   # 包装配置（Gradle版本等）
```

**用途**：无需安装Gradle即可使用指定版本进行构建

### 9. **my_docs/** - 内部设计文档

```
my_docs/
├── ETRoute_Codex_Spec.md           # ETRoute路由器规范
└── RWRoute_CPP_Plan.md             # RWRoute C++实现计划
```

**用途**：路由器设计和实现计划文档

### 10. **net_printer/** - 网络打印工具

```
net_printer/
├── README.md
└── np.py                           # Python网络打印器实现
```

**用途**：网表分析和打印工具

### 11. **networkx-proof-of-concept-router/** - NetworkX PoC路由器

```
networkx-proof-of-concept-router/
└── nxroute-poc.py                 # Python NetworkX路由器原型实现
```

**用途**：基于NetworkX库的路由器概念验证实现

### 12. **RapidWright/** - FPGA设计工具框架

这是一个完整的FPGA EDA框架子项目：

```
RapidWright/
├── bin/                           # 编译输出目录
├── build/                         # Gradle构建输出
│   ├── classes/
│   ├── generated/
│   ├── libs/                     # 生成的库文件
│   └── tmp/
├── src/                          # Java源代码
│   └── com/                      # Xilinx Java包
├── python/                       # Python绑定
│   ├── src/
│   ├── test/
│   ├── setup.py
│   ├── setup.cfg
│   ├── README.md
│   └── Makefile
├── data/                         # 设备和库数据
│   ├── cell_pin_defaults.dat    # 单元引脚默认值
│   ├── devices/                 # FPGA设备数据库
│   ├── partdump.csv            # 芯片部件信息
│   ├── parts.db                # 部件数据库
│   ├── routeThrus/             # 路由通道
│   └── unisim_data.dat         # Unisim库数据
├── jars/                        # 依赖JAR文件库
│   ├── annotations-20.1.0.jar
│   ├── commons-cli-1.2.jar
│   ├── commons-io-2.11.0.jar
│   ├── jgrapht-core-1.3.0.jar
│   ├── junit-*.jar
│   ├── qtjambi-4.5.2_01.jar    # QT Java绑定
│   ├── rapidwright-api-lib-*.jar
│   ├── jython-*.jar            # Jython支持
│   └── ...（共40+个JAR）
├── tcl/                         # TCL脚本
│   ├── rapidwright.tcl
│   └── rwroute/
├── scripts/                     # 构建和调用脚本
│   └── invoke_rapidwright.sh
├── test/                        # 测试文件
│   ├── src/
│   ├── resources/
│   ├── shared/
│   └── RapidWrightDCP/         # 测试DCP文件
├── timing/                      # 时序数据
│   └── ultrascaleplus/
├── doc/                         # 文档
│   └── SOURCE_HEADER.TXT
├── images/                      # UI图标（40+个PNG）
├── build.gradle
├── settings.gradle
├── Makefile
├── README.md
├── LICENSE.TXT
├── CONTRIBUTING.md
├── RELEASE_NOTES.TXT
└── ...
```

**用途**：Xilinx RapidWright FPGA设计工具框架，提供Java API用于FPGA设计自动化

### 13. **routers/etroute/** - ETRoute路由器实现

```
routers/
└── etroute/
    ├── CMakeLists.txt            # CMake构建配置
    ├── build/                    # CMake构建输出
    ├── src/                      # C++源代码
    │   └── ...
    └── README.md
```

**用途**：ETRoute路由器的C++实现

### 14. **scoring_formula/** - 评分公式

```
scoring_formula/
├── README.md
├── scoring_formula.py            # 评分计算核心实现
└── test_scoring_formula.py       # 单元测试
```

**用途**：竞赛评分规则的Python实现

### 15. **rosetta_fd.netlist.edn/** - EDN格式网表集合

```
rosetta_fd.netlist.edn/
├── (500+个.edn文件)
├── addsub_*.edn
├── alignment_*.edn
├── carry_chain_*.edn (100+个参数化变体)
├── compare_*.edn
├── dsp48e*_wrapper_*.edn
├── fix_mult_*.edn
├── floating_point_v7_1_15_*.edn
├── flt_*.edn
├── fp_cmp_*.edn
├── lead_zero_encode_*.edn
├── renorm_and_round_logic_*.edn
├── xbip_pipe_v3_0_6_viv_*.edn (100+个参数化变体)
└── zero_det_sel_*.edn
```

**用途**：rosetta_fd基准的EDN格式细粒度网表，用于路由器输入和验证

### 16. **src/** - Java源代码

```
src/
└── com/
    └── xilinx/
        └── ...（Java项目源文件）
```

**用途**：主项目的Java源代码

### 17. **wirelength_analyzer/** - 线长分析工具

```
wirelength_analyzer/
├── __init__.py
├── wa.py                        # 线长分析主程序
├── xcvup_device_data.py         # Vivado设备数据
├── Makefile
├── README.md
└── test/                        # 测试文件
    ├── __init__.py
    ├── test_wa.py              # 单元测试
    ├── parse_vivado_route_tree.py   # 解析Vivado路由树
    └── find_vivado_critical_path_in_wirelength_graph.py
```

**用途**：分析和验证布线的线长和关键路径

### 18. **基准测试网表文件**

#### 逻辑网表（.netlist）- 13个基准：

| 基准名 | 文件 | 描述 |
|--------|------|------|
| BOOM Medium Portable Buffer | `boom_med_pb.netlist` | Berkeley Out-of-Order Machine |
| BOOM SoC | `boom_soc.netlist` | BOOM完整系统 |
| CoreScore 500 Portable Buffer | `corescore_500_pb.netlist` | CoreScore性能指标 |
| CoreScore 500 | `corescore_500.netlist` | CoreScore基础版本 |
| Corundum 25G | `corundum_25g.netlist` | 25Gbps网络I/O |
| FINN RadioML | `finn_radioml.netlist` | FINN机器学习加速 |
| ISPD16 Example 2 | `ispd16_example2.netlist` | ISPD竞赛示例 |
| KOIOS DLA-like Large | `koios_dla_like_large.netlist` | 深度学习加速器 |
| LogicNets JSCL | `logicnets_jscl.netlist` | 逻辑网络电路 |
| MLCAD D181 | `mlcad_d181_lefttwo3rds.netlist` | MLCAD竞赛设计 |
| Rosetta FD | `rosetta_fd.netlist` | Rosetta浮点设计 |
| VTR LU64PEENG | `vtr_lu64peeng.netlist` | VTR基准 |
| VTR MCML | `vtr_mcml.netlist` | VTR蒙特卡洛仿真 |

#### 物理网表（_unrouted.phys） - 对应13个基准：

每个逻辑网表对应一个未路由的物理网表，后缀为 `_unrouted.phys`

例如：`boom_med_pb_unrouted.phys`, `boom_soc_unrouted.phys` 等

---

## 关键组件说明

### 编程语言分布

| 语言 | 用途 | 主要目录 |
|------|------|---------|
| **Java** | FPGA设计框架、主项目 | `src/`, `RapidWright/src/` |
| **C++** | 高性能路由器 | `routers/etroute/src/` |
| **Python** | 脚本、工具、测试 | `wirelength_analyzer/`, `scoring_formula/`, `networkx-proof-of-concept-router/` |
| **XML/EDN** | 网表数据 | `rosetta_fd.netlist.edn/`, `.netlist`, `.phys` |
| **TCL** | FPGA脚本自动化 | `RapidWright/tcl/` |

### 构建系统

| 工具 | 用途 | 配置文件 |
|------|------|---------|
| **Gradle** | Java项目构建 | `build.gradle`, `settings.gradle` |
| **CMake** | C++项目构建 | `routers/etroute/CMakeLists.txt` |
| **Make** | 项目构建管理 | `Makefile`, `wirelength_analyzer/Makefile` |
| **Python** | Python包管理 | `RapidWright/python/setup.py` |

### 容器化（Docker）

项目支持两种路由器的容器化：
- `rwroute_container.def` - 用于容器构建的定义文件
- `nxroute-poc_container.def` - NetworkX PoC路由器容器

---

## 文件统计总结

```
总计：
  - 文件数：664+
  - 目录数：74+
  
主要文件类型：
  - EDN文件：500+（网表数据）
  - 逻辑网表：13个（.netlist）
  - 物理网表：13个（.phys）
  - Java源文件：数百个（.java）
  - Python脚本：20+（.py）
  - 文档：30+（.md, .html, .pdf）
  - 依赖JAR：40+（RapidWright/jars/）
```

---

## 项目结构特点

### 1. **多层工具栈**
- 上层：高级Python脚本和工具
- 中层：Java FPGA框架（RapidWright）
- 下层：高性能C++ EDA内核

### 2. **标准化格式**
- 采用开放的FPGA Interchange格式
- 支持Cap'n Proto高效序列化
- EDN格式用于细粒度网表

### 3. **完整的开发环境**
- 包含参考实现（NetworkX PoC）
- 完整的评分和验证工具
- 丰富的基准测试集合（13个）

### 4. **学术研究友好**
- 公开的API和数据格式
- 详尽的文档和示例
- 支持容器化部署

---

## 快速导航

| 需求 | 目录 |
|------|------|
| 开始使用 | `docs/start.md` |
| 运行路由器 | `routers/`, `final_submission/` |
| 学习FPGA工具 | `RapidWright/README.md` |
| 理解格式 | `fpga-interchange-schema/docs/` |
| 评估结果 | `scoring_formula/`, `wirelength_analyzer/` |
| 测试基准 | `rosetta_fd.netlist.edn/`, `.netlist`, `.phys` 文件 |

---

*此文档基于2026年1月20日的项目结构分析生成*
