#!/usr/bin/env bash
# =============================================================================
# ETRoute Full Pipeline Script
#
# Complete pipeline: ExportRWGraph → C++ PathFinder → ImportETRoute → Check → Vivado
#
# Usage:
#   ./run_etroute_pipeline.sh <benchmark_name> [router]
#
# Examples:
#   ./run_etroute_pipeline.sh logicnets_jscl           # uses etroute_merge
#   ./run_etroute_pipeline.sh logicnets_jscl etroute    # uses baseline etroute
#   ./run_etroute_pipeline.sh boom_med_pb etroute_merge
#
# Prerequisites:
#   - Java 11+, Gradle project built (./gradlew build -x test)
#   - C++ router built (routers/etroute/build/etroute or routers/etroute_merge/build/etroute)
#   - xcvu3p.device in project root
#   - <benchmark>_unrouted.phys and <benchmark>.netlist in project root
# =============================================================================
set -euo pipefail

# ---- Configuration ----
PROJ_DIR="$(cd "$(dirname "$0")" && pwd)"
DEVICE="${PROJ_DIR}/xcvu3p.device"
CLASSPATH_FILE="${PROJ_DIR}/java-classpath-main.txt"
JAVA_OPTS="-Xmx16g -Xss4m"

# Vivado (optional — set VIVADO_PATH or rely on PATH)
VIVADO_PATH="${VIVADO_PATH:-$(command -v vivado 2>/dev/null || echo '')}"

# ---- Arguments ----
BENCHMARK="${1:?Usage: $0 <benchmark_name> [router]}"
ROUTER="${2:-etroute_merge}"   # default to etroute_merge

# ---- Paths ----
UNROUTED="${PROJ_DIR}/${BENCHMARK}_unrouted.phys"
NETLIST="${PROJ_DIR}/${BENCHMARK}.netlist"

# Router binary
if [[ "$ROUTER" == "etroute" ]]; then
    ROUTER_BIN="${PROJ_DIR}/routers/etroute/build/etroute"
elif [[ "$ROUTER" == "etroute_merge" ]]; then
    ROUTER_BIN="${PROJ_DIR}/routers/etroute_merge/build/etroute"
else
    ROUTER_BIN="$ROUTER"  # allow absolute path
fi

# Output directory
OUT_DIR="${PROJ_DIR}/etroute_run/${BENCHMARK}_${ROUTER##*/}"
mkdir -p "$OUT_DIR"

# Intermediate files
RWGRAPH_BIN="${OUT_DIR}/rwgraph.bin"
CONNS_CSV="${OUT_DIR}/conns.csv"
ROUTE_OUT="${OUT_DIR}/route_out.csv"
ROUTED_PHYS="${OUT_DIR}/${BENCHMARK}_${ROUTER##*/}.phys"
LOG_FILE="${OUT_DIR}/pipeline.log"

# ---- Validation ----
for f in "$UNROUTED" "$NETLIST" "$DEVICE" "$ROUTER_BIN"; do
    if [[ ! -f "$f" ]]; then
        echo "ERROR: Missing file: $f" >&2
        exit 1
    fi
done

if [[ ! -f "$CLASSPATH_FILE" ]]; then
    echo "ERROR: Missing classpath file. Run: ./gradlew build -x test" >&2
    exit 1
fi

MAIN_CP="$(cat "$CLASSPATH_FILE")"

echo "============================================================="
echo " ETRoute Pipeline: ${BENCHMARK} (router: ${ROUTER})"
echo "============================================================="
echo "  Input:   $UNROUTED"
echo "  Router:  $ROUTER_BIN"
echo "  Output:  $ROUTED_PHYS"
echo "  Log:     $LOG_FILE"
echo "============================================================="

# Redirect all output to log + console
exec > >(tee "$LOG_FILE") 2>&1

# ---- Step 1: ExportRWGraph ----
echo ""
echo ">>> Step 1/4: ExportRWGraph"
STEP1_START=$(date +%s%N)

java $JAVA_OPTS -cp "$MAIN_CP" \
    com.xilinx.fpga24_routing_contest.ExportRWGraph \
    "$UNROUTED" "$RWGRAPH_BIN" --dumpConnections "$CONNS_CSV"

STEP1_END=$(date +%s%N)
STEP1_SEC=$(echo "scale=2; ($STEP1_END - $STEP1_START) / 1000000000" | bc)
echo "    ExportRWGraph done in ${STEP1_SEC}s"
echo "    rwgraph.bin: $(du -h "$RWGRAPH_BIN" | cut -f1)"
echo "    conns.csv:   $(wc -l < "$CONNS_CSV") lines"

# ---- Step 2: C++ ETRoute PathFinder ----
echo ""
echo ">>> Step 2/4: C++ ETRoute PathFinder"
STEP2_START=$(date +%s%N)

"$ROUTER_BIN" \
    --device "$DEVICE" \
    --in "$UNROUTED" \
    --out "${OUT_DIR}/noop.phys" \
    --pathfinder 1 \
    --pf-rwgraph-in "$RWGRAPH_BIN" \
    --pf-conn-in "$CONNS_CSV" \
    --pf-route-out "$ROUTE_OUT" \
    --stats 1

STEP2_END=$(date +%s%N)
STEP2_SEC=$(echo "scale=2; ($STEP2_END - $STEP2_START) / 1000000000" | bc)
echo "    ETRoute PathFinder done in ${STEP2_SEC}s"
echo "    route_out.csv: $(wc -l < "$ROUTE_OUT") lines"
rm -f "${OUT_DIR}/noop.phys"

# ---- Step 3: ImportETRoute (CSV → routed .phys) ----
echo ""
echo ">>> Step 3/4: ImportETRoute"
STEP3_START=$(date +%s%N)

java $JAVA_OPTS -cp "$MAIN_CP" \
    -Drapidwright.rwroute.lutPinSwapping.deferIntraSiteRoutingUpdates=true \
    -Drapidwright.physNetlistWriter.simulateSwappedLutPins=true \
    com.xilinx.fpga24_routing_contest.ImportETRoute \
    "$UNROUTED" "$ROUTE_OUT" "$ROUTED_PHYS"

STEP3_END=$(date +%s%N)
STEP3_SEC=$(echo "scale=2; ($STEP3_END - $STEP3_START) / 1000000000" | bc)
echo "    ImportETRoute done in ${STEP3_SEC}s"
echo "    Routed .phys: $(du -h "$ROUTED_PHYS" | cut -f1)"

# ---- Step 4: CheckPhysNetlist ----
echo ""
echo ">>> Step 4/4: CheckPhysNetlist"
STEP4_START=$(date +%s%N)

java $JAVA_OPTS -cp "$MAIN_CP" \
    com.xilinx.fpga24_routing_contest.CheckPhysNetlist \
    "$NETLIST" "$ROUTED_PHYS" "$UNROUTED" 2>&1 || true

STEP4_END=$(date +%s%N)
STEP4_SEC=$(echo "scale=2; ($STEP4_END - $STEP4_START) / 1000000000" | bc)
echo "    CheckPhysNetlist done in ${STEP4_SEC}s"

# ---- Summary ----
TOTAL_SEC=$(echo "scale=2; ($STEP4_END - $STEP1_START) / 1000000000" | bc)
echo ""
echo "============================================================="
echo " Pipeline Complete"
echo "============================================================="
echo "  Step 1 (ExportRWGraph):   ${STEP1_SEC}s"
echo "  Step 2 (ETRoute PF):     ${STEP2_SEC}s"
echo "  Step 3 (ImportETRoute):  ${STEP3_SEC}s"
echo "  Step 4 (CheckPhysNetl): ${STEP4_SEC}s"
echo "  Total:                   ${TOTAL_SEC}s"
echo ""
echo "  Routed .phys: $ROUTED_PHYS"

# ---- Optional: Find DCP for Vivado ----
DCP_FILE="${ROUTED_PHYS%.phys}.dcp"
if [[ -f "$DCP_FILE" ]]; then
    echo "  DCP file:     $DCP_FILE"
    echo ""
    if [[ -n "$VIVADO_PATH" ]]; then
        echo ">>> Vivado timing analysis"
        "$VIVADO_PATH" -mode batch -source <(cat <<'TCL'
set dcp_file [lindex $argv 0]
open_checkpoint $dcp_file
report_route_status
report_timing_summary -no_header -max_paths 10
report_design_analysis -max_paths 10 -logic_level_distribution
close_design
TCL
        ) -tclargs "$DCP_FILE" 2>&1 || echo "WARNING: Vivado analysis failed"
    else
        echo "  To run Vivado timing: vivado -mode batch -source analyze.tcl -tclargs $DCP_FILE"
    fi
fi

echo ""
echo "Done."
