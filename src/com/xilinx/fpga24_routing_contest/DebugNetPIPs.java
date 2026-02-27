package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.*;
import com.xilinx.rapidwright.device.*;
import com.xilinx.rapidwright.interchange.*;

public class DebugNetPIPs {
  public static void main(String[] args) throws Exception {
    PhysNetlistReader.CHECK_CONSTANT_ROUTING_AND_NET_NAMING = false;
    PhysNetlistReader.CHECK_AND_CREATE_LOGICAL_CELL_IF_NOT_PRESENT = false;
    PhysNetlistReader.VALIDATE_MACROS_PLACED_FULLY = false;
    PhysNetlistReader.CHECK_MACROS_CONSISTENT = false;

    String phys = args[0];
    Design design = PhysNetlistReader.readPhysNetlist(phys);

    Net vcc = design.getVccNet();
    Net gnd = design.getGndNet();
    System.out.println("VCC: "
        + (vcc != null ? vcc.getName() + " PIPs=" + vcc.getPIPs().size() + " pins=" + vcc.getPins().size() : "null"));
    System.out.println("GND: "
        + (gnd != null ? gnd.getName() + " PIPs=" + gnd.getPIPs().size() + " pins=" + gnd.getPins().size() : "null"));

    int clockPips = 0, clockNets = 0;
    for (Net net : design.getNets()) {
      if (net.isClockNet()) {
        clockNets++;
        clockPips += net.getPIPs().size();
      }
    }
    System.out.println("Clock nets: " + clockNets + " PIPs: " + clockPips);

    int totalPIPs = 0, netsWithPIPs = 0;
    for (Net net : design.getNets()) {
      int c = net.getPIPs().size();
      if (c > 0) {
        netsWithPIPs++;
        totalPIPs += c;
      }
    }
    System.out.println("Nets with PIPs: " + netsWithPIPs + " total PIPs: " + totalPIPs);

    // If a second .phys is given, check it for BYPASS/BOUNCE conflicts
    if (args.length > 1) {
      Design routed = PhysNetlistReader.readPhysNetlist(args[1]);
      System.out.println("\n=== Routed design: " + args[1] + " ===");
      Net rvcc = routed.getVccNet();
      Net rgnd = routed.getGndNet();
      System.out.println("VCC: PIPs=" + (rvcc != null ? rvcc.getPIPs().size() : 0));
      System.out.println("GND: PIPs=" + (rgnd != null ? rgnd.getPIPs().size() : 0));

      // Find signal nets with BYPASS/BOUNCE PIPs
      int bypassConflicts = 0;
      for (Net net : routed.getNets()) {
        if (net.isStaticNet() || net.isClockNet())
          continue;
        for (PIP pip : net.getPIPs()) {
          String wireName = pip.getEndWireName();
          if (wireName != null && (wireName.contains("BYPASS") || wireName.contains("BOUNCE"))) {
            if (bypassConflicts < 20) {
              System.out.println("BYPASS/BOUNCE PIP in signal net " + net.getName() + ": " + pip);
            }
            bypassConflicts++;
          }
        }
      }
      System.out.println("Total signal net PIPs with BYPASS/BOUNCE end: " + bypassConflicts);
    }
  }
}
