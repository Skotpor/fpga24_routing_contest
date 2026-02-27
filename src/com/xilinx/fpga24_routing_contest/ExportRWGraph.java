/*
 * Copyright (C) 2026, Advanced Micro Devices, Inc.
 * All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.Design;
import com.xilinx.rapidwright.interchange.PhysNetlistReader;
import com.xilinx.rapidwright.rwroute.RWGraphExporter;
import com.xilinx.rapidwright.rwroute.RWRouteConfig;

import java.io.IOException;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;

/**
 * Export RWRoute-aligned RWGraph (binary + optional connections CSV) using
 * RWGraphExporter.
 */
public final class ExportRWGraph {
  private ExportRWGraph() {
  }

  public static void main(String[] args) throws IOException {
    if (args.length < 2) {
      System.err.println("USAGE: <input.phys> <output.bin> [--dumpConnections <csv>] " +
          "[--timingDriven] [--lutRoutethru] [--noUTurnNodes]");
      return;
    }

    // Disable verbose Physical Netlist checks
    PhysNetlistReader.CHECK_CONSTANT_ROUTING_AND_NET_NAMING = false;
    PhysNetlistReader.CHECK_AND_CREATE_LOGICAL_CELL_IF_NOT_PRESENT = false;
    PhysNetlistReader.VALIDATE_MACROS_PLACED_FULLY = false;
    PhysNetlistReader.CHECK_MACROS_CONSISTENT = false;

    String inputPhys = args[0];
    String outputBin = args[1];
    String dumpConnections = null;
    boolean timingDriven = false;
    boolean lutRoutethru = false;
    boolean useUTurnNodes = true;
    boolean lutPinSwapping = false;

    for (int i = 2; i < args.length; ++i) {
      switch (args[i]) {
        case "--timingDriven":
          timingDriven = true;
          break;
        case "--lutRoutethru":
          lutRoutethru = true;
          break;
        case "--noUTurnNodes":
          useUTurnNodes = false;
          break;
        case "--lutPinSwapping":
          lutPinSwapping = true;
          break;
        case "--dumpConnections":
          if (i + 1 < args.length) {
            dumpConnections = args[++i];
          } else {
            System.out.println("WARNING: --dumpConnections requires a path");
          }
          break;
        // Routing algorithm parameters — safe to accept (don't affect graph topology)
        case "--fixBoundingBox":
        case "--nonTimingDriven":
        case "--useUTurnNodes":
          break; // absorbed silently
        case "--wirelengthWeight":
        case "--initialPresentCongestionFactor":
        case "--presentCongestionMultiplier":
        case "--historicalCongestionFactor":
        case "--maxIterations":
          // Skip the value argument too
          if (i + 1 < args.length)
            i++;
          break;
        default:
          System.out.println("WARNING: Ignoring unknown argument: " + args[i]);
          break;
      }
    }

    Design design = PhysNetlistReader.readPhysNetlist(inputPhys);
    List<String> cfgArgs = new ArrayList<>();
    cfgArgs.add(timingDriven ? "--timingDriven" : "--nonTimingDriven");
    if (useUTurnNodes) {
      cfgArgs.add("--useUTurnNodes");
    }
    if (lutRoutethru) {
      cfgArgs.add("--lutRoutethru");
    }
    if (lutPinSwapping) {
      cfgArgs.add("--lutPinSwapping");
    }
    RWRouteConfig config = new RWRouteConfig(cfgArgs.toArray(new String[0]));

    Path outPath = Paths.get(outputBin);
    Path connPath = (dumpConnections == null) ? null : Paths.get(dumpConnections);
    RWGraphExporter.exportGraph(design, config, outPath, connPath);
    System.out.println("INFO: Wrote RWGraphExporter graph to " + outPath);
    if (connPath != null) {
      System.out.println("INFO: Wrote connections to " + connPath);
    }
  }
}
