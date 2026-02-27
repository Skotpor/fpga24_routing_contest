package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.*;
import com.xilinx.rapidwright.device.*;
import com.xilinx.rapidwright.interchange.*;
import com.xilinx.rapidwright.rwroute.RouterHelper;

import java.util.*;

/**
 * Diagnose the unrouted pin on net addr2[2] in vtr_mcml.
 * Usage: DiagnoseUnroutedPin <routed.phys>
 * Also accepts optional second arg: <unrouted.phys> to compare
 */
public class DiagnoseUnroutedPin {
  public static void main(String[] args) throws Exception {
    PhysNetlistReader.CHECK_CONSTANT_ROUTING_AND_NET_NAMING = false;
    PhysNetlistReader.CHECK_AND_CREATE_LOGICAL_CELL_IF_NOT_PRESENT = false;
    PhysNetlistReader.VALIDATE_MACROS_PLACED_FULLY = false;
    PhysNetlistReader.CHECK_MACROS_CONSISTENT = false;

    String phys = args[0];
    Design design = PhysNetlistReader.readPhysNetlist(phys);

    // Find the net
    String targetNetName = "u_calc/dropSpin/photon31/addr2[2]";
    Net net = design.getNet(targetNetName);
    if (net == null) {
      System.err.println("Net not found: " + targetNetName);
      // Try partial match
      for (Net n : design.getNets()) {
        if (n.getName().contains("addr2[2]") && n.getName().contains("photon31")) {
          net = n;
          System.out.println("Found: " + n.getName());
          break;
        }
      }
    }
    if (net == null) {
      System.err.println("FATAL: Net not found");
      return;
    }

    System.out.println("=== NET: " + net.getName() + " ===");
    System.out.println("Type: " + net.getType());
    System.out.println("isStaticNet: " + net.isStaticNet());
    System.out.println("isClockNet: " + net.isClockNet());

    // Source
    SitePinInst source = net.getSource();
    System.out.println("Source: " + (source != null ? source.getSite().getName() + "/" + source.getName() : "null"));
    if (source != null) {
      Node srcNode = source.getConnectedNode();
      System.out.println("  srcNode: " + srcNode + " tile: " + (srcNode != null ? srcNode.getTile() : "null"));
      Node srcINT = RouterHelper.projectOutputPinToINTNode(source);
      System.out.println("  srcINTNode: " + srcINT);
    }

    // All pins
    List<SitePinInst> allPins = net.getPins();
    System.out.println("\n=== ALL PINS (" + allPins.size() + ") ===");
    List<SitePinInst> sinkPins = net.getSinkPins();
    System.out.println("Sink pins: " + sinkPins.size());

    // PIPs
    List<PIP> pips = net.getPIPs();
    System.out.println("PIPs: " + pips.size());

    // Collect all nodes reached by PIPs
    Set<Node> pipNodes = new HashSet<>();
    for (PIP pip : pips) {
      Node sn = pip.getStartNode();
      Node en = pip.getEndNode();
      if (sn != null)
        pipNodes.add(sn);
      if (en != null)
        pipNodes.add(en);
    }

    // Check each sink pin
    System.out.println("\n=== SINK PIN ANALYSIS ===");
    int directCount = 0;
    int indirectCount = 0;
    SitePinInst cooolgateSink = null;

    for (SitePinInst sink : sinkPins) {
      Node sinkNode = sink.getConnectedNode();
      Node sinkINT = RouterHelper.projectInputPinToINTNode(sink);
      boolean reachedByPips = sinkNode != null && pipNodes.contains(sinkNode);
      boolean isDirect = sinkINT == null;
      if (isDirect)
        directCount++;
      else
        indirectCount++;

      // Check if this is related to the cooolgate cell
      boolean isCooolgate = false;
      for (Cell cell : DesignTools.getConnectedCells(sink)) {
        String cellName = cell.getName();
        if (cellName.contains("cooolgate") || cellName.contains("ENBWREN")) {
          isCooolgate = true;
          cooolgateSink = sink;
          System.out.println(">>> COOOLGATE FOUND <<<");
          System.out.println("  Cell: " + cellName);
          System.out.println("  BEL: " + cell.getBEL());
          System.out.println("  Site: " + cell.getSite());
          System.out.println("  SitePinInst: " + sink.getSite().getName() + "/" + sink.getName());
          System.out.println("  connectedNode: " + sinkNode);
          System.out.println("  sinkINTNode: " + sinkINT);
          System.out.println("  isDirect: " + isDirect);
          System.out.println("  reachedByPIPs: " + reachedByPips);
          System.out.println("  isRouted flag: " + sink.isRouted());

          // Check if ANY PIP reaches nearby nodes
          if (sinkNode != null && !reachedByPips) {
            System.out.println("  Checking uphill from sinkNode...");
            for (Node up : sinkNode.getAllUphillNodes()) {
              if (pipNodes.contains(up)) {
                System.out.println("    Uphill node in PIPs: " + up);
              }
            }
          }

          // Logical pin mapping
          for (String physPin : cell.getPinMappingsP2L().keySet()) {
            String logPin = cell.getLogicalPinMapping(physPin);
            System.out.println("  pinMap: " + physPin + " -> " + logPin);
          }
        }
      }

      if (!reachedByPips && !isCooolgate) {
        // Print other unreached pins
        boolean notReached = sinkNode == null || !pipNodes.contains(sinkNode);
        if (notReached) {
          System.out.println("UNREACHED: " + sink.getSite().getName() + "/" + sink.getName()
              + " isDirect=" + isDirect + " sinkINT=" + sinkINT);
        }
      }
    }

    System.out.println("\n=== SUMMARY ===");
    System.out.println("Total sink pins: " + sinkPins.size());
    System.out.println("Would-be indirect: " + indirectCount);
    System.out.println("Would-be direct (sinkINT=null): " + directCount);
    System.out.println("Cooolgate pin found: " + (cooolgateSink != null));

    // If cooolgate found, trace to verify routing
    if (cooolgateSink != null) {
      System.out.println("\n=== COOOLGATE ROUTING TRACE ===");
      Node sinkNode = cooolgateSink.getConnectedNode();
      if (sinkNode != null) {
        // Check if any PIP has this exact node as endpoint
        int matchCount = 0;
        for (PIP pip : pips) {
          Node en = pip.isReversed() ? pip.getStartNode() : pip.getEndNode();
          if (en != null && en.equals(sinkNode)) {
            System.out.println("PIP driving sinkNode: " + pip);
            matchCount++;
          }
        }
        System.out.println("PIPs driving sinkNode directly: " + matchCount);

        // Check all nodes within 3 hops (downhill from routing tree)
        System.out.println("Checking 3-hop downhill reachability from pipNodes to sinkNode...");
        boolean reachable = false;
        for (Node pipNode : pipNodes) {
          for (Node down1 : pipNode.getAllDownhillNodes()) {
            if (down1.equals(sinkNode)) {
              System.out.println("  1-hop reach: " + pipNode + " -> " + sinkNode);
              reachable = true;
            }
          }
        }
        if (!reachable) {
          System.out.println("  sinkNode NOT 1-hop reachable from any PIP node");
        }
      }
    }
  }
}
