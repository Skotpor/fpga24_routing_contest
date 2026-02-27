#!/bin/bash
# Compare ETRoute vs RWRoute wirelength using wa.py

cd /media/lyz/DataDisk/FPGA24_base/fpga_router_project/fpga24_routing_contest

BENCHMARKS=(
  logicnets_jscl
  boom_med_pb
  corescore_500
  corescore_500_pb
  finn_radioml
  rosetta_fd
  vtr_lu64peeng
  corundum_25g
  koios_dla_like_large
  ispd16_example2
)

echo "=== ETRoute vs RWRoute Wirelength Comparison ==="
echo ""
printf "%-30s | %12s | %12s\n" "Benchmark" "ETRoute CPW" "RWRoute CPW"
printf "%-30s-+-%12s-+-%12s\n" "------------------------------" "------------" "------------"

for b in "${BENCHMARKS[@]}"; do
  et_cpw="N/A"
  rw_cpw="N/A"
  
  if [ -f "${b}_etroute.phys" ]; then
    et_cpw=$(python3 wirelength_analyzer/wa.py "${b}_etroute.phys" 2>/dev/null | grep "^Wirelength:" | awk '{print $2}')
    [ -z "$et_cpw" ] && et_cpw="N/A"
  fi
  
  if [ -f "${b}_rwroute.phys" ]; then
    rw_cpw=$(python3 wirelength_analyzer/wa.py "${b}_rwroute.phys" 2>/dev/null | grep "^Wirelength:" | awk '{print $2}')
    [ -z "$rw_cpw" ] && rw_cpw="N/A"
  fi
  
  printf "%-30s | %12s | %12s\n" "$b" "$et_cpw" "$rw_cpw"
done
