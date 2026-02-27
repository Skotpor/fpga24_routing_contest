/*
 * Copyright (C) 2023, Advanced Micro Devices, Inc.  All rights reserved.
 *
 * Author: Eddie Hung, AMD
 *
 * SPDX-License-Identifier: MIT
 *
 */

package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.Design;
import com.xilinx.rapidwright.design.Net;
import com.xilinx.rapidwright.design.SitePinInst;
import com.xilinx.rapidwright.interchange.PhysNetlistReader;
import com.xilinx.rapidwright.interchange.PhysNetlistWriter;
import com.xilinx.rapidwright.rwroute.PartialRouter;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

public class PartialRouterPhysNetlist {
    public static void main(String[] args) throws IOException {
        if (args.length < 2) {
            System.err.println("USAGE: <input.phys> <output.phys> [--router etroute|rwroute]");
            return;
        }

        // Disable verbose Physical Netlist checks
        PhysNetlistReader.CHECK_CONSTANT_ROUTING_AND_NET_NAMING = false;
        PhysNetlistReader.CHECK_AND_CREATE_LOGICAL_CELL_IF_NOT_PRESENT = false;
        PhysNetlistReader.VALIDATE_MACROS_PLACED_FULLY = false;
        PhysNetlistReader.CHECK_MACROS_CONSISTENT = false;

        // Read the Physical Netlist
        Design design = PhysNetlistReader.readPhysNetlist(args[0]);

        // Apply PartialRouter (subclass of RWRoute)
        List<SitePinInst> pinsToRoute = new ArrayList<>();
        String traceNetFilter = System.getenv("ETROUTE_RW_TRACE_NET");
        String traceSinkFilter = System.getenv("ETROUTE_RW_TRACE_SINK");
        String traceNoFilterEnv = System.getenv("ETROUTE_RW_TRACE_NOFILTER");
        boolean traceFilterEnabled = (traceNetFilter != null && !traceNetFilter.isEmpty()) ||
                (traceSinkFilter != null && !traceSinkFilter.isEmpty());
        boolean traceNoFilter = traceNoFilterEnv != null && traceNoFilterEnv.equals("1");
        if (traceNoFilter) {
            traceFilterEnabled = false;
            System.out.println("INFO: Trace filter disabled by ETROUTE_RW_TRACE_NOFILTER=1");
        }
        int tracePins = 0;
        List<String> traceCandidates = traceFilterEnabled ? new ArrayList<>() : null;
        for (Net net : design.getNets()) {
            if (net.getSource() == null && !net.isStaticNet()) {
                // Source-less nets may exist since this is an out-of-context design
                continue;
            }
            if (!net.hasPIPs()) {
                // Route only nets with no PIPs
                if (traceFilterEnabled) {
                    if (traceNetFilter != null && !traceNetFilter.isEmpty() &&
                            !net.getName().contains(traceNetFilter)) {
                        continue;
                    }
                    for (SitePinInst sink : net.getSinkPins()) {
                        if (traceCandidates != null) {
                            String sinkSite = sink.getSiteInstName();
                            String sinkPin = sink.getSitePinName();
                            String sinkFull = (sinkSite == null ? "" : sinkSite) + "/" +
                                    (sinkPin == null ? "" : sinkPin);
                            traceCandidates.add(sinkFull);
                        }
                        if (traceSinkFilter != null && !traceSinkFilter.isEmpty()) {
                            String sinkName = sink.getName();
                            String sinkSite = sink.getSiteInstName();
                            String sinkPin = sink.getSitePinName();
                            String sinkFull = (sinkSite == null ? "" : sinkSite) + "/" +
                                    (sinkPin == null ? "" : sinkPin);
                            boolean match = (sinkName != null && sinkName.contains(traceSinkFilter)) ||
                                    (sinkSite != null && sinkSite.contains(traceSinkFilter)) ||
                                    (sinkPin != null && sinkPin.contains(traceSinkFilter)) ||
                                    sinkFull.contains(traceSinkFilter);
                            if (!match) {
                                continue;
                            }
                        }
                        pinsToRoute.add(sink);
                        tracePins++;
                    }
                } else {
                    pinsToRoute.addAll(net.getSinkPins());
                }
            }
        }
        if (traceFilterEnabled) {
            System.out.println("INFO: Trace filter enabled net=\"" + traceNetFilter +
                    "\" sink=\"" + traceSinkFilter + "\" pins=" + tracePins);
            if (tracePins == 0 && traceCandidates != null && !traceCandidates.isEmpty()) {
                int limit = Math.min(20, traceCandidates.size());
                System.out.println("INFO: Trace candidate sinks (first " + limit + "):");
                for (int i = 0; i < limit; ++i) {
                    System.out.println("INFO:   " + traceCandidates.get(i));
                }
            }
        }

        String routerName = null;
        for (int i = 2; i < args.length; i++) {
            if ("--router".equals(args[i]) && i + 1 < args.length) {
                routerName = args[++i];
                continue;
            }
            System.out.println("WARNING: Ignoring unknown argument: " + args[i]);
        }
        if (routerName == null || routerName.isEmpty()) {
            String envRouter = System.getenv("RWROUTE_ROUTER");
            if (envRouter == null || envRouter.isEmpty()) {
                envRouter = System.getenv("ETROUTE_ROUTER");
            }
            if (envRouter != null && !envRouter.isEmpty()) {
                routerName = envRouter.trim();
            }
        }

        List<String> routerArgs = new ArrayList<>();
        // Same options as PartialRouter.routeDesignPartialNonTimingDriven()
        routerArgs.add("--fixBoundingBox");
        routerArgs.add("--useUTurnNodes");
        routerArgs.add("--nonTimingDriven");
        if (routerName != null && !routerName.isEmpty()) {
            routerArgs.add("--router");
            routerArgs.add(routerName);
            System.out.println("INFO: Router selection=" + routerName);
        }
        // These options are set to their default value, a subset of which are duplicated here
        // to ease modification; full documentation is available in RWRouteConfig.java
        routerArgs.addAll(List.of("--wirelengthWeight", "0.8"));
        routerArgs.addAll(List.of("--initialPresentCongestionFactor", "0.5"));
        routerArgs.addAll(List.of("--presentCongestionMultiplier", "2"));
        routerArgs.addAll(List.of("--historicalCongestionFactor", "1"));
        // Maximum number of iterations has been increased from the default of 100
        routerArgs.addAll(List.of("--maxIterations", "150"));
        String maxItersEnv = System.getenv("RWROUTE_MAX_ITERS");
        if (maxItersEnv != null && !maxItersEnv.isEmpty()) {
            try {
                int maxIters = Integer.parseInt(maxItersEnv.trim());
                if (maxIters > 0) {
                    for (int i = 0; i + 1 < routerArgs.size(); ++i) {
                        if (routerArgs.get(i).equals("--maxIterations")) {
                            routerArgs.remove(i);
                            routerArgs.remove(i);
                            break;
                        }
                    }
                    routerArgs.add("--maxIterations");
                    routerArgs.add(Integer.toString(maxIters));
                    System.out.println("INFO: RWROUTE_MAX_ITERS=" + maxIters);
                }
            } catch (NumberFormatException e) {
                System.out.println("WARNING: Invalid RWROUTE_MAX_ITERS=" + maxItersEnv);
            }
        }

        boolean forceLutPinSwapping = System.getenv()
                .getOrDefault("RWROUTE_FORCE_LUT_PINSWAPPING", "false")
                .equals("true");
        boolean disableLutPinSwapping = System.getenv()
                .getOrDefault("RWROUTE_DISABLE_LUT_PINSWAPPING", "false")
                .equals("true");
        if (forceLutPinSwapping) {
            if (!routerArgs.contains("--lutPinSwapping")) {
                routerArgs.add("--lutPinSwapping");
            }
        } else if (disableLutPinSwapping) {
            if (!routerArgs.contains("--noLutPinSwapping")) {
                routerArgs.add("--noLutPinSwapping");
            }
        } else {
            // Enable LUT pin swapping such that all LUT input sinks are considered equivalent
            // (default behavior aligned with ETRoute)
            if (!routerArgs.contains("--lutPinSwapping")) {
                routerArgs.add("--lutPinSwapping");
            }
        }

        // Optionally, allow RWRoute to consider LUT routethrus, where unused LUT resources
        // (subject to a number of constraints) can be repurposed as an additional routing
        // resource
        //routerArgs.add("--lutRoutethru");

        // Primarily for testing purposes
        if (forceLutPinSwapping) {
            if (!routerArgs.contains("--lutPinSwapping")) {
                routerArgs.add("--lutPinSwapping");
            }
        }
        if (System.getenv().getOrDefault("RWROUTE_FORCE_LUT_ROUTETHRU", "false").equals("true")) {
            routerArgs.add("--lutRoutethru");
        }

        if (routerArgs.contains("--lutPinSwapping")) {
            // Ask RWRoute not to perform any intra-site routing updates to reflect
            // any LUT pin swapping that occurs during routing, to fulfill the
            // contest requirement that only PIPs may be modified.
            // Instead, this updates is deferred until CheckPhysNetlist.
            System.setProperty("rapidwright.rwroute.lutPinSwapping.deferIntraSiteRoutingUpdates", "true");

            // Ask PhysNetlistWriter to simulate LUT pin swapping such that any
            // routes that service an incorrect LUT input site pin are allowed to have
            // a fake branch to the correct site pin on the same LUT for the
            // purposes of simulating (prior to applying deferred updates) a fully
            // routed net.
            // Such fake branches are discarded by CheckPhysNetlist and does not
            // affect the deferred update process.
            System.setProperty("rapidwright.physNetlistWriter.simulateSwappedLutPins", "true");
        }

        boolean softPreserve = false;
        System.out.println("INFO: Router args=" + Arrays.toString(routerArgs.toArray(new String[0])));
        PartialRouter.routeDesignWithUserDefinedArguments(design, routerArgs.toArray(new String[0]),
                pinsToRoute, softPreserve);

        // Write routed result to new Physical Netlist
        PhysNetlistWriter.writePhysNetlist(design, args[1]);
    }
}
