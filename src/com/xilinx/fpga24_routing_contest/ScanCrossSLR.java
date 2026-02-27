/*
 * Copyright (C) 2024, Advanced Micro Devices, Inc.  All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.Design;
import com.xilinx.rapidwright.design.Net;
import com.xilinx.rapidwright.design.SitePinInst;
import com.xilinx.rapidwright.device.SLR;
import com.xilinx.rapidwright.interchange.PhysNetlistReader;

import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

public class ScanCrossSLR {
    public static void main(String[] args) throws IOException {
        if (args.length != 1) {
            System.err.println("USAGE: <input.phys>");
            return;
        }

        PhysNetlistReader.CHECK_CONSTANT_ROUTING_AND_NET_NAMING = false;
        PhysNetlistReader.CHECK_AND_CREATE_LOGICAL_CELL_IF_NOT_PRESENT = false;
        PhysNetlistReader.VALIDATE_MACROS_PLACED_FULLY = false;
        PhysNetlistReader.CHECK_MACROS_CONSISTENT = false;

        Design design = PhysNetlistReader.readPhysNetlist(args[0]);

        int totalConns = 0;
        int crossConns = 0;
        List<String> samples = new ArrayList<>();

        for (Net net : design.getNets()) {
            if (net.getSource() == null && !net.isStaticNet()) {
                continue;
            }
            if (net.hasPIPs()) {
                continue;
            }
            SitePinInst source = net.getSource();
            if (source == null) {
                continue;
            }
            SLR srcSlr = source.getTile().getSLR();
            String srcSite = source.getSiteInstName();
            for (SitePinInst sink : net.getSinkPins()) {
                totalConns++;
                SLR sinkSlr = sink.getTile().getSLR();
                if (!srcSlr.equals(sinkSlr)) {
                    crossConns++;
                    if (samples.size() < 10) {
                        String sinkSite = sink.getSiteInstName();
                        samples.add("net=" + net.getName() +
                                " src=" + srcSite + "(" + srcSlr.getId() + ")" +
                                " sink=" + sinkSite + "(" + sinkSlr.getId() + ")");
                    }
                }
            }
        }

        System.out.println("Cross-SLR connections: " + crossConns + " / " + totalConns);
        if (!samples.isEmpty()) {
            System.out.println("Sample cross-SLR connections:");
            for (String s : samples) {
                System.out.println("  " + s);
            }
        }
    }
}
