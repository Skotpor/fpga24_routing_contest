/*
 * Copyright (C) 2026, Advanced Micro Devices, Inc.
 * All rights reserved.
 *
 * Author: Codex
 *
 * SPDX-License-Identifier: MIT
 */

package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.Design;
import com.xilinx.rapidwright.device.Device;
import com.xilinx.rapidwright.device.IntentCode;
import com.xilinx.rapidwright.device.Node;
import com.xilinx.rapidwright.device.Series;
import com.xilinx.rapidwright.device.Tile;
import com.xilinx.rapidwright.device.TileTypeEnum;
import com.xilinx.rapidwright.interchange.PhysNetlistReader;
import com.xilinx.rapidwright.rwroute.RouteNode;
import com.xilinx.rapidwright.rwroute.RouteNodeGraph;
import com.xilinx.rapidwright.rwroute.RouteNodeType;
import com.xilinx.rapidwright.rwroute.RWRoute;
import com.xilinx.rapidwright.rwroute.RWRouteConfig;
import com.xilinx.rapidwright.rwroute.NetWrapper;

import java.io.BufferedOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Dumps an RWRoute-aligned routing graph to a binary file for C++ consumption.
 */
public final class DumpRWRouteGraph {
    private static final int MAGIC = 0x52574752; // "RWGR"
    private static final int VERSION = 1;

    private static final class GraphBuilder extends RWRoute {
        private final boolean suppressRoutethruForExcludedTiles;

        GraphBuilder(Design design, RWRouteConfig config) {
            super(design, config);
            this.suppressRoutethruForExcludedTiles = !config.isLutRoutethru();
        }

        @Override
        protected RouteNodeGraph createRouteNodeGraph() {
            if (!suppressRoutethruForExcludedTiles) {
                return super.createRouteNodeGraph();
            }
            return new ExportRouteNodeGraph(design, config);
        }

        RouteNodeGraph build() {
            try {
                preprocess();
            } catch (RuntimeException e) {
                System.out.println("WARNING: preprocess() failed, continuing without it: " + e.getMessage());
            }
            initialize();
            return routingGraph;
        }

        List<com.xilinx.rapidwright.rwroute.Connection> getIndirectConnections() {
            return indirectConnections;
        }
    }

    private static final class ExportRouteNodeGraph extends RouteNodeGraph {
        ExportRouteNodeGraph(Design design, RWRouteConfig config) {
            super(design, config);
        }

        @Override
        protected boolean isExcluded(RouteNode parent, Node child) {
            if (RouteNodeGraph.isExcludedTile(child)) {
                return true;
            }
            return super.isExcluded(parent, child);
        }
    }

    private static final class LEWriter implements AutoCloseable {
        private final OutputStream out;
        private final byte[] scratch = new byte[8];

        LEWriter(OutputStream out) {
            this.out = out;
        }

        void writeInt(int value) throws IOException {
            scratch[0] = (byte) (value);
            scratch[1] = (byte) (value >>> 8);
            scratch[2] = (byte) (value >>> 16);
            scratch[3] = (byte) (value >>> 24);
            out.write(scratch, 0, 4);
        }

        void writeFloat(float value) throws IOException {
            writeInt(Float.floatToRawIntBits(value));
        }

        void writeShort(int value) throws IOException {
            scratch[0] = (byte) (value);
            scratch[1] = (byte) (value >>> 8);
            out.write(scratch, 0, 2);
        }

        @Override
        public void close() throws IOException {
            out.close();
        }
    }

    public static void main(String[] args) throws IOException {
        if (args.length < 2) {
            System.err.println("USAGE: <input.phys> <output.bin> [--timingDriven] [--lutRoutethru]");
            return;
        }

        // Disable verbose Physical Netlist checks
        PhysNetlistReader.CHECK_CONSTANT_ROUTING_AND_NET_NAMING = false;
        PhysNetlistReader.CHECK_AND_CREATE_LOGICAL_CELL_IF_NOT_PRESENT = false;
        PhysNetlistReader.VALIDATE_MACROS_PLACED_FULLY = false;
        PhysNetlistReader.CHECK_MACROS_CONSISTENT = false;

        boolean timingDriven = false;
        boolean lutRoutethru = false;
        String dumpConnectionsPath = null;
        for (int i = 2; i < args.length; ++i) {
            switch (args[i]) {
                case "--timingDriven":
                    timingDriven = true;
                    break;
                case "--lutRoutethru":
                    lutRoutethru = true;
                    break;
                case "--dumpConnections":
                    if (i + 1 < args.length) {
                        dumpConnectionsPath = args[++i];
                    } else {
                        System.out.println("WARNING: --dumpConnections requires a path");
                    }
                    break;
                default:
                    System.out.println("WARNING: Ignoring unknown argument: " + args[i]);
                    break;
            }
        }

        String inputPhys = args[0];
        String outputBin = args[1];

        Design design = PhysNetlistReader.readPhysNetlist(inputPhys);
        List<String> cfgArgs = new ArrayList<>();
        if (timingDriven) {
            cfgArgs.add("--timingDriven");
        } else {
            cfgArgs.add("--nonTimingDriven");
        }
        cfgArgs.add("--useUTurnNodes");
        if (lutRoutethru) {
            cfgArgs.add("--lutRoutethru");
        }
        RWRouteConfig config = new RWRouteConfig(cfgArgs.toArray(new String[0]));

        long tStart = System.nanoTime();
        GraphBuilder builder = new GraphBuilder(design, config);
        RouteNodeGraph routingGraph = builder.build();
        System.out.println("INFO: indirectConnections=" + builder.getIndirectConnections().size());
        if (System.getenv().getOrDefault("RWGRAPH_DEBUG", "false").equalsIgnoreCase("true")) {
            try {
                java.lang.reflect.Field f = RouteNodeGraph.class.getDeclaredField("ultraScalesMuxWiresToBlockWhenLutRoutethru");
                f.setAccessible(true);
                Object v = f.get(routingGraph);
                System.out.println("DEBUG: ultraScalesMuxWiresToBlockWhenLutRoutethru null? " + (v == null));
            } catch (ReflectiveOperationException e) {
                System.out.println("DEBUG: reflection failed: " + e.getMessage());
            }
        }
        long tInit = System.nanoTime();

        Device device = design.getDevice();
        List<RouteNode> nodes = new ArrayList<>();
        Map<RouteNode, Integer> idMap = new IdentityHashMap<>();

        boolean skipExcludedTiles = false;
        int skippedTiles = 0;
        for (Tile tile : device.getAllTiles()) {
            int wireCount = tile.getWireCount();
            for (int wi = 0; wi < wireCount; ++wi) {
                Node node = Node.getNode(tile, wi);
                if (node == null || node.isInvalidNode()) {
                    continue;
                }
                if (skipExcludedTiles && RouteNodeGraph.isExcludedTile(node)) {
                    skippedTiles++;
                    continue;
                }
                RouteNode rnode;
                try {
                    rnode = routingGraph.getOrCreate(node);
                } catch (RuntimeException e) {
                    // Skip unsupported node intents (e.g., interface nodes outside RWRoute scope)
                    continue;
                }
                if (!idMap.containsKey(rnode)) {
                    int id = nodes.size();
                    idMap.put(rnode, id);
                    nodes.add(rnode);
                }
            }
        }
        long tNodes = System.nanoTime();

        int nodeCount = nodes.size();
        int[] edgeOffsets = new int[nodeCount + 1];
        long totalEdges = 0;
        for (int i = 0; i < nodeCount; ++i) {
            RouteNode rn = nodes.get(i);
            RouteNode[] children = rn.getChildren(routingGraph);
            int childCount = (children == null) ? 0 : children.length;
            totalEdges += childCount;
            edgeOffsets[i + 1] = (int) totalEdges;
        }
        if (totalEdges > Integer.MAX_VALUE) {
            throw new IllegalStateException("Edge count exceeds 32-bit limit: " + totalEdges);
        }
        int edgeCount = (int) totalEdges;
        long tEdges = System.nanoTime();

        int mappedConnections = 0;
        if (dumpConnectionsPath != null) {
            Map<NetWrapper, Integer> netIds = new IdentityHashMap<>();
            int nextNetId = 0;
            for (com.xilinx.rapidwright.rwroute.Connection conn : builder.getIndirectConnections()) {
                NetWrapper netWrapper = conn.getNetWrapper();
                if (!netIds.containsKey(netWrapper)) {
                    netIds.put(netWrapper, nextNetId++);
                    netWrapper.computeHPWLAndCenterCoordinates(routingGraph.nextLagunaColumn,
                            routingGraph.prevLagunaColumn);
                }
            }

            Path connPath = Paths.get(dumpConnectionsPath);
            Files.createDirectories(connPath.getParent() == null ? Paths.get(".") : connPath.getParent());
            List<String> connLines = new ArrayList<>();
            connLines.add("conn_id,net_id,net_name,net_conn_count,net_xcenter,net_ycenter,net_double_hpwl,source_id,sink_id,bbox_xmin,bbox_xmax,bbox_ymin,bbox_ymax,sink_type,sink_intent");
            for (com.xilinx.rapidwright.rwroute.Connection conn : builder.getIndirectConnections()) {
                RouteNode src = conn.getSourceRnode();
                RouteNode sink = conn.getSinkRnode();
                if (src == null || sink == null) {
                    continue;
                }
                Integer srcId = idMap.get(src);
                Integer sinkId = idMap.get(sink);
                if (srcId == null || sinkId == null) {
                    continue;
                }
                String netName = conn.getNet() != null ? conn.getNet().getName() : "";
                NetWrapper netWrapper = conn.getNetWrapper();
                Integer netId = netIds.get(netWrapper);
                if (netId == null) {
                    netId = -1;
                }
                connLines.add(conn.getId() + "," + netId + "," + netName + "," +
                        netWrapper.getConnections().size() + "," +
                        netWrapper.getXCenter() + "," + netWrapper.getYCenter() + "," +
                        netWrapper.getDoubleHpwl() + "," +
                        srcId + "," + sinkId + "," +
                        conn.getXMinBB() + "," + conn.getXMaxBB() + "," +
                        conn.getYMinBB() + "," + conn.getYMaxBB() + "," +
                        sink.getType().ordinal() + "," + sink.getIntentCode().ordinal());
                mappedConnections++;
            }
            Files.write(connPath, connLines);
        }

        Path outPath = Paths.get(outputBin);
        Files.createDirectories(outPath.getParent() == null ? Paths.get(".") : outPath.getParent());
        try (LEWriter writer = new LEWriter(new BufferedOutputStream(Files.newOutputStream(outPath)))) {
            Series series = device.getSeries();
            writer.writeInt(MAGIC);
            writer.writeInt(VERSION);
            writer.writeInt(series.ordinal());
            writer.writeInt(series == Series.Versal ? 1 : 0);
            writer.writeInt(lutRoutethru ? 1 : 0);
            writer.writeInt(timingDriven ? 1 : 0);
            writer.writeInt(device.getRows());
            writer.writeInt(device.getColumns());
            writer.writeInt(nodeCount);
            writer.writeInt(edgeCount);

            for (int x = 0; x < routingGraph.nextLagunaColumn.length; ++x) {
                writer.writeInt(routingGraph.nextLagunaColumn[x]);
            }
            for (int x = 0; x < routingGraph.prevLagunaColumn.length; ++x) {
                writer.writeInt(routingGraph.prevLagunaColumn[x]);
            }
            for (int y = 0; y < routingGraph.intYToSLRIndex.length; ++y) {
                writer.writeInt(routingGraph.intYToSLRIndex[y]);
            }

            for (int i = 0; i < nodeCount; ++i) {
                RouteNode rn = nodes.get(i);
                Tile tile = rn.getTile();
                TileTypeEnum tileType = tile.getTileTypeEnum();
                IntentCode intent = rn.getIntentCode();
                RouteNodeType type = rn.getType();
                int baseCost = (type == RouteNodeType.EXCLUSIVE_SOURCE) ? 0 : Float.floatToRawIntBits(rn.getBaseCost());
                writer.writeInt(tile.getTileXCoordinate());
                writer.writeInt(tile.getTileYCoordinate());
                writer.writeInt(tileType.ordinal());
                writer.writeInt(rn.getEndTileXCoordinate());
                writer.writeInt(rn.getEndTileYCoordinate());
                writer.writeInt(rn.getBeginTileXCoordinate());
                writer.writeInt(rn.getBeginTileYCoordinate());
                writer.writeInt(rn.getLength());
                writer.writeInt(type.ordinal());
                writer.writeInt(intent.ordinal());
                writer.writeInt(rn.getWireIndex());
                writer.writeInt(baseCost);
                writer.writeInt(Float.floatToRawIntBits(rn.getDelay()));
            }

            for (int i = 0; i < edgeOffsets.length; ++i) {
                writer.writeInt(edgeOffsets[i]);
            }
            for (int i = 0; i < nodeCount; ++i) {
                RouteNode rn = nodes.get(i);
                RouteNode[] children = rn.getChildren(routingGraph);
                if (children == null || children.length == 0) {
                    continue;
                }
                for (RouteNode child : children) {
                    Integer childId = idMap.get(child);
                    if (childId == null) {
                        throw new IllegalStateException("Missing child id for node " + child);
                    }
                    writer.writeInt(childId);
                }
            }
        }
        long tWrite = System.nanoTime();

        Path summaryPath = Paths.get(outputBin + ".summary.txt");
        List<String> lines = new ArrayList<>();
        lines.add("device=" + device.getName());
        lines.add("series=" + device.getSeries());
        lines.add("timingDriven=" + timingDriven);
        lines.add("lutRoutethru=" + lutRoutethru);
        lines.add("nodeCount=" + nodeCount);
        lines.add("edgeCount=" + edgeCount);
        lines.add("indirectConnections=" + builder.getIndirectConnections().size());
        lines.add("connectionsMapped=" + mappedConnections);
        lines.add(String.format(Locale.ROOT, "avgChildren=%.3f", nodeCount == 0 ? 0.0 : (double) edgeCount / nodeCount));
        lines.add("skipExcludedTiles=" + skipExcludedTiles);
        lines.add("skippedNodes=" + skippedTiles);
        lines.add(String.format(Locale.ROOT, "time_init_ms=%.2f", (tInit - tStart) / 1e6));
        lines.add(String.format(Locale.ROOT, "time_nodes_ms=%.2f", (tNodes - tInit) / 1e6));
        lines.add(String.format(Locale.ROOT, "time_edges_ms=%.2f", (tEdges - tNodes) / 1e6));
        lines.add(String.format(Locale.ROOT, "time_write_ms=%.2f", (tWrite - tEdges) / 1e6));
        int[] sampleIds = new int[] {0, nodeCount / 2, Math.max(0, nodeCount - 1)};
        for (int id : sampleIds) {
            if (id < 0 || id >= nodeCount) {
                continue;
            }
            RouteNode rn = nodes.get(id);
            RouteNode[] children = rn.getChildren(routingGraph);
            int childCount = children == null ? 0 : children.length;
            StringBuilder sb = new StringBuilder();
            sb.append("sample id=").append(id)
              .append(" tile=").append(rn.getTile().getName())
              .append(" wire=").append(rn.getWireIndex())
              .append(" end=(").append(rn.getEndTileXCoordinate()).append(",").append(rn.getEndTileYCoordinate()).append(")")
              .append(" type=").append(rn.getType())
              .append(" intent=").append(rn.getIntentCode())
              .append(" children=").append(childCount);
            lines.add(sb.toString());
        }
        Files.write(summaryPath, lines);

        System.out.println("INFO: Wrote graph to " + outputBin);
        System.out.println("INFO: Summary at " + summaryPath);
    }
}
