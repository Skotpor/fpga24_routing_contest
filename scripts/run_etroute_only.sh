#!/usr/bin/env bash
#
# 仅运行 ETRoute 的性能 Benchmark（13 个电路 x N 次运行）
# 跳过 RWRoute（使用之前已有的 RWRoute 结果）
# 包含公平性保障：CPU 频率锁定、核心绑定、缓存清理、冷却间隔
#
# 产出：
#   etroute_rerun_raw.csv      — 每次运行一行
#   etroute_rerun_summary.csv  — 每个电路一行（中位数/均值/标准差）
#
# 用法：
#   sudo bash scripts/run_etroute_only.sh            # 完整公平模式
#   bash scripts/run_etroute_only.sh --no-sudo        # 无 sudo 模式
#   sudo bash scripts/run_etroute_only.sh --runs 3    # 指定运行次数
#
set -euo pipefail

###############################################################################
# 路径配置
###############################################################################
ROOT="/media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest"
EXPERIMENTS="/media/lyz/DataDisk/FPGA24_base/experiments/new_baseline"
RERUN_DIR="$EXPERIMENTS/etroute_rerun"
RWGRAPH_DIR="$EXPERIMENTS/rwgraph"
RAW_CSV="$RERUN_DIR/etroute_rerun_raw.csv"
SUMMARY_CSV="$RERUN_DIR/etroute_rerun_summary.csv"
DEVICE="xcvu3p.device"

# Java classpath（仅用于 wa.py 导入）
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
N_RUNS=5
BIND_CORE="4"
COOLDOWN_SEC=5

NEED_SUDO=1
while [[ $# -gt 0 ]]; do
  case "$1" in
    --no-sudo)  NEED_SUDO=0; shift ;;
    --runs)     N_RUNS="$2"; shift 2 ;;
    *)          echo "未知参数: $1"; exit 1 ;;
  esac
done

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

RUN_PREFIX=""
[[ -n "$BIND_CORE" ]] && RUN_PREFIX="taskset -c $BIND_CORE"

trap restore_cpu_freq EXIT

###############################################################################
# 预检查
###############################################################################
echo "======================================================================"
echo "  ETRoute 专用 Benchmark（跳过 RWRoute）"
echo "  电路: ${#CIRCUITS[@]}  |  每个运行: ${N_RUNS} 次"
echo "  公平性: 绑核=${BIND_CORE:-off}  锁频=$([ "$NEED_SUDO" == 1 ] && echo on || echo off)  冷却=${COOLDOWN_SEC}s"
echo "======================================================================"
echo ""

cd "$ROOT"

if [[ ! -x "$ETROUTE" ]]; then
  echo "[ERROR] ETRoute 二进制不存在: $ETROUTE"
  exit 1
fi
echo "[OK] ETRoute: $ETROUTE"

mkdir -p "$RERUN_DIR" "$RWGRAPH_DIR"

# 写 raw CSV 表头
echo "circuit,router,run,core_time_sec,astar_time_sec,total_pushes,total_pops,iterations,total_wirelength,critical_path_wl,lsn_wl,converged" > "$RAW_CSV"

lock_cpu_freq
echo ""

###############################################################################
# 提取函数
###############################################################################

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
# ETRoute 单次运行
###############################################################################

run_etroute_once() {
  local circ="$1" run_id="$2" unrouted="$3" rwgraph_bin="$4" rwgraph_conns="$5"
  local route_csv="$RERUN_DIR/${circ}_route_out_run${run_id}.csv"
  local log="$RERUN_DIR/${circ}_etroute_run${run_id}.log"
  local phys_copy="$RERUN_DIR/${circ}_etroute_copy_run${run_id}.phys"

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
    local imported_phys="$RERUN_DIR/${circ}_etroute_imported.phys"
    echo "    [IMPORT] 导入 ETRoute 路由 -> .phys ..."
    java $JAVA_OPTS -cp "$JAVA_CP" \
      com.xilinx.fpga24_routing_contest.ImportETRoute \
      "$unrouted" "$route_csv" "$imported_phys" \
      2>&1 | tee "$RERUN_DIR/${circ}_import.log" | tail -2

    cp_wl=$(extract_wa_wl "$imported_phys" "cp")
    lsn_wl=$(extract_wa_wl "$imported_phys" "lsn")
    echo "    [WA] ETRoute CP_WL=$cp_wl  LSN_WL=$lsn_wl"
    echo "$cp_wl" > "$RERUN_DIR/${circ}_etroute_cpwl.txt"
    echo "$lsn_wl" > "$RERUN_DIR/${circ}_etroute_lsnwl.txt"
  else
    cp_wl=$(cat "$RERUN_DIR/${circ}_etroute_cpwl.txt" 2>/dev/null || echo "0")
    lsn_wl=$(cat "$RERUN_DIR/${circ}_etroute_lsnwl.txt" 2>/dev/null || echo "0")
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

  # rwgraph（应该已经从之前的基准测试中存在）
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

  for R in $(seq 1 "$N_RUNS"); do
    echo ""
    echo "  ------ ETRoute 第 ${R}/${N_RUNS} 次运行 ------"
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
echo "  ETRoute 重测完成！总耗时: ${ELAPSED_MIN}m${ELAPSED_SEC}s"
echo ""
echo "  原始数据:   $RAW_CSV"
echo "  汇总结果:   $SUMMARY_CSV"
echo "  输出目录:   $RERUN_DIR/"
echo ""
echo "  下一步: 运行对比合并脚本："
echo "    python3 scripts/merge_better_results.py"
echo "======================================================================"
