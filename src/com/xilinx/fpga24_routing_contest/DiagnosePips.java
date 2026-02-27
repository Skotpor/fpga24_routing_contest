package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.Design;
import com.xilinx.rapidwright.design.Net;
import com.xilinx.rapidwright.design.SitePinInst;
import com.xilinx.rapidwright.device.Node;
import com.xilinx.rapidwright.device.PIP;
import com.xilinx.rapidwright.interchange.PhysNetlistReader;

import java.util.*;

/**
 * Diagnostic: analyze PIP conflicts in a routed .phys file.
 * Usage: DiagnosePips <routed.phys>
 */
public final class DiagnosePips {
  public static void main(String[] args) throws Exception {
    PhysNetlistReader.CHECK_CONSTANT_ROUTING_AND_NET_NAMING = false;
    PhysNetlistReader.CHECK_AND_CREATE_LOGICAL_CELL_IF_NOT_PRESENT = false;
    PhysNetlistReader.VALIDATE_MACROS_PLACED_FULLY = false;
    PhysNetlistReader.CHECK_MACROS_CONSISTENT = false;

    Design design = PhysNetlistReader.readPhysNetlist(args[0]);

    int totalReversed = 0, totalNormal = 0;
    int netsWithDupLoad = 0;
    int totalDupLoadPips = 0;

    for (Net net : design.getNets()) {
      List<PIP> pips = net.getPIPs();
      if (pips == null || pips.isEmpty())
        continue;

      int reversed = 0;
      Map<Node, List<PIP>> loadNodeMap = new HashMap<>();
      for (PIP pip : pips) {
        if (pip.isReversed())
          reversed++;
        // Load node is the node receiving signal
        Node load = pip.isReversed() ? pip.getStartNode() : pip.getEndNode();
        loadNodeMap.computeIfAbsent(load, k -> new ArrayList<>()).add(pip);
      }
      totalReversed += reversed;
      totalNormal += pips.size() - reversed;

      boolean hasDup = false;
      for (Map.Entry<Node, List<PIP>> e : loadNodeMap.entrySet()) {
        if (e.getValue().size() > 1) {
          hasDup = true;
          totalDupLoadPips += e.getValue().size() - 1;
          if (netsWithDupLoad < 5) {
            System.out.println("DUP_LOAD net=" + net.getName() + " node=" + e.getKey() +
                " count=" + e.getValue().size());
            for (PIP p : e.getValue()) {
              System.out.println("  PIP: " + p + " reversed=" + p.isReversed() +
                  " start=" + p.getStartNode() + " end=" + p.getEndNode());
            }
          }
        }
      }
      if (hasDup)
        netsWithDupLoad++;
    }

    System.out.println("\n=== Summary ===");
    System.out.println("Normal PIPs:      " + totalNormal);
    System.out.println("Reversed PIPs:    " + totalReversed);
    System.out.println("Nets with dup loads: " + netsWithDupLoad);
    System.out.println("Duplicate load PIPs: " + totalDupLoadPips);
  }
}
