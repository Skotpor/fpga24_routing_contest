#!/usr/bin/env bash
#
# 全量性能对比 Benchmark：ETRoute vs RWRoute（13 个电路）
# 用法：bash scripts/run_full_benchmark.sh
# 可从任意目录运行：
#   bash /media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest/scripts/run_full_benchmark.sh
#
set -euo pipefail

###############################################################################
# 路径配置
###############################################################################
ROOT="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
EXPERIMENTS="/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline"
ET_DIR="$EXPERIMENTS/etroute"
RW_DIR="$EXPERIMENTS/rwroute"
RWGRAPH_DIR="$EXPERIMENTS/rwgraph"
CSV_FILE="$EXPERIMENTS/benchmark_results.csv"
DEVICE="xcvu3p.device"

# Java classpath - RapidWright/bin 和 build/classes/java/main 放在最前面覆盖 JAR
JAVA_CP="$ROOT/RapidWright/bin:$ROOT/build/classes/java/main:$(cat "$ROOT/java-classpath.txt")"
JAVA_OPTS="-Xms14g -Xmx14g"

# ETRoute release 可执行文件
ETROUTE="$ROOT/routers/etroute/build-release/etroute"

# 13 个电路
CIRCUITS=(
  logicnets_jscl
  ispd16_example2
  boom_med_pb
  corescore_500_pb
  corescore_500
  finn_radioml
  corundum_25g
  mlcad_d181_lefttwo3rds
  rosetta_fd
  vtr_lu64peeng
  vtr_mcml
  koios_dla_like_large
  boom_soc
)

###############################################################################
# 预检查
###############################################################################
echo "======================================================================"
echo "  全量 Benchmark: ETRoute vs RWRoute — 13 电路"
echo "======================================================================"

cd "$ROOT"

# 确保 ETRoute release 已编译
if [[ ! -x "$ETROUTE" ]]; then
  echo "[BUILD] 编译 ETRoute Release 版本 ..."
  pushd "$ROOT/routers/etroute" >/dev/null
  cmake -B build-release -S . -DCMAKE_BUILD_TYPE=Release
  cmake --build build-release --config Release -j"$(nproc)"
  popd >/dev/null
fi
echo "[OK] ETRoute: $ETROUTE"

# 确保 Java 已编译
echo "[BUILD] 编译 Java (RapidWright + ImportETRoute) ..."
"$ROOT/gradlew" -q :RapidWright:compileJava compileJava 2>/dev/null || true
echo "[OK] Java 编译完成"

# 创建输出目录
mkdir -p "$ET_DIR" "$RW_DIR" "$RWGRAPH_DIR"

# 写 CSV 表头
echo "circuit,router,core_time_sec,astar_time_sec,total_pushes,total_pops,iterations,total_wirelength,critical_path_wl,lsn_wl,converged" > "$CSV_FILE"

###############################################################################
# 辅助函数
###############################################################################

# 从 RWRoute 日志提取数据
extract_rwroute_stats() {
  local log="$1"
  local core_time astar_time pushes pops iters total_wl converged

  core_time=$(grep -oP 'core_total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  astar_time=$(grep -oP 'astar_total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  pushes=$(grep -oP 'Nodes pushed:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  pops=$(grep -oP 'Nodes popped:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  iters=$(grep -oP 'Num iterations:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  total_wl=$(grep -oP 'Total wirelength:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")

  if grep -q "Routing Successful" "$log" 2>/dev/null; then
    converged=1
  else
    converged=0
  fi

  echo "$core_time,$astar_time,$pushes,$pops,$iters,$total_wl,$converged"
}

# 从 ETRoute 日志提取数据
extract_etroute_stats() {
  local log="$1"
  local core_time astar_time pushes pops iters total_wl converged

  core_time=$(grep -oP 'pf-core total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  astar_time=$(grep -oP 'pf-astar total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  pushes=$(grep -oP 'total_pushes=\K[0-9]+' "$log" | tail -1 || echo "0")
  pops=$(grep -oP 'total_pops=\K[0-9]+' "$log" | tail -1 || echo "0")
  iters=$(grep -oP 'iters=\K[0-9]+' "$log" | tail -1 || echo "0")
  total_wl=$(grep -oP 'Total wirelength: \K[0-9]+' "$log" | tail -1 || echo "0")

  if grep -oP 'converged=\K[0-9]+' "$log" | tail -1 | grep -q '^1$'; then
    converged=1
  else
    converged=0
  fi

  echo "$core_time,$astar_time,$pushes,$pops,$iters,$total_wl,$converged"
}

# 用 wa.py 提取关键路径线长
extract_wa_wl() {
  local phys="$1"
  local mode="$2"  # "cp" 或 "lsn"
  python3 "$ROOT/wirelength_analyzer/wa.py" "$phys" --mode "$mode" -v 0 2>/dev/null \
    | grep -oP 'Wirelength: \K[0-9]+' | tail -1 || echo "0"
}

###############################################################################
# 主循环
###############################################################################
TOTAL=${#CIRCUITS[@]}
IDX=0

for CIRC in "${CIRCUITS[@]}"; do
  IDX=$((IDX + 1))
  echo ""
  echo "======================================================================"
  echo "  [$IDX/$TOTAL] 电路: $CIRC"
  echo "======================================================================"

  UNROUTED="$ROOT/${CIRC}_unrouted.phys"
  if [[ ! -f "$UNROUTED" ]]; then
    echo "[SKIP] 未找到 ${CIRC}_unrouted.phys，跳过"
    continue
  fi

  ##########################################################################
  # 1. 生成 rwgraph（如果缺失）
  ##########################################################################
  RWGRAPH_BIN="$RWGRAPH_DIR/rwgraph_${CIRC}.bin"
  RWGRAPH_CONNS="$RWGRAPH_DIR/rwgraph_${CIRC}_conns.csv"

  if [[ ! -f "$RWGRAPH_BIN" || ! -f "$RWGRAPH_CONNS" ]]; then
    echo "  [RWGRAPH] 生成 rwgraph ..."
    java $JAVA_OPTS -cp "$JAVA_CP" \
      com.xilinx.fpga24_routing_contest.ExportRWGraph \
      "$UNROUTED" "$RWGRAPH_BIN" \
      --dumpConnections "$RWGRAPH_CONNS" \
      2>&1 | tee "$RWGRAPH_DIR/rwgraph_${CIRC}.log" | tail -3
    echo "  [RWGRAPH] 完成"
  else
    echo "  [RWGRAPH] 已存在，跳过"
  fi

  ##########################################################################
  # 2. 运行 RWRoute
  ##########################################################################
  RW_PHYS="$RW_DIR/${CIRC}_rwroute.phys"
  RW_LOG="$RW_DIR/${CIRC}_rwroute.log"

  echo "  [RWROUTE] 运行中 ..."
  java $JAVA_OPTS -cp "$JAVA_CP" \
    com.xilinx.fpga24_routing_contest.PartialRouterPhysNetlist \
    "$UNROUTED" "$RW_PHYS" \
    2>&1 | tee "$RW_LOG" | tail -5
  echo "  [RWROUTE] 完成"

  # 提取 RWRoute 统计
  RW_STATS=$(extract_rwroute_stats "$RW_LOG")

  # 运行 wa.py 获取关键路径线长
  echo "  [RWROUTE] wa.py 计算关键路径线长 ..."
  RW_CP_WL=$(extract_wa_wl "$RW_PHYS" "cp")
  RW_LSN_WL=$(extract_wa_wl "$RW_PHYS" "lsn")
  echo "  [RWROUTE] CP_WL=$RW_CP_WL  LSN_WL=$RW_LSN_WL"

  echo "$CIRC,rwroute,$RW_STATS,$RW_CP_WL,$RW_LSN_WL" >> "$CSV_FILE"

  ##########################################################################
  # 3. 运行 ETRoute
  ##########################################################################
  ET_ROUTE_CSV="$ET_DIR/${CIRC}_route_out.csv"
  ET_LOG="$ET_DIR/${CIRC}_etroute.log"
  ET_PHYS_COPY="$ET_DIR/${CIRC}_etroute_copy.phys"

  echo "  [ETROUTE] 运行中 ..."
  "$ETROUTE" \
    --device "$ROOT/$DEVICE" \
    --in "$UNROUTED" \
    --out "$ET_PHYS_COPY" \
    --pathfinder 1 \
    --stats 1 \
    --pf-rwgraph "$RWGRAPH_BIN" \
    --pf-rwgraph-conns "$RWGRAPH_CONNS" \
    --pf-route-out "$ET_ROUTE_CSV" \
    --pf-max-iters 150 \
    --pf-initial-pres-fac 0.5 \
    --pf-pres-mult 2 \
    --pf-hist-fac 1 \
    --pf-wirelength-weight 0.8 \
    --pf-bias-weight 1 \
    --pf-use-uturn-nodes 1 \
    --pf-fix-bounding-box 1 \
    --pf-lut-pin-swap 1 \
    --pf-filter-local-access 1 \
    2>&1 | tee "$ET_LOG" | tail -5
  echo "  [ETROUTE] 完成"

  # 提取 ETRoute 统计
  ET_STATS=$(extract_etroute_stats "$ET_LOG")

  # 用 ImportETRoute 将路由导入为 .phys，再用 wa.py 计算关键路径线长
  ET_IMPORTED_PHYS="$ET_DIR/${CIRC}_etroute_imported.phys"
  echo "  [IMPORT]  导入 ETRoute 路由结果到 .phys ..."
  java $JAVA_OPTS -cp "$JAVA_CP" \
    com.xilinx.fpga24_routing_contest.ImportETRoute \
    "$UNROUTED" "$ET_ROUTE_CSV" "$ET_IMPORTED_PHYS" \
    2>&1 | tee "$ET_DIR/${CIRC}_import.log" | tail -3
  echo "  [IMPORT]  完成"

  echo "  [ETROUTE] wa.py 计算关键路径线长 ..."
  ET_CP_WL=$(extract_wa_wl "$ET_IMPORTED_PHYS" "cp")
  ET_LSN_WL=$(extract_wa_wl "$ET_IMPORTED_PHYS" "lsn")
  echo "  [ETROUTE] CP_WL=$ET_CP_WL  LSN_WL=$ET_LSN_WL"

  echo "$CIRC,etroute,$ET_STATS,$ET_CP_WL,$ET_LSN_WL" >> "$CSV_FILE"

  echo "  [$IDX/$TOTAL] $CIRC 完成 ✓"
done

echo ""
echo "======================================================================"
echo "  全部完成！结果保存在:"
echo "    CSV:     $CSV_FILE"
echo "    ETRoute: $ET_DIR/"
echo "    RWRoute: $RW_DIR/"
echo "======================================================================"
echo ""
echo "--- 结果预览 ---"
column -t -s',' "$CSV_FILE" | head -30
