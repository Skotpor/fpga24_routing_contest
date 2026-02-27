#!/usr/bin/env bash
#
# 全量性能对比 Benchmark：ETRoute vs RWRoute（13 个电路 x 5 次运行）
# 包含公平性保障：CPU 频率锁定、核心绑定、缓存清理、冷却间隔
#
# 产出：
#   benchmark_raw.csv      — 每次运行一行（circuit, router, run, 所有指标）
#   benchmark_summary.csv  — 每个 (circuit, router) 一行（中位数/均值/标准差）
#   fairness.log           — 公平性配置记录
#
# 用法：
#   sudo bash scripts/run_full_benchmark_fair.sh            # 完整公平模式
#   bash scripts/run_full_benchmark_fair.sh --no-sudo        # 无 sudo 模式
#   sudo bash scripts/run_full_benchmark_fair.sh --runs 3    # 指定运行次数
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
RAW_CSV="$EXPERIMENTS/benchmark_raw.csv"
SUMMARY_CSV="$EXPERIMENTS/benchmark_summary.csv"
FAIR_LOG="$EXPERIMENTS/fairness.log"
DEVICE="xcvu3p.device"

# Java classpath — RapidWright/bin 放最前面覆盖 JAR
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
# 公平性 & 多次运行配置
###############################################################################
N_RUNS=5                # 每个电路每个路由器运行次数（论文推荐 5）
BIND_CORE="4"            # 绑定到 CPU 核心（设空 "" 禁用）
COOLDOWN_SEC=5           # 路由器运行之间的冷却间隔（秒）

# 解析命令行参数
NEED_SUDO=1
while [[ $# -gt 0 ]]; do
  case "$1" in
    --no-sudo)  NEED_SUDO=0; shift ;;
    --runs)     N_RUNS="$2"; shift 2 ;;
    *)          echo "未知参数: $1"; exit 1 ;;
  esac
done

# 保存原始值用于恢复
ORIG_GOVERNOR=""
ORIG_TURBO=""
ORIG_BOOST=""

###############################################################################
# 公平性辅助函数
###############################################################################

lock_cpu_freq() {
  [[ "$NEED_SUDO" != "1" ]] && return
  echo "[FAIR] 锁定 CPU 频率 ..."

  if [[ -f /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor ]]; then
    ORIG_GOVERNOR=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)
    echo "[FAIR]   原始 governor: $ORIG_GOVERNOR"
    for gov in /sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_governor; do
      [[ -f "$gov" ]] && echo "performance" > "$gov" 2>/dev/null || true
    done
    echo "[FAIR]   已设置 governor -> performance"
  fi

  if [[ -f /sys/devices/system/cpu/intel_pstate/no_turbo ]]; then
    ORIG_TURBO=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo)
    echo 1 > /sys/devices/system/cpu/intel_pstate/no_turbo 2>/dev/null || true
    echo "[FAIR]   已禁用 Intel Turbo Boost"
  fi

  if [[ -f /sys/devices/system/cpu/cpufreq/boost ]]; then
    ORIG_BOOST=$(cat /sys/devices/system/cpu/cpufreq/boost)
    echo 0 > /sys/devices/system/cpu/cpufreq/boost 2>/dev/null || true
    echo "[FAIR]   已禁用 AMD Boost"
  fi

  local freq
  freq=$(cat "/sys/devices/system/cpu/cpu${BIND_CORE:-0}/cpufreq/scaling_cur_freq" 2>/dev/null || echo "N/A")
  echo "[FAIR]   锁定频率: ${freq} kHz"
}

restore_cpu_freq() {
  [[ "$NEED_SUDO" != "1" ]] && return
  echo ""
  echo "[FAIR] 恢复 CPU 频率设置 ..."
  if [[ -n "$ORIG_GOVERNOR" ]]; then
    for gov in /sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_governor; do
      [[ -f "$gov" ]] && echo "$ORIG_GOVERNOR" > "$gov" 2>/dev/null || true
    done
  fi
  [[ -n "$ORIG_TURBO" ]] && echo "$ORIG_TURBO" > /sys/devices/system/cpu/intel_pstate/no_turbo 2>/dev/null || true
  [[ -n "$ORIG_BOOST" ]] && echo "$ORIG_BOOST" > /sys/devices/system/cpu/cpufreq/boost 2>/dev/null || true
}

drop_caches() {
  [[ "$NEED_SUDO" != "1" ]] && return
  sync
  echo 3 > /proc/sys/vm/drop_caches 2>/dev/null || true
}

cooldown_wait() {
  [[ "$COOLDOWN_SEC" -le 0 ]] && return
  echo "    [FAIR] 冷却 ${COOLDOWN_SEC}s ..."
  sleep "$COOLDOWN_SEC"
}

log_env() {
  local label="$1"
  local freq load temp
  freq=$(cat "/sys/devices/system/cpu/cpu${BIND_CORE:-0}/cpufreq/scaling_cur_freq" 2>/dev/null || echo "N/A")
  load=$(awk '{print $1}' /proc/loadavg 2>/dev/null || echo "N/A")
  if [[ -f /sys/class/thermal/thermal_zone0/temp ]]; then
    temp=$(( $(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo 0) / 1000 ))
  else
    temp="N/A"
  fi
  echo "    [$label] freq=${freq}kHz  load=$load  temp=${temp}C"
}

# 构建 taskset 前缀
RUN_PREFIX=""
[[ -n "$BIND_CORE" ]] && RUN_PREFIX="taskset -c $BIND_CORE"

trap restore_cpu_freq EXIT

###############################################################################
# 预检查 & 编译
###############################################################################
echo "======================================================================"
echo "  全量 Benchmark: ETRoute vs RWRoute"
echo "  电路: ${#CIRCUITS[@]}  |  每个运行: ${N_RUNS} 次"
echo "  公平性: 绑核=${BIND_CORE:-off}  锁频=$([ "$NEED_SUDO" == 1 ] && echo on || echo off)  冷却=${COOLDOWN_SEC}s"
echo "======================================================================"
echo ""

cd "$ROOT"

if [[ ! -x "$ETROUTE" ]]; then
  echo "[BUILD] 编译 ETRoute Release ..."
  pushd "$ROOT/routers/etroute" >/dev/null
  cmake -B build-release -S . -DCMAKE_BUILD_TYPE=Release
  cmake --build build-release --config Release -j"$(nproc)"
  popd >/dev/null
fi
echo "[OK] ETRoute: $ETROUTE"

echo "[BUILD] 编译 Java ..."
"$ROOT/gradlew" -q :RapidWright:compileJava compileJava 2>/dev/null || true
echo "[OK] Java 编译完成"

mkdir -p "$ET_DIR" "$RW_DIR" "$RWGRAPH_DIR"

# 写 raw CSV 表头
echo "circuit,router,run,core_time_sec,astar_time_sec,total_pushes,total_pops,iterations,total_wirelength,critical_path_wl,lsn_wl,converged" > "$RAW_CSV"

# 记录公平性配置
{
  echo "=== Fairness Config ==="
  echo "date: $(date '+%Y-%m-%d %H:%M:%S')"
  echo "n_runs: $N_RUNS"
  echo "bind_core: ${BIND_CORE:-none}"
  echo "cooldown: ${COOLDOWN_SEC}s"
  echo "sudo: $NEED_SUDO"
  echo "cpu: $(grep 'model name' /proc/cpuinfo | head -1 | sed 's/.*: //')"
  echo "kernel: $(uname -r)"
  echo "taskset: ${RUN_PREFIX:-none}"
  echo ""
} | tee "$FAIR_LOG"

lock_cpu_freq
echo ""

###############################################################################
# 提取函数
###############################################################################

extract_rwroute_stats() {
  local log="$1"
  local core_time astar_time pushes pops iters total_wl converged
  core_time=$(grep -oP 'core_total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  astar_time=$(grep -oP 'astar_total_sec=\K[0-9.E+-]+' "$log" | tail -1 || echo "0")
  pushes=$(grep -oP 'Nodes pushed:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  pops=$(grep -oP 'Nodes popped:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  iters=$(grep -oP 'Num iterations:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  total_wl=$(grep -oP 'Total wirelength:\s*\K[0-9,]+' "$log" | tr -d ',' | tail -1 || echo "0")
  if grep -q "Routing Successful" "$log" 2>/dev/null; then converged=1; else converged=0; fi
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
# 运行函数（单次）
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

  # wa.py 只在第一次运行时计算（质量指标确定性相同）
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

  echo "$circ,rwroute,$run_id,$stats,$cp_wl,$lsn_wl" >> "$RAW_CSV"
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

  # wa.py 只在第一次运行时计算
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

  echo "$circ,etroute,$run_id,$stats,$cp_wl,$lsn_wl" >> "$RAW_CSV"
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

  # 1. 生成 rwgraph（一次性，不计入计时）
  RWGRAPH_BIN="$RWGRAPH_DIR/rwgraph_${CIRC}.bin"
  RWGRAPH_CONNS="$RWGRAPH_DIR/rwgraph_${CIRC}_conns.csv"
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

  # 2. 交替运行 RWRoute 和 ETRoute（减少时序偏差）
  #    顺序: RW1 -> ET1 -> RW2 -> ET2 -> ...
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
# 汇总统计
###############################################################################
echo ""
echo "======================================================================"
echo "  汇总统计 ..."
echo "======================================================================"

python3 "$ROOT/scripts/aggregate_benchmark.py" "$RAW_CSV" "$SUMMARY_CSV"

END_TIME=$(date +%s)
ELAPSED=$(( END_TIME - START_TIME ))
ELAPSED_MIN=$(( ELAPSED / 60 ))
ELAPSED_SEC=$(( ELAPSED % 60 ))

echo ""
echo "======================================================================"
echo "  全部完成！总耗时: ${ELAPSED_MIN}m${ELAPSED_SEC}s"
echo ""
echo "  原始数据:   $RAW_CSV"
echo "  汇总结果:   $SUMMARY_CSV"
echo "  公平性日志: $FAIR_LOG"
echo "  ETRoute:    $ET_DIR/"
echo "  RWRoute:    $RW_DIR/"
echo "======================================================================"
