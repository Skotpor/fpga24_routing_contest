package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.Design;
import com.xilinx.rapidwright.design.Net;
import com.xilinx.rapidwright.design.NetType;
import com.xilinx.rapidwright.device.Node;
import com.xilinx.rapidwright.device.PIP;
import com.xilinx.rapidwright.rwroute.RouteNode;
import com.xilinx.rapidwright.rwroute.RouteNodeGraph;
import com.xilinx.rapidwright.rwroute.RouterHelper;

import java.util.Collection;
import java.util.HashSet;
import java.util.Set;

/**
 * Lightweight DCP wirelength calculator.
 * Computes total wirelength (sum of routing node Manhattan lengths) from a .dcp
 * file.
 * Uses RouterHelper.getNodesOfNet() — same algorithm as
 * TimingAndWirelengthReport
 * but without timing graph overhead.
 *
 * Usage: java DcpWirelength <routed.dcp> [<routed2.dcp> ...]
 */
public class DcpWirelength {
  public static void main(String[] args) {
    if (args.length == 0) {
      System.err.println("Usage: DcpWirelength <routed.dcp> [<routed2.dcp> ...]");
      System.exit(1);
    }

    for (String dcpPath : args) {
      try {
        System.err.println("Loading: " + dcpPath);
        Design design = Design.readCheckpoint(dcpPath);

        long totalWL = 0;
        long totalNodes = 0;
        int totalNets = 0;

        for (Net net : design.getNets()) {
          if (net.getType() != NetType.WIRE)
            continue;
          if (!RouterHelper.isRoutableNetWithSourceSinks(net))
            continue;
          // Skip clock nets (same filter as TimingAndWirelengthReport)
          if (net.getSource() != null && net.getSource().toString().contains("CLK"))
            continue;

          Collection<Node> nodes = RouterHelper.getNodesOfNet(net);
          for (Node node : nodes) {
            if (RouteNodeGraph.isExcludedTile(node))
              continue;
            totalNodes++;
            totalWL += RouteNode.getLength(node);
          }
          totalNets++;
        }

        String name = dcpPath;
        int lastSlash = dcpPath.lastIndexOf('/');
        if (lastSlash >= 0)
          name = dcpPath.substring(lastSlash + 1);
        name = name.replace(".dcp", "");

        System.out.println(name + "\t" + totalWL + "\t" + totalNodes + "\t" + totalNets);
        System.err.println("  Total wirelength: " + totalWL);
        System.err.println("  Total nodes:      " + totalNodes);
        System.err.println("  Total nets:       " + totalNets);
      } catch (Exception e) {
        System.err.println("ERROR processing " + dcpPath + ": " + e.getMessage());
        e.printStackTrace(System.err);
      }
    }
  }
}
