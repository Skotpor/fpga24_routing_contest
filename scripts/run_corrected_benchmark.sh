#!/usr/bin/env bash
###############################################################################
# run_corrected_benchmark.sh — 修正版完整基准测试
#
# 修正内容:
#   1. ETRoute total_pops/total_pushes 现在是全迭代累计（代码已修复）
#   2. RWRoute 新增 [rwroute] total_pushes=X total_pops=Y total_iterations=Z
#      机器可读行，无需依赖 verbose 模式
#   3. CSV 列顺序修正: converged 不再错位
#   4. 6个核心指标语义完全一致:
#        pushes:    两个路由器都是 queue.add/push 的精确次数（全迭代累计）
#        pops:      两个路由器都是 queue.poll/pop 的精确次数（全迭代累计）
#        core_time: 两个路由器都是核心布线环节的累计时间（全迭代累计）
#        total_wl:  两个路由器都用相同的 PIP 节点距离计算
#        cp_wl:     两个路由器都通过 wa.py 计算关键路径线长
#        iters:     两个路由器都是 pathfinder 迭代总次数
#
# 用法:
#   sudo bash scripts/run_corrected_benchmark.sh [N_RUNS]
###############################################################################
set -euo pipefail

###############################################################################
# 配置
###############################################################################
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEVICE="xcvu3p.device"
N_RUNS="${1:-5}"
BIND_CORE=4

EXPERIMENTS="/media/lyz/DataDisk/FPGA24_base/experiments/corrected_baseline"

ET_DIR="$EXPERIMENTS/etroute"
RW_DIR="$EXPERIMENTS/rwroute"
RWGRAPH_DIR="$EXPERIMENTS/rwgraph"
RAW_CSV="$EXPERIMENTS/benchmark_raw.csv"
SUMMARY_CSV="$EXPERIMENTS/benchmark_summary.csv"
FAIR_LOG="$EXPERIMENTS/fairness.log"

# ETRoute Release 构建
ETROUTE="$ROOT/routers/etroute/build-release/etroute"

# Java classpath
JAVA_CP="$ROOT/java-classpath-main.txt"
if [[ -f "$JAVA_CP" ]]; then
  JAVA_CP=$(cat "$JAVA_CP")
else
  JAVA_CP="$(find "$ROOT" -name 'build' -type d -path '*/java/build')/classes/java/main:$(cat "$ROOT/java-classpath.txt" 2>/dev/null || echo '')"
fi
JAVA_OPTS="-Xmx16g -Xms4g"

# CPU 绑定
RUN_PREFIX=""
if [[ -n "$BIND_CORE" ]]; then
  RUN_PREFIX="taskset -c $BIND_CORE"
fi

# 需要 sudo 来 drop caches 和锁频
NEED_SUDO=true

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

COOLDOWN_SEC=5

###############################################################################
# 辅助函数
###############################################################################

drop_caches() {
  if $NEED_SUDO; then
    sync
    echo 3 > /proc/sys/vm/drop_caches 2>/dev/null || true
  fi
}

cooldown_wait() {
  sleep "$COOLDOWN_SEC"
}

lock_cpu_freq() {
  if $NEED_SUDO; then
    echo "  [CPU] 锁定 CPU 频率 ..."
    for cpu_dir in /sys/devices/system/cpu/cpu*/cpufreq; do
      echo "performance" > "$cpu_dir/scaling_governor" 2>/dev/null || true
    done
    # 禁用 turbo boost
    if [[ -f /sys/devices/system/cpu/intel_pstate/no_turbo ]]; then
      echo 1 > /sys/devices/system/cpu/intel_pstate/no_turbo 2>/dev/null || true
    fi
    echo "  [CPU] governor=performance, turbo=disabled"
  fi
}

log_env() {
  local tag="$1"
  {
    echo "[$tag] $(date '+%H:%M:%S') temp=$(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo '?')m°C"
  } >> "$FAIR_LOG"
}

###############################################################################
# 提取函数 — 修正版
###############################################################################

extract_rwroute_stats() {
  local log="$1"
  local core_time astar_time pushes pops iters total_wl converged

  core_time=$(grep -oP 'core_total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  astar_time=$(grep -oP 'astar_total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")

  # 使用新的机器可读行 [rwroute] total_pushes=X total_pops=Y total_iterations=Z
  pushes=$(grep -oP '\[rwroute\] total_pushes=\K[0-9]+' "$log" | tail -1 || echo "0")
  pops=$(grep -oP '\[rwroute\].*total_pops=\K[0-9]+' "$log" | tail -1 || echo "0")
  iters=$(grep -oP '\[rwroute\].*total_iterations=\K[0-9]+' "$log" | tail -1 || echo "0")

  # 回退：如果新格式不存在，尝试旧的 verbose 格式
  if [[ "$pushes" == "0" ]]; then
    pushes=$(grep -oP 'Nodes pushed:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  fi
  if [[ "$pops" == "0" ]]; then
    pops=$(grep -oP 'Nodes popped:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  fi
  if [[ "$iters" == "0" ]]; then
    iters=$(grep -oP 'Num iterations:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  fi

  total_wl=$(grep -oP 'Total wirelength:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")

  if grep -q "Routing Successful" "$log" 2>/dev/null; then converged=1; else converged=0; fi

  # 返回格式: core_time,astar_time,pushes,pops,iters,total_wl,converged
  echo "$core_time,$astar_time,$pushes,$pops,$iters,$total_wl,$converged"
}

extract_etroute_stats() {
  local log="$1"
  local core_time astar_time pushes pops iters total_wl converged

  core_time=$(grep -oP 'pf-core total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  astar_time=$(grep -oP 'pf-astar total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  pushes=$(grep -oP 'total_pushes=\K[0-9]+' "$log" | tail -1 || echo "0")
  pops=$(grep -oP 'total_pops=\K[0-9]+' "$log" | tail -1 || echo "0")
  iters=$(grep -oP 'iters=\K[0-9]+' "$log" | tail -1 || echo "0")
  total_wl=$(grep -oP 'Total wirelength: \K[0-9]+' "$log" | tail -1 || echo "0")

  if grep -oP 'converged=\K[0-9]+' "$log" | tail -1 | grep -q '^1$'; then converged=1; else converged=0; fi

  echo "$core_time,$astar_time,$pushes,$pops,$iters,$total_wl,$converged"
}

extract_wa_wl() {
  local phys="$1" mode="$2"
  python3 "$ROOT/wirelength_analyzer/wa.py" "$phys" --mode "$mode" -v 0 2>/dev/null \
    | grep -oP 'Wirelength: \K[0-9]+' | tail -1 || echo "0"
}

###############################################################################
# 初始化
###############################################################################

mkdir -p "$ET_DIR" "$RW_DIR" "$RWGRAPH_DIR"

# 修正的 CSV 表头: converged 在最后
echo "circuit,router,run,core_time_sec,astar_time_sec,total_pushes,total_pops,iterations,total_wirelength,critical_path_wl,lsn_wl,converged" > "$RAW_CSV"

# 公平性日志
{
  echo "=== Corrected Benchmark Fairness Config ==="
  echo "date: $(date '+%Y-%m-%d %H:%M:%S')"
  echo "n_runs: $N_RUNS"
  echo "bind_core: ${BIND_CORE:-none}"
  echo "cooldown: ${COOLDOWN_SEC}s"
  echo "sudo: $NEED_SUDO"
  echo "cpu: $(grep 'model name' /proc/cpuinfo | head -1 | sed 's/.*: //')"
  echo "kernel: $(uname -r)"
  echo "taskset: ${RUN_PREFIX:-none}"
  echo ""
  echo "修正内容:"
  echo "  - ETRoute pops/pushes: 全迭代累计（修复了只统计最后一次迭代的bug）"
  echo "  - ETRoute alt-source retry: pops/pushes 累加两次尝试的工作量"
  echo "  - RWRoute pushes/iters: 通过新增 [rwroute] 机器可读行获取（修复了verbose-only的bug）"
  echo "  - CSV 列顺序: 修正 converged 错位问题"
  echo ""
} | tee "$FAIR_LOG"

lock_cpu_freq
echo ""

###############################################################################
# 运行函数
###############################################################################

run_rwroute_once() {
  local circ="$1" run_id="$2" unrouted="$3" rwgraph_bin="$4" rwgraph_conns="$5"
  local phys="$RW_DIR/${circ}_rwroute_run${run_id}.phys"
  local log="$RW_DIR/${circ}_rwroute_run${run_id}.log"

  log_env "RW-run${run_id}-pre"
  drop_caches
  cooldown_wait

  if [[ -n "$RUN_PREFIX" ]]; then
    $RUN_PREFIX java $JAVA_OPTS -cp "$JAVA_CP" \
      com.xilinx.fpga24_routing_contest.PartialRouterPhysNetlist \
      "$unrouted" "$phys" \
      2>&1 | tee "$log" | tail -3
  else
    java $JAVA_OPTS -cp "$JAVA_CP" \
      com.xilinx.fpga24_routing_contest.PartialRouterPhysNetlist \
      "$unrouted" "$phys" \
      2>&1 | tee "$log" | tail -3
  fi

  log_env "RW-run${run_id}-post"

  local stats
  stats=$(extract_rwroute_stats "$log")

  local cp_wl=0 lsn_wl=0
  if [[ "$run_id" -eq 1 ]]; then
    cp_wl=$(extract_wa_wl "$phys" "cp")
    lsn_wl=$(extract_wa_wl "$phys" "lsn")
    echo "    [WA] RWRoute CP_WL=$cp_wl  LSN_WL=$lsn_wl"
    echo "$cp_wl" > "$RW_DIR/${circ}_rwroute_cpwl.txt"
    echo "$lsn_wl" > "$RW_DIR/${circ}_rwroute_lsnwl.txt"
  else
    cp_wl=$(cat "$RW_DIR/${circ}_rwroute_cpwl.txt" 2>/dev/null || echo "0")
    lsn_wl=$(cat "$RW_DIR/${circ}_rwroute_lsnwl.txt" 2>/dev/null || echo "0")
  fi

  # 修正的 CSV 行: stats=core,astar,pushes,pops,iters,total_wl,converged
  # 拆分 stats 并重组: ...,total_wl,cp_wl,lsn_wl,converged
  local core_time astar_time pushes pops iters total_wl converged
  IFS=',' read -r core_time astar_time pushes pops iters total_wl converged <<< "$stats"
  echo "$circ,rwroute,$run_id,$core_time,$astar_time,$pushes,$pops,$iters,$total_wl,$cp_wl,$lsn_wl,$converged" >> "$RAW_CSV"
}

run_etroute_once() {
  local circ="$1" run_id="$2" unrouted="$3" rwgraph_bin="$4" rwgraph_conns="$5"
  local route_csv="$ET_DIR/${circ}_route_out_run${run_id}.csv"
  local log="$ET_DIR/${circ}_etroute_run${run_id}.log"
  local phys_copy="$ET_DIR/${circ}_etroute_copy_run${run_id}.phys"

  log_env "ET-run${run_id}-pre"
  drop_caches
  cooldown_wait

  if [[ -n "$RUN_PREFIX" ]]; then
    $RUN_PREFIX "$ETROUTE" \
      --device "$ROOT/$DEVICE" \
      --in "$unrouted" \
      --out "$phys_copy" \
      --pathfinder 1 \
      --stats 1 \
      --pf-rwgraph "$rwgraph_bin" \
      --pf-rwgraph-conns "$rwgraph_conns" \
      --pf-route-out "$route_csv" \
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
      2>&1 | tee "$log" | tail -3
  else
    "$ETROUTE" \
      --device "$ROOT/$DEVICE" \
      --in "$unrouted" \
      --out "$phys_copy" \
      --pathfinder 1 \
      --stats 1 \
      --pf-rwgraph "$rwgraph_bin" \
      --pf-rwgraph-conns "$rwgraph_conns" \
      --pf-route-out "$route_csv" \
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
      2>&1 | tee "$log" | tail -3
  fi

  log_env "ET-run${run_id}-post"

  local stats
  stats=$(extract_etroute_stats "$log")

  local cp_wl=0 lsn_wl=0
  if [[ "$run_id" -eq 1 ]]; then
    local imported_phys="$ET_DIR/${circ}_etroute_imported.phys"
    echo "    [IMPORT] 导入 ETRoute 路由 -> .phys ..."
    java $JAVA_OPTS -cp "$JAVA_CP" \
      com.xilinx.fpga24_routing_contest.ImportETRoute \
      "$unrouted" "$route_csv" "$imported_phys" \
      2>&1 | tee "$ET_DIR/${circ}_import.log" | tail -2

    cp_wl=$(extract_wa_wl "$imported_phys" "cp")
    lsn_wl=$(extract_wa_wl "$imported_phys" "lsn")
    echo "    [WA] ETRoute CP_WL=$cp_wl  LSN_WL=$lsn_wl"
    echo "$cp_wl" > "$ET_DIR/${circ}_etroute_cpwl.txt"
    echo "$lsn_wl" > "$ET_DIR/${circ}_etroute_lsnwl.txt"
  else
    cp_wl=$(cat "$ET_DIR/${circ}_etroute_cpwl.txt" 2>/dev/null || echo "0")
    lsn_wl=$(cat "$ET_DIR/${circ}_etroute_lsnwl.txt" 2>/dev/null || echo "0")
  fi

  # 修正的 CSV 行: 拆分 stats 并重组
  local core_time astar_time pushes pops iters total_wl converged
  IFS=',' read -r core_time astar_time pushes pops iters total_wl converged <<< "$stats"
  echo "$circ,etroute,$run_id,$core_time,$astar_time,$pushes,$pops,$iters,$total_wl,$cp_wl,$lsn_wl,$converged" >> "$RAW_CSV"
}

###############################################################################
# 主循环
###############################################################################
TOTAL=${#CIRCUITS[@]}
IDX=0
START_TIME=$(date +%s)

for CIRC in "${CIRCUITS[@]}"; do
  IDX=$((IDX + 1))
  echo ""
  echo "======================================================================"
  echo "  [$IDX/$TOTAL] 电路: $CIRC  (${N_RUNS} 次运行)"
  echo "======================================================================"

  UNROUTED="$ROOT/${CIRC}_unrouted.phys"
  if [[ ! -f "$UNROUTED" ]]; then
    echo "  [SKIP] 未找到 ${CIRC}_unrouted.phys"
    continue
  fi

  # 生成 rwgraph（复用已有的）
  RWGRAPH_BIN="$RWGRAPH_DIR/rwgraph_${CIRC}.bin"
  RWGRAPH_CONNS="$RWGRAPH_DIR/rwgraph_${CIRC}_conns.csv"

  # 尝试复用旧的 rwgraph
  OLD_RWGRAPH="/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline/rwgraph"
  if [[ ! -f "$RWGRAPH_BIN" && -f "$OLD_RWGRAPH/rwgraph_${CIRC}.bin" ]]; then
    echo "  [RWGRAPH] 复用已有 rwgraph ..."
    cp "$OLD_RWGRAPH/rwgraph_${CIRC}.bin" "$RWGRAPH_BIN"
    cp "$OLD_RWGRAPH/rwgraph_${CIRC}_conns.csv" "$RWGRAPH_CONNS"
  fi

  if [[ ! -f "$RWGRAPH_BIN" || ! -f "$RWGRAPH_CONNS" ]]; then
    echo "  [RWGRAPH] 生成中 ..."
    java $JAVA_OPTS -cp "$JAVA_CP" \
      com.xilinx.fpga24_routing_contest.ExportRWGraph \
      "$UNROUTED" "$RWGRAPH_BIN" \
      --dumpConnections "$RWGRAPH_CONNS" \
      2>&1 | tee "$RWGRAPH_DIR/rwgraph_${CIRC}.log" | tail -3
  else
    echo "  [RWGRAPH] 已存在"
  fi

  # 交替运行: RW1 -> ET1 -> RW2 -> ET2 -> ...
  for R in $(seq 1 "$N_RUNS"); do
    echo ""
    echo "  ------ 第 ${R}/${N_RUNS} 次运行 ------"

    echo "  [RWROUTE] run $R ..."
    run_rwroute_once "$CIRC" "$R" "$UNROUTED" "$RWGRAPH_BIN" "$RWGRAPH_CONNS"

    echo "  [ETROUTE] run $R ..."
    run_etroute_once "$CIRC" "$R" "$UNROUTED" "$RWGRAPH_BIN" "$RWGRAPH_CONNS"

    echo "  [run $R] done"
  done

  echo ""
  echo "  [$IDX/$TOTAL] $CIRC - all ${N_RUNS} runs complete"
done

###############################################################################
# 完成
###############################################################################
END_TIME=$(date +%s)
ELAPSED=$(( END_TIME - START_TIME ))
ELAPSED_MIN=$(( ELAPSED / 60 ))
ELAPSED_SEC=$(( ELAPSED % 60 ))

echo ""
echo "======================================================================"
echo "  全部完成！总耗时: ${ELAPSED_MIN}m${ELAPSED_SEC}s"
echo ""
echo "  原始数据:   $RAW_CSV"
echo "  公平性日志: $FAIR_LOG"
echo "  ETRoute:    $ET_DIR/"
echo "  RWRoute:    $RW_DIR/"
echo ""
echo "  运行对比: python3 scripts/compare_6metrics.py"
echo "======================================================================"
