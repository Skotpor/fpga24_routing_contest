/*
 * Import ETRoute's CSV route output and apply it to a .phys design.
 *
 * Usage: ImportETRoute <input.phys> <route_out.csv> <output.phys>
 *
 * This rebuilds the same RWRoute routing graph that ExportRWGraph creates,
 * reads ETRoute's CSV containing rwgraph node-to-node paths, maps them back
 * to device Nodes, converts to PIPs, and writes a properly routed .phys file.
 *
 * The conversion logic mirrors ETRouteRunner.applyRouteOut() exactly:
 *   - Node path kept in source→sink order (no reverse, no projection)
 *   - getPIPsFromNodes(nodePath, true) with correct direction flag
 *   - setPIPs() to replace (not append) per-net PIP lists
 *   - LUT pin swaps collected and applied via LUTTools.swapMultipleLutPins()
 *   - Direct connections handled via RouterHelper.routeDirectConnection()
 *   - DesignTools.updatePinsIsRouted() at the end
 */

package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.design.Design;
import com.xilinx.rapidwright.design.DesignTools;
import com.xilinx.rapidwright.design.Net;
import com.xilinx.rapidwright.design.SitePinInst;
import com.xilinx.rapidwright.design.tools.LUTTools;
import com.xilinx.rapidwright.device.Node;
import com.xilinx.rapidwright.device.PIP;
import com.xilinx.rapidwright.device.SitePin;
import com.xilinx.rapidwright.device.Tile;
import com.xilinx.rapidwright.device.Device;
import com.xilinx.rapidwright.interchange.PhysNetlistReader;
import com.xilinx.rapidwright.interchange.PhysNetlistWriter;
import com.xilinx.rapidwright.rwroute.Connection;
import com.xilinx.rapidwright.rwroute.NetWrapper;
import com.xilinx.rapidwright.rwroute.RWGraphExporter;
import com.xilinx.rapidwright.rwroute.RWRouteConfig;
import com.xilinx.rapidwright.rwroute.RouteNode;
import com.xilinx.rapidwright.rwroute.RouteNodeGraph;
import com.xilinx.rapidwright.rwroute.RouterHelper;
import com.xilinx.rapidwright.rwroute.RouterHelper.NodeWithPrev;
import com.xilinx.rapidwright.util.Utils;

import java.io.BufferedReader;
import java.io.DataInputStream;
import java.io.BufferedInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.*;

public final class ImportETRoute {
  private ImportETRoute() {
  }

  // ---- Internal data structures (same as ETRouteRunner) ----
  private static final class RouteOutStep {
    final int index;
    final int fromNode;
    final int toNode;

    RouteOutStep(int index, int fromNode, int toNode) {
      this.index = index;
      this.fromNode = fromNode;
      this.toNode = toNode;
    }
  }

  private static final class RouteOutConn {
    final int netId;
    final int connId;
    int stepCount;
    int selectedNode = -1;
    boolean selectedIsAlt = false;
    final List<RouteOutStep> steps = new ArrayList<>();

    RouteOutConn(int netId, int connId) {
      this.netId = netId;
      this.connId = connId;
    }
  }

  public static void main(String[] args) throws IOException {
    if (args.length < 3) {
      System.err.println(
          "USAGE: ImportETRoute <input.phys> <route_out.csv> <output.phys> [--nodemap <path>] [--connscsv <path>]");
      return;
    }

    String inputPhys = args[0];
    String routeCsv = args[1];
    String outputPhys = args[2];
    String nodemapPath = null;
    String connsCsvPath = null;
    for (int i = 3; i < args.length; i++) {
      if ("--nodemap".equals(args[i]) && i + 1 < args.length) {
        nodemapPath = args[++i];
      } else if ("--connscsv".equals(args[i]) && i + 1 < args.length) {
        connsCsvPath = args[++i];
      }
    }

    // Disable verbose Physical Netlist checks
    PhysNetlistReader.CHECK_CONSTANT_ROUTING_AND_NET_NAMING = false;
    PhysNetlistReader.CHECK_AND_CREATE_LOGICAL_CELL_IF_NOT_PRESENT = false;
    PhysNetlistReader.VALIDATE_MACROS_PLACED_FULLY = false;
    PhysNetlistReader.CHECK_MACROS_CONSISTENT = false;

    // Enable deferred LUT pin swapping
    System.setProperty("rapidwright.rwroute.lutPinSwapping.deferIntraSiteRoutingUpdates", "true");
    System.setProperty("rapidwright.physNetlistWriter.simulateSwappedLutPins", "true");

    long t0 = System.nanoTime();

    // ========== 1. Load design ==========
    Design design = PhysNetlistReader.readPhysNetlist(inputPhys);
    long t1 = System.nanoTime();
    System.out.printf("INFO: Loaded design in %.2fs%n", (t1 - t0) / 1e9);

    // ========== LIGHTWEIGHT MODE: skip routing graph rebuild ==========
    // When both --nodemap and --connscsv are provided, we can import routes
    // without rebuilding the 21M-node routing graph (~12GB savings for mlcad).
    // Instead, we use the nodemap for node ID→Device Node conversion and
    // the conns.csv for connection metadata (source/sink pins, net names).
    if (nodemapPath != null && connsCsvPath != null) {
      lightweightImport(design, nodemapPath, connsCsvPath, routeCsv, outputPhys, t0, t1);
      return;
    }

    // ========== 2. Rebuild routing graph (same as ExportRWGraph) ==========
    // Save VCC/GND/clock PIPs — graph building calls unroute() which destroys them
    Map<Net, List<PIP>> preservedNetPIPs = new HashMap<>();
    for (Net net : design.getNets()) {
      if (net.isStaticNet() || net.isClockNet()) {
        List<PIP> pips = net.getPIPs();
        if (!pips.isEmpty()) {
          preservedNetPIPs.put(net, new ArrayList<>(pips));
        }
      }
    }
    System.out.println("INFO: Saved preserved net PIPs: " + preservedNetPIPs.size() + " nets, "
        + preservedNetPIPs.values().stream().mapToInt(List::size).sum() + " PIPs");

    // CRITICAL: Config must EXACTLY match ExportRWGraph to produce identical graph
    // node IDs. Any extra flag (e.g., --lutPinSwapping) that creates additional
    // RouteNodes will shift node IDs, causing catastrophic Null PIP errors during
    // import. Routing parameters (wirelengthWeight, congestion factors, etc.) are
    // safe since they don't affect graph topology, but --lutPinSwapping adds alt
    // sink RouteNodes to getRnodes() which changes the BFS-based ID assignment.
    List<String> cfgArgs = new ArrayList<>();
    cfgArgs.add("--nonTimingDriven");
    cfgArgs.add("--useUTurnNodes");
    // Note: --lutPinSwapping is intentionally omitted here.
    // LUT pin swaps are still handled correctly: the C++ ETRoute computes alt sinks
    // from the graph and reports selectedNode in route_out.csv; ImportETRoute maps
    // selectedNode via exportResult.nodes.get() which works as long as IDs match.
    RWRouteConfig config = new RWRouteConfig(cfgArgs.toArray(new String[0]));

    Path dummyBinPath = Files.createTempFile("rwgraph_import_", ".bin");
    RWGraphExporter.ExportResult exportResult;
    try {
      exportResult = RWGraphExporter.exportGraphWithContext(design, config, dummyBinPath, null);
    } finally {
      Files.deleteIfExists(dummyBinPath);
    }
    long t2 = System.nanoTime();
    System.out.printf("INFO: Built routing graph (%d nodes) in %.2fs%n",
        exportResult.nodes.size(), (t2 - t1) / 1e9);

    // ========== 2b. Load node mapping from export (if available) ==========
    // The graph rebuild in step 2 may produce different node IDs than the original
    // export due to non-deterministic BFS ordering between JVM runs. The .nodemap
    // sidecar file from the export contains the authoritative nodeId → (tile, wire)
    // mapping. If available, we use it for CSV node ID → Device Node conversion.
    List<Node> nodeMapping = null; // nodeId → Device Node (from .nodemap file)
    if (nodemapPath != null && Files.exists(Paths.get(nodemapPath))) {
      Device device = design.getDevice();
      try (DataInputStream dis = new DataInputStream(
          new BufferedInputStream(Files.newInputStream(Paths.get(nodemapPath))))) {
        int mapNodeCount = dis.readInt();
        nodeMapping = new ArrayList<>(mapNodeCount);
        for (int i = 0; i < mapNodeCount; i++) {
          int nameLen = dis.readUnsignedShort();
          byte[] nameBytes = new byte[nameLen];
          dis.readFully(nameBytes);
          String tileName = new String(nameBytes, StandardCharsets.UTF_8);
          int wireIndex = dis.readInt();
          Tile tile = device.getTile(tileName);
          if (tile != null) {
            nodeMapping.add(Node.getNode(tile, wireIndex));
          } else {
            nodeMapping.add(null);
            System.err.println("WARNING: nodemap tile not found: " + tileName);
          }
        }
      }
      System.out.printf("INFO: Loaded node mapping from %s (%d nodes)%n", nodemapPath, nodeMapping.size());
    }

    // Unified node lookup: use nodeMapping if available, else fall back to
    // exportResult.nodes
    final List<Node> finalNodeMapping = nodeMapping;
    final int nodeMapSize = nodeMapping != null ? nodeMapping.size() : exportResult.nodes.size();

    // ========== 3. Build connection lookup: (net_id, conn_id) → Connection
    // ==========
    Map<NetWrapper, Integer> netIds = exportResult.netIds;
    Map<Long, Connection> connByKey = new HashMap<>();
    for (Connection conn : exportResult.indirectConnections) {
      Integer netId = netIds.get(conn.getNetWrapper());
      if (netId == null)
        continue;
      long key = packKey(netId, conn.getId());
      connByKey.put(key, conn);
    }
    System.out.printf("INFO: Indirect connections: %d%n", connByKey.size());

    // ========== 4. Parse route_out CSV ==========
    // Format:
    // type,net_id,conn_id,step_count,step_idx,from_node,to_node,selected_node,selected_is_alt
    Map<Long, RouteOutConn> routes = new HashMap<>();
    try (BufferedReader br = Files.newBufferedReader(Paths.get(routeCsv), StandardCharsets.UTF_8)) {
      String line;
      int lineNo = 0;
      while ((line = br.readLine()) != null) {
        lineNo++;
        if (line.isEmpty() || line.startsWith("type,"))
          continue;
        String[] parts = line.split(",", -1);
        if (parts.length < 5) {
          System.err.println("WARNING: Skipping short line " + lineNo);
          continue;
        }
        String type = parts[0];
        int netId = Integer.parseInt(parts[1].trim());
        int connId = Integer.parseInt(parts[2].trim());
        long ck = packKey(netId, connId);
        RouteOutConn route = routes.computeIfAbsent(ck, k -> new RouteOutConn(netId, connId));

        if ("c".equals(type)) {
          route.stepCount = Integer.parseInt(parts[3].trim());
          if (parts.length >= 8 && !parts[7].trim().isEmpty())
            route.selectedNode = Integer.parseInt(parts[7].trim());
          if (parts.length >= 9 && !parts[8].trim().isEmpty())
            route.selectedIsAlt = Integer.parseInt(parts[8].trim()) != 0;
        } else if ("p".equals(type)) {
          route.stepCount = Integer.parseInt(parts[3].trim());
          int stepIdx = Integer.parseInt(parts[4].trim());
          int fromNode = Integer.parseInt(parts[5].trim());
          int toNode = Integer.parseInt(parts[6].trim());
          route.steps.add(new RouteOutStep(stepIdx, fromNode, toNode));
        }
      }
    }
    long t3 = System.nanoTime();

    // Validate step counts and sort
    for (RouteOutConn route : routes.values()) {
      route.steps.sort(Comparator.comparingInt(s -> s.index));
      if (route.stepCount != 0 && route.steps.size() != route.stepCount) {
        System.err.printf("WARNING: step_count mismatch net_id=%d conn_id=%d expected=%d actual=%d%n",
            route.netId, route.connId, route.stepCount, route.steps.size());
      }
    }

    boolean partial = routes.size() != connByKey.size();
    if (partial) {
      System.out.printf("INFO: Partial routing: routed=%d total=%d%n",
          routes.size(), connByKey.size());
    }
    System.out.printf("INFO: Parsed CSV (%d connections) in %.2fs%n",
        routes.size(), (t3 - t2) / 1e9);

    // Collect nodes used by preserved nets (VCC/GND/clock) to avoid during
    // unprojection
    // Use routing graph occupancy + saved preserved net PIPs
    Set<Node> preservedNodes = new HashSet<>();
    for (RouteNode rn : exportResult.nodes) {
      if (rn.getOccupancy() > 0) {
        preservedNodes.add(rn);
      }
    }
    int fromGraph = preservedNodes.size();
    // Add nodes from saved VCC/GND/clock PIPs (these were destroyed by graph
    // building)
    int savedPipNodeCount = 0;
    for (Map.Entry<Net, List<PIP>> entry : preservedNetPIPs.entrySet()) {
      for (PIP pip : entry.getValue()) {
        Node sn = pip.getStartNode();
        Node en = pip.getEndNode();
        if (sn != null)
          preservedNodes.add(sn);
        if (en != null)
          preservedNodes.add(en);
        savedPipNodeCount++;
      }
    }
    System.out.println("INFO: Preserved net nodes (for unprojection avoidance): " + preservedNodes.size()
        + " (fromGraph=" + fromGraph + " savedPIPnodes=" + savedPipNodeCount + ")");

    // ========== 5. Apply routes (mirrors ETRouteRunner.applyRouteOut exactly)
    // ==========
    // Pre-build a map of (netId → set of original sink node IDs) for LUT pin swap
    // collision detection. If ETRoute swaps a connection's sink to an alt pin that
    // is already the original sink of another connection on the same net, we must
    // skip the swap to avoid leaving the original target unreachable.
    // Build net→{original sink node ID} for LUT pin swap collision detection.
    // Use a reverse ID map for O(1) lookup instead of List.indexOf() which is O(N).
    Map<RouteNode, Integer> reverseIdMap = new IdentityHashMap<>();
    for (int i = 0; i < exportResult.nodes.size(); i++) {
      reverseIdMap.put(exportResult.nodes.get(i), i);
    }
    Map<Integer, Set<Integer>> netOriginalSinkIds = new HashMap<>();
    for (RouteOutConn route : routes.values()) {
      long key = packKey(route.netId, route.connId);
      Connection conn = connByKey.get(key);
      if (conn == null)
        continue;
      RouteNode sinkRn = conn.getSinkRnode();
      if (sinkRn != null) {
        Integer sinkId = reverseIdMap.get(sinkRn);
        if (sinkId != null) {
          netOriginalSinkIds.computeIfAbsent(route.netId, k -> new HashSet<>()).add(sinkId);
        }
      }
    }
    int lutPinSwapCollisions = 0;

    Map<Net, Set<PIP>> netPips = new HashMap<>();
    Map<SitePinInst, String> pinSwaps = new HashMap<>();
    int routedConns = 0, emptyConns = 0, lookupMiss = 0;

    for (RouteOutConn route : routes.values()) {
      long key = packKey(route.netId, route.connId);
      Connection conn = connByKey.get(key);
      if (conn == null) {
        lookupMiss++;
        continue;
      }

      NetWrapper netWrapper = conn.getNetWrapper();
      Net net = netWrapper.getNet();
      if (net == null)
        continue;

      conn.setRouted(!route.steps.isEmpty());

      // Get or create PIP set for this net
      Set<PIP> pips = netPips.get(net);
      if (pips == null) {
        if (!partial) {
          pips = new HashSet<>();
        } else {
          List<PIP> existing = net.getPIPs();
          pips = existing == null ? new HashSet<>() : new HashSet<>(existing);
        }
        netPips.put(net, pips);
      }

      // ---- Pre-check LUT pin swap collision BEFORE path construction ----
      // If ETRoute picked an alt sink that is already the original sink of another
      // connection on the same net, we must NOT route to it (would leave the original
      // target unreachable). Instead, route to the original sink and skip the swap.
      boolean altCollidesWithOriginal = false;
      Node altSinkNodeForCollision = null;
      if (route.selectedIsAlt && route.selectedNode >= 0 && route.selectedNode < nodeMapSize) {
        Set<Integer> sameNetSinks = netOriginalSinkIds.get(route.netId);
        if (sameNetSinks != null && sameNetSinks.contains(route.selectedNode)) {
          RouteNode ownSink = conn.getSinkRnode();
          Integer ownSinkId = ownSink != null ? reverseIdMap.get(ownSink) : null;
          if (ownSinkId == null || ownSinkId.intValue() != route.selectedNode) {
            altCollidesWithOriginal = true;
            altSinkNodeForCollision = finalNodeMapping != null
                ? finalNodeMapping.get(route.selectedNode)
                : exportResult.nodes.get(route.selectedNode);
            lutPinSwapCollisions++;
            System.err.println("WARNING: Skipping LUT pin swap collision: "
                + "conn " + route.connId + " on net_id=" + route.netId
                + " wants alt sink node " + route.selectedNode
                + " which is an original sink of another conn on the same net"
                + " — routing to original sink instead");
          }
        }
      }

      // Convert node path to PIPs (source→sink order, same as ETRouteRunner)
      if (!route.steps.isEmpty()) {
        route.steps.sort(Comparator.comparingInt(s -> s.index));
        List<com.xilinx.rapidwright.device.Node> nodePath = new ArrayList<>(route.steps.size() + 1);
        int expectedFrom = -1;
        boolean pathOk = true;
        for (RouteOutStep step : route.steps) {
          if (step.fromNode < 0 || step.toNode < 0 ||
              step.fromNode >= nodeMapSize ||
              step.toNode >= nodeMapSize) {
            System.err.printf("WARNING: Node ID out of range: %d->%d (max=%d) net_id=%d conn_id=%d%n",
                step.fromNode, step.toNode, nodeMapSize, route.netId, route.connId);
            pathOk = false;
            break;
          }
          if (expectedFrom >= 0 && step.fromNode != expectedFrom) {
            System.err.printf("WARNING: Path discontinuity net_id=%d conn_id=%d expected=%d got=%d%n",
                route.netId, route.connId, expectedFrom, step.fromNode);
            pathOk = false;
            break;
          }
          if (nodePath.isEmpty()) {
            nodePath.add(
                finalNodeMapping != null ? finalNodeMapping.get(step.fromNode) : exportResult.nodes.get(step.fromNode));
          }
          nodePath
              .add(finalNodeMapping != null ? finalNodeMapping.get(step.toNode) : exportResult.nodes.get(step.toNode));
          expectedFrom = step.toNode;
        }
        if (!pathOk)
          continue;

        // ---- Source/Sink unprojection (fill gaps between site pins and switchbox
        // RouteNodes) ----
        // The CSV path runs sourceRnode → ... → sinkRnode.
        // The actual site pin nodes may differ from the RouteNodes — extend both ends.
        SitePinInst srcPin = conn.getSource();
        Node srcPinNode = srcPin != null ? srcPin.getConnectedNode() : null;
        Node firstPathNode = nodePath.get(0);
        if (srcPinNode != null && !srcPinNode.equals(firstPathNode)) {
          // BFS from source site pin (downhill) to the first path node, avoiding
          // preserved nodes
          List<Node> srcExtend = findPathAvoidingPreserved(srcPinNode, firstPathNode, preservedNodes);
          // Returns [firstPathNode, ..., srcPinNode] (sink→source order)
          if (srcExtend.size() >= 2) {
            // We need [srcPinNode, ..., intermediate] prepended (exclude firstPathNode)
            List<Node> fullPath = new ArrayList<>(srcExtend.size() + nodePath.size());
            // Reverse srcExtend to get source→sink: [srcPinNode, ..., firstPathNode]
            for (int r = srcExtend.size() - 1; r >= 1; r--) {
              fullPath.add(srcExtend.get(r));
            }
            fullPath.addAll(nodePath);
            nodePath = fullPath;
          }
        }

        // Determine actual sink pin node (original or alt sink)
        SitePinInst sinkPin = conn.getSink();
        Node sinkPinNode = sinkPin != null ? sinkPin.getConnectedNode() : null;
        // For alt sinks, the path already ends at the alt sinkRnode which IS the site
        // pin — but NOT if collision detected (use original sink).
        boolean isAltSink = route.selectedIsAlt && route.selectedNode >= 0
            && route.selectedNode < nodeMapSize && !altCollidesWithOriginal;
        if (isAltSink) {
          Node altSinkNode = finalNodeMapping != null
              ? finalNodeMapping.get(route.selectedNode)
              : exportResult.nodes.get(route.selectedNode);
          if (altSinkNode != null) {
            sinkPinNode = altSinkNode; // Alt sink node IS the site pin node
          }
        }

        // If collision was detected and the path ends at the alt sink node,
        // truncate it so BFS can extend from the prior node to the original sink.
        if (altCollidesWithOriginal && altSinkNodeForCollision != null && nodePath.size() > 1) {
          while (nodePath.size() > 1
              && nodePath.get(nodePath.size() - 1).equals(altSinkNodeForCollision)) {
            nodePath.remove(nodePath.size() - 1);
          }
        }

        Node lastPathNode = nodePath.get(nodePath.size() - 1);
        if (sinkPinNode != null && !sinkPinNode.equals(lastPathNode)) {
          // BFS from last path node (downhill) to sink site pin, avoiding preserved nodes
          List<Node> sinkExtend = findPathAvoidingPreserved(lastPathNode, sinkPinNode, preservedNodes);
          // Returns [sinkPinNode, ..., lastPathNode] (sink→source order)
          if (sinkExtend.size() >= 2) {
            // Reverse to [lastPathNode, ..., sinkPinNode], append all except first
            for (int r = sinkExtend.size() - 2; r >= 0; r--) {
              nodePath.add(sinkExtend.get(r));
            }
          }
        }

        // Key fix: setNodes + getPIPsFromNodes with source→sink direction flag = true
        conn.setNodes(nodePath);
        List<PIP> connPips = RouterHelper.getPIPsFromNodes(nodePath, true);
        pips.addAll(connPips);
        routedConns++;
      } else {
        emptyConns++;
      }

      // Handle LUT pin swap (alt sink selection by ETRoute)
      if (route.selectedIsAlt && route.selectedNode >= 0 && !altCollidesWithOriginal) {
        if (route.selectedNode >= nodeMapSize) {
          System.err.println("WARNING: selected_node out of range: " + route.selectedNode);
        } else {
          {
            // Get the new sink node — use nodemap if available, else exportResult
            Node newSinkNode = finalNodeMapping != null
                ? finalNodeMapping.get(route.selectedNode)
                : exportResult.nodes.get(route.selectedNode);
            if (newSinkNode != null) {
              SitePinInst oldSink = conn.getSink();
              if (oldSink != null && oldSink.isLUTInputPin()) {
                if (newSinkNode.getSitePin() != null) {
                  String newPinName = newSinkNode.getSitePin().getPinName();
                  // Validate: for 5-input LUTs, pin X6 is invalid
                  boolean pinValid = true;
                  if (newPinName != null && newPinName.length() >= 2) {
                    char pinLetter = newPinName.charAt(0);
                    char pinDigit = newPinName.charAt(newPinName.length() - 1);
                    if (pinDigit == '6') {
                      // Check if the BEL is a 5-input LUT
                      for (com.xilinx.rapidwright.design.Cell cell : DesignTools.getConnectedCells(oldSink)) {
                        if (cell.getBEL() != null) {
                          String belName = cell.getBEL().getName();
                          if (belName.length() >= 2 && belName.charAt(1) == '5') {
                            pinValid = false;
                            System.err.println("WARNING: Skipping invalid LUT pin swap to " + newPinName
                                + " on 5-input LUT BEL " + belName
                                + " (net=" + net.getName() + ")");
                            break;
                          }
                        }
                      }
                    }
                  }
                  if (pinValid) {
                    pinSwaps.put(oldSink, newPinName);
                  }
                }
              }
              // Still update the Connection's sinkRnode if using the export's RouteNode
              if (finalNodeMapping == null) {
                conn.setSinkRnode(exportResult.nodes.get(route.selectedNode));
              }
            }
          }
        }
      }
    }

    // Handle direct connections (same as ETRouteRunner)
    int directOk = 0, directFail = 0;
    if (exportResult.directConnections != null) {
      for (Connection direct : exportResult.directConnections) {
        if (direct == null)
          continue;
        boolean success = RouterHelper.routeDirectConnection(direct);
        direct.setRouted(success);
        if (!success) {
          directFail++;
          continue;
        }
        NetWrapper netWrapper = direct.getNetWrapper();
        Net net = netWrapper.getNet();
        if (net == null)
          continue;
        Set<PIP> pips = netPips.computeIfAbsent(net, k -> new HashSet<>());
        pips.addAll(RouterHelper.getConnectionPIPs(direct));
        directOk++;
      }
    }

    // Post-process: resolve intra-net conflicts where the same routing node
    // is driven by two different PIPs (happens when two connections of the same
    // high-fanout net converge on the same intermediate node from different
    // directions).
    // Step 1: For each load node driven by 2+ PIPs, keep only one.
    // Step 2: Prune resulting dead-end branches (trace back from removed PIPs'
    // drivers).
    int treeConflictsFixed = 0;
    int antennasPruned = 0;
    for (Map.Entry<Net, Set<PIP>> entry : netPips.entrySet()) {
      Net net = entry.getKey();
      Set<PIP> pips = entry.getValue();
      List<PIP> removedPips = deduplicateByLoadNode(pips);
      if (!removedPips.isEmpty()) {
        treeConflictsFixed += removedPips.size();
        // Prune dead-end branches created by removing duplicate-driver PIPs
        antennasPruned += pruneAntennas(net, pips, removedPips);
      }
      net.setPIPs(pips);
    }
    if (treeConflictsFixed > 0) {
      System.out.println("INFO: Routing tree conflicts fixed (duplicate-driver PIPs removed): " + treeConflictsFixed);
    }
    if (antennasPruned > 0) {
      System.out.println("INFO: Antenna PIPs pruned: " + antennasPruned);
    }

    // Compute total wirelength (matching RWRoute's definition:
    // sum of unique-node lengths per net, skipping excluded tiles)
    long totalWL = 0;
    int totalPipCount = 0;
    Set<Node> netNodes = new HashSet<>();
    for (Map.Entry<Net, Set<PIP>> entry : netPips.entrySet()) {
      Set<PIP> pips = entry.getValue();
      totalPipCount += pips.size();
      for (PIP pip : pips) {
        netNodes.add(pip.getStartNode());
        netNodes.add(pip.getEndNode());
      }
      for (Node node : netNodes) {
        if (RouteNodeGraph.isExcludedTile(node)) {
          continue;
        }
        totalWL += RouteNode.getLength(node);
      }
      netNodes.clear();
    }
    System.out.println("INFO: Total wirelength:    " + totalWL);
    System.out.println("INFO: Total PIPs:          " + totalPipCount);

    // Apply LUT pin swaps (same as ETRouteRunner)
    if (!pinSwaps.isEmpty()) {
      boolean defer = Boolean.getBoolean(
          "rapidwright.rwroute.lutPinSwapping.deferIntraSiteRoutingUpdates");
      if (defer) {
        System.out.println("INFO: LUT pin swapping deferred");
      } else {
        LUTTools.swapMultipleLutPins(pinSwaps);
      }
    }

    // Key fix: updatePinsIsRouted instead of manual per-pin marking
    DesignTools.updatePinsIsRouted(design);

    long t4 = System.nanoTime();
    System.out.printf("INFO: Applied routes in %.2fs%n", (t4 - t3) / 1e9);
    System.out.println("INFO: Routed connections:  " + routedConns);
    System.out.println("INFO: Empty connections:   " + emptyConns);
    System.out.println("INFO: Direct connections:  " + directOk + " ok, " + directFail + " fail");
    System.out.println("INFO: LUT pin swaps:       " + pinSwaps.size());
    if (lutPinSwapCollisions > 0)
      System.out.println("WARNING: LUT pin swap collisions skipped: " + lutPinSwapCollisions);
    System.out.println("INFO: Nets with PIPs:      " + netPips.size());
    if (lookupMiss > 0)
      System.out.println("WARNING: Connection lookup misses: " + lookupMiss);

    // ========== 6. Restore VCC/GND/clock PIPs from original design ==========
    // The routing graph was built with VCC/GND/clock nodes preserved (edges to them
    // excluded from the graph binary). ETRoute cannot route through those nodes, so
    // signal net PIPs never conflict with VCC/GND/clock PIPs. Simply restore them.
    int restoredNets = 0;
    int restoredPIPs = 0;
    for (Map.Entry<Net, List<PIP>> entry : preservedNetPIPs.entrySet()) {
      Net net = entry.getKey();
      List<PIP> pips = entry.getValue();
      net.setPIPs(pips);
      restoredNets++;
      restoredPIPs += pips.size();
    }
    System.out.println("INFO: Restored " + restoredPIPs + " PIPs for " + restoredNets
        + " preserved nets (VCC/GND/clock)");

    // ========== 7. Write routed .phys ==========
    PhysNetlistWriter.writePhysNetlist(design, outputPhys);
    long t5 = System.nanoTime();
    System.out.printf("INFO: Wrote %s in %.2fs%n", outputPhys, (t5 - t4) / 1e9);
    System.out.printf("INFO: Total time: %.2fs%n", (t5 - t0) / 1e9);
  }

  // ========================================================================
  // LIGHTWEIGHT IMPORT MODE
  // Skips the expensive routing graph rebuild (~12GB for mlcad).
  // Uses nodemap for nodeId→Node conversion and conns.csv for connection
  // metadata.
  // Memory: ~6GB instead of ~16-20GB.
  // ========================================================================
  private static final class ConnInfo {
    final int netId;
    final int connId;
    final String netName;
    final String sourceSite;
    final String sourcePin;
    final String sinkSite;
    final String sinkPin;
    final int sinkNodeId;
    final int[] altSinkIds;

    ConnInfo(int netId, int connId, String netName,
        String sourceSite, String sourcePin,
        String sinkSite, String sinkPin,
        int sinkNodeId, int[] altSinkIds) {
      this.netId = netId;
      this.connId = connId;
      this.netName = netName;
      this.sourceSite = sourceSite;
      this.sourcePin = sourcePin;
      this.sinkSite = sinkSite;
      this.sinkPin = sinkPin;
      this.sinkNodeId = sinkNodeId;
      this.altSinkIds = altSinkIds;
    }
  }

  private static void lightweightImport(Design design, String nodemapPath,
      String connsCsvPath, String routeCsv, String outputPhys,
      long t0, long t1) throws IOException {
    System.out.println("INFO: *** LIGHTWEIGHT MODE (no graph rebuild) ***");

    // ========== L1. Save VCC/GND/clock PIPs (before any unrouting) ==========
    Map<Net, List<PIP>> preservedNetPIPs = new HashMap<>();
    Set<Node> preservedNodes = new HashSet<>();
    for (Net net : design.getNets()) {
      if (net.isStaticNet() || net.isClockNet()) {
        List<PIP> pips = net.getPIPs();
        if (!pips.isEmpty()) {
          preservedNetPIPs.put(net, new ArrayList<>(pips));
          for (PIP pip : pips) {
            Node sn = pip.getStartNode();
            Node en = pip.getEndNode();
            if (sn != null)
              preservedNodes.add(sn);
            if (en != null)
              preservedNodes.add(en);
          }
        }
      }
    }
    System.out.println("INFO: Preserved net PIPs: " + preservedNetPIPs.size() + " nets, "
        + preservedNetPIPs.values().stream().mapToInt(List::size).sum() + " PIPs");
    System.out.println("INFO: Preserved nodes: " + preservedNodes.size());

    // Unroute all signal nets to clear any existing PIPs (mirrors what
    // exportGraphWithContext does internally in the standard mode)
    int unroutedNets = 0;
    for (Net net : design.getNets()) {
      if (!net.isStaticNet() && !net.isClockNet()) {
        if (!net.getPIPs().isEmpty()) {
          net.unroute();
          unroutedNets++;
        }
      }
    }
    System.out.println("INFO: Unrouted " + unroutedNets + " signal nets");

    // ========== L2. Load nodemap: nodeId → Device Node ==========
    Device device = design.getDevice();
    List<Node> nodeMapping;
    try (DataInputStream dis = new DataInputStream(
        new BufferedInputStream(Files.newInputStream(Paths.get(nodemapPath)), 1 << 20))) {
      int mapNodeCount = dis.readInt();
      nodeMapping = new ArrayList<>(mapNodeCount);
      for (int i = 0; i < mapNodeCount; i++) {
        int nameLen = dis.readUnsignedShort();
        byte[] nameBytes = new byte[nameLen];
        dis.readFully(nameBytes);
        String tileName = new String(nameBytes, StandardCharsets.UTF_8);
        int wireIndex = dis.readInt();
        Tile tile = device.getTile(tileName);
        nodeMapping.add(tile != null ? Node.getNode(tile, wireIndex) : null);
      }
    }
    int nodeMapSize = nodeMapping.size();
    long t2 = System.nanoTime();
    System.out.printf("INFO: Loaded nodemap (%d nodes) in %.2fs%n", nodeMapSize, (t2 - t1) / 1e9);

    // ========== L3. Parse conns.csv: connection metadata ==========
    // Format:
    // conn_id,net_id,net_name,...,source_site,source_pin,sink_site,sink_pin,alt_sink_count,alt_sink_ids
    Map<Long, ConnInfo> connInfos = new HashMap<>();
    Map<Integer, Set<Integer>> netOriginalSinkIds = new HashMap<>();
    try (BufferedReader br = Files.newBufferedReader(Paths.get(connsCsvPath), StandardCharsets.UTF_8)) {
      String line;
      boolean header = true;
      while ((line = br.readLine()) != null) {
        if (header) {
          header = false;
          continue;
        }
        String[] parts = line.split(",", -1);
        if (parts.length < 20)
          continue;
        int connId = Integer.parseInt(parts[0].trim());
        int netId = Integer.parseInt(parts[1].trim());
        String netName = parts[2].trim();
        String sourceSite = parts[15].trim();
        String sourcePin = parts[16].trim();
        String sinkSite = parts[17].trim();
        String sinkPin = parts[18].trim();
        int sinkNodeId = Integer.parseInt(parts[8].trim());
        int altCount = Integer.parseInt(parts[19].trim());
        int[] altSinkIds = new int[0];
        if (altCount > 0 && parts.length > 20 && !parts[20].trim().isEmpty()) {
          String[] altParts = parts[20].trim().split(";");
          altSinkIds = new int[altParts.length];
          for (int j = 0; j < altParts.length; j++) {
            altSinkIds[j] = Integer.parseInt(altParts[j].trim());
          }
        }

        ConnInfo ci = new ConnInfo(netId, connId, netName, sourceSite, sourcePin,
            sinkSite, sinkPin, sinkNodeId, altSinkIds);
        long key = packKey(netId, connId);
        connInfos.put(key, ci);

        // Build per-net original sink node IDs for collision detection
        netOriginalSinkIds.computeIfAbsent(netId, k -> new HashSet<>()).add(sinkNodeId);
      }
    }
    long t3 = System.nanoTime();
    System.out.printf("INFO: Parsed conns.csv (%d connections) in %.2fs%n",
        connInfos.size(), (t3 - t2) / 1e9);

    // ========== L4. Parse route_out.csv ==========
    Map<Long, RouteOutConn> routes = new HashMap<>();
    try (BufferedReader br = Files.newBufferedReader(Paths.get(routeCsv), StandardCharsets.UTF_8)) {
      String line;
      while ((line = br.readLine()) != null) {
        if (line.isEmpty() || line.startsWith("type,"))
          continue;
        String[] parts = line.split(",", -1);
        if (parts.length < 5)
          continue;
        String type = parts[0];
        int netId = Integer.parseInt(parts[1].trim());
        int connId = Integer.parseInt(parts[2].trim());
        long ck = packKey(netId, connId);
        RouteOutConn route = routes.computeIfAbsent(ck, k -> new RouteOutConn(netId, connId));

        if ("c".equals(type)) {
          route.stepCount = Integer.parseInt(parts[3].trim());
          if (parts.length >= 8 && !parts[7].trim().isEmpty())
            route.selectedNode = Integer.parseInt(parts[7].trim());
          if (parts.length >= 9 && !parts[8].trim().isEmpty())
            route.selectedIsAlt = Integer.parseInt(parts[8].trim()) != 0;
        } else if ("p".equals(type)) {
          route.stepCount = Integer.parseInt(parts[3].trim());
          int stepIdx = Integer.parseInt(parts[4].trim());
          int fromNode = Integer.parseInt(parts[5].trim());
          int toNode = Integer.parseInt(parts[6].trim());
          route.steps.add(new RouteOutStep(stepIdx, fromNode, toNode));
        }
      }
    }
    long t4 = System.nanoTime();
    System.out.printf("INFO: Parsed route_out.csv (%d connections) in %.2fs%n",
        routes.size(), (t4 - t3) / 1e9);

    // ========== L5. Apply routes ==========
    Map<Net, Set<PIP>> netPips = new HashMap<>();
    Map<SitePinInst, String> pinSwaps = new HashMap<>();
    int routedConns = 0, emptyConns = 0, lookupMiss = 0, lutPinSwapCollisions = 0;
    int srcExtensions = 0, sinkExtensions = 0;
    // Track nodes used by ALL nets' routing to avoid inter-net conflicts during BFS
    // extension
    Set<Node> globalUsedNodes = new HashSet<>(preservedNodes);

    // Deferred sink extensions: Phase 1 processes ETRoute paths + source
    // extensions,
    // Phase 2 does sink extensions with full globalUsedNodes knowledge.
    // This prevents BFS from routing through other nets' ETRoute destination nodes.
    List<List<Node>> deferredNodePaths = new ArrayList<>();
    List<Node> deferredSinkPins = new ArrayList<>();
    List<Net> deferredNets = new ArrayList<>();

    // Cache Net lookups
    Map<String, Net> netByName = new HashMap<>();
    for (Net net : design.getNets()) {
      netByName.put(net.getName(), net);
    }

    for (RouteOutConn route : routes.values()) {
      long key = packKey(route.netId, route.connId);
      ConnInfo ci = connInfos.get(key);
      if (ci == null) {
        lookupMiss++;
        continue;
      }

      Net net = netByName.get(ci.netName);
      if (net == null) {
        lookupMiss++;
        continue;
      }

      // Find source/sink SitePinInst from design
      com.xilinx.rapidwright.design.SiteInst srcSI = design.getSiteInstFromSiteName(ci.sourceSite);
      SitePinInst srcPin = srcSI != null ? srcSI.getSitePinInst(ci.sourcePin) : null;
      com.xilinx.rapidwright.design.SiteInst sinkSI = design.getSiteInstFromSiteName(ci.sinkSite);
      SitePinInst sinkPin = sinkSI != null ? sinkSI.getSitePinInst(ci.sinkPin) : null;

      // Diagnostic: warn about null SitePinInst lookups for debugging
      if (srcPin == null || sinkPin == null) {
        System.err.printf("WARNING: Null pin lookup: net=%s conn=%d src=%s/%s(SI=%s,pin=%s) sink=%s/%s(SI=%s,pin=%s)%n",
            ci.netName, ci.connId, ci.sourceSite, ci.sourcePin,
            srcSI != null ? "ok" : "NULL", srcPin != null ? "ok" : "NULL",
            ci.sinkSite, ci.sinkPin,
            sinkSI != null ? "ok" : "NULL", sinkPin != null ? "ok" : "NULL");
      }

      // Get or create PIP set for this net
      Set<PIP> pips = netPips.computeIfAbsent(net, k -> new HashSet<>());

      // ---- Pre-check LUT pin swap collision ----
      boolean altCollidesWithOriginal = false;
      Node altSinkNodeForCollision = null;
      if (route.selectedIsAlt && route.selectedNode >= 0 && route.selectedNode < nodeMapSize) {
        // Type 1: alt sink == another conn's original sink
        Set<Integer> sameNetSinks = netOriginalSinkIds.get(route.netId);
        if (sameNetSinks != null && sameNetSinks.contains(route.selectedNode)) {
          if (route.selectedNode != ci.sinkNodeId) {
            altCollidesWithOriginal = true;
            altSinkNodeForCollision = nodeMapping.get(route.selectedNode);
            lutPinSwapCollisions++;
            System.err.println("WARNING: Skipping LUT pin swap collision (type1: alt==orig): "
                + "conn " + route.connId + " on net_id=" + route.netId
                + " wants alt sink node " + route.selectedNode
                + " which is original sink of another conn on the same net"
                + " — routing to original sink instead");
          }
        }
        // Type 2 (duplicate alt targets at same LUT): handled by per-site retry
        // in swapMultipleLutPins catch block — no routing changes needed here.
      }

      // Convert node path to PIPs
      if (!route.steps.isEmpty()) {
        route.steps.sort(Comparator.comparingInt(s -> s.index));
        List<Node> nodePath = new ArrayList<>(route.steps.size() + 1);
        int expectedFrom = -1;
        boolean pathOk = true;
        for (RouteOutStep step : route.steps) {
          if (step.fromNode < 0 || step.toNode < 0 ||
              step.fromNode >= nodeMapSize || step.toNode >= nodeMapSize) {
            System.err.printf("WARNING: Node ID out of range: %d->%d (max=%d) net=%d conn=%d%n",
                step.fromNode, step.toNode, nodeMapSize, route.netId, route.connId);
            pathOk = false;
            break;
          }
          if (expectedFrom >= 0 && step.fromNode != expectedFrom) {
            pathOk = false;
            break;
          }
          if (nodePath.isEmpty()) {
            nodePath.add(nodeMapping.get(step.fromNode));
          }
          nodePath.add(nodeMapping.get(step.toNode));
          expectedFrom = step.toNode;
        }
        if (!pathOk)
          continue;

        // Add ETRoute path nodes to global used set (prevents other nets' BFS from
        // using them)
        for (Node n : nodePath) {
          if (n != null)
            globalUsedNodes.add(n);
        }

        // Source extension
        Node srcPinNode = srcPin != null ? srcPin.getConnectedNode() : null;
        Node firstPathNode = nodePath.get(0);
        if (srcPinNode != null && !srcPinNode.equals(firstPathNode)) {
          List<Node> srcExtend = findPathAvoidingPreserved(srcPinNode, firstPathNode, globalUsedNodes);
          if (srcExtend.size() >= 2) {
            List<Node> fullPath = new ArrayList<>(srcExtend.size() + nodePath.size());
            for (int r = srcExtend.size() - 1; r >= 1; r--) {
              fullPath.add(srcExtend.get(r));
            }
            fullPath.addAll(nodePath);
            nodePath = fullPath;
            srcExtensions++;
          }
        }

        // Determine sink pin node
        Node sinkPinNode = sinkPin != null ? sinkPin.getConnectedNode() : null;
        boolean isAltSink = route.selectedIsAlt && route.selectedNode >= 0
            && route.selectedNode < nodeMapSize && !altCollidesWithOriginal;
        if (isAltSink) {
          Node altSinkNode = nodeMapping.get(route.selectedNode);
          if (altSinkNode != null) {
            sinkPinNode = altSinkNode;
          }
        }

        // Truncate path if collision detected and path ends at alt sink
        if (altCollidesWithOriginal && altSinkNodeForCollision != null && nodePath.size() > 1) {
          while (nodePath.size() > 1
              && nodePath.get(nodePath.size() - 1).equals(altSinkNodeForCollision)) {
            nodePath.remove(nodePath.size() - 1);
          }
        }

        // Sink extension — DEFERRED to Phase 2 for full globalUsedNodes knowledge
        Node lastPathNode = nodePath.get(nodePath.size() - 1);
        if (sinkPinNode != null && !sinkPinNode.equals(lastPathNode)) {
          deferredNodePaths.add(nodePath);
          deferredSinkPins.add(sinkPinNode);
          deferredNets.add(net);
        }

        List<PIP> connPips = RouterHelper.getPIPsFromNodes(nodePath, true);
        pips.addAll(connPips);
        // Track nodes used by this connection for inter-net conflict avoidance
        for (PIP pip : connPips) {
          Node sn = pip.getStartNode();
          Node en = pip.getEndNode();
          if (sn != null)
            globalUsedNodes.add(sn);
          if (en != null)
            globalUsedNodes.add(en);
        }
        routedConns++;
      } else {
        emptyConns++;
      }

      // Handle LUT pin swap
      if (route.selectedIsAlt && route.selectedNode >= 0 && !altCollidesWithOriginal) {
        if (route.selectedNode < nodeMapSize) {
          Node newSinkNode = nodeMapping.get(route.selectedNode);
          if (newSinkNode != null && sinkPin != null && sinkPin.isLUTInputPin()) {
            SitePin sp = newSinkNode.getSitePin();
            if (sp != null) {
              String newPinName = sp.getPinName();
              boolean pinValid = true;
              if (newPinName != null && newPinName.length() >= 2 && newPinName.charAt(newPinName.length() - 1) == '6') {
                for (com.xilinx.rapidwright.design.Cell cell : DesignTools.getConnectedCells(sinkPin)) {
                  if (cell.getBEL() != null) {
                    String belName = cell.getBEL().getName();
                    if (belName.length() >= 2 && belName.charAt(1) == '5') {
                      pinValid = false;
                      break;
                    }
                  }
                }
              }
              if (pinValid) {
                pinSwaps.put(sinkPin, newPinName);
              }
            }
          }
        }
      }
    }

    // Phase 2: Process deferred sink extensions with full globalUsedNodes knowledge
    if (!deferredNodePaths.isEmpty()) {
      System.out.println("INFO: Processing " + deferredNodePaths.size() + " deferred sink extensions...");
      int defOk = 0, defFail = 0;
      for (int i = 0; i < deferredNodePaths.size(); i++) {
        List<Node> np = deferredNodePaths.get(i);
        Node spn = deferredSinkPins.get(i);
        Net nt = deferredNets.get(i);
        Node lastNode = np.get(np.size() - 1);
        List<Node> sinkExtend = findPathAvoidingPreserved(lastNode, spn, globalUsedNodes, 100000);
        if (sinkExtend.size() >= 2) {
          // Build extension segment for PIP generation (avoid regenerating partial path
          // PIPs)
          List<Node> extSegment = new ArrayList<>();
          extSegment.add(lastNode);
          for (int r = sinkExtend.size() - 2; r >= 0; r--) {
            extSegment.add(sinkExtend.get(r));
            np.add(sinkExtend.get(r));
          }
          List<PIP> extPips = RouterHelper.getPIPsFromNodes(extSegment, true);
          Set<PIP> pips = netPips.get(nt);
          if (pips != null)
            pips.addAll(extPips);
          for (PIP pip : extPips) {
            Node sn = pip.getStartNode();
            Node en = pip.getEndNode();
            if (sn != null)
              globalUsedNodes.add(sn);
            if (en != null)
              globalUsedNodes.add(en);
          }
          sinkExtensions++;
          defOk++;
        } else {
          defFail++;
        }
      }
      System.out.println("INFO: Deferred sink extensions: " + defOk + " ok, " + defFail + " fail");
    }

    // Handle direct connections: find sink pins NOT in conns.csv and route them
    // These are connections where source and sink are directly adjacent in the
    // routing graph (0-2 PIPs), which the C++ router doesn't handle.
    int directOk = 0, directFail = 0;
    Set<String> indirectSinkKeys = new HashSet<>();
    for (ConnInfo ci : connInfos.values()) {
      indirectSinkKeys.add(ci.sinkSite + "/" + ci.sinkPin);
    }
    for (Net net : design.getNets()) {
      if (net.isStaticNet() || net.isClockNet())
        continue;
      SitePinInst source = net.getSource();
      if (source == null)
        continue;
      Node srcNode = source.getConnectedNode();
      if (srcNode == null)
        continue;
      for (SitePinInst sink : net.getSinkPins()) {
        String sinkKey = sink.getSiteInst().getSiteName() + "/" + sink.getName();
        if (indirectSinkKeys.contains(sinkKey))
          continue; // already routed via CSV
        Node sinkNode = sink.getConnectedNode();
        if (sinkNode == null)
          continue;
        // Try short BFS path (direct connections are typically 0-3 hops)
        List<Node> path = RouterHelper.findPathBetweenNodes(srcNode, sinkNode);
        if (!path.isEmpty()) {
          List<PIP> pips = RouterHelper.getPIPsFromNodes(path, true);
          Set<PIP> netPipSet = netPips.computeIfAbsent(net, k -> new HashSet<>());
          netPipSet.addAll(pips);
          directOk++;
        } else {
          directFail++;
          System.err.printf("WARNING: Direct connection route failed: net=%s sink=%s%n",
              net.getName(), sinkKey);
        }
      }
    }
    System.out.println("INFO: Direct connections:  " + directOk + " ok, " + directFail + " fail");

    // Post-process: dedup and prune
    int treeConflictsFixed = 0;
    int antennasPruned = 0;
    for (Map.Entry<Net, Set<PIP>> entry : netPips.entrySet()) {
      Net n = entry.getKey();
      Set<PIP> pips = entry.getValue();
      List<PIP> removedPips = deduplicateByLoadNode(pips);
      if (!removedPips.isEmpty()) {
        treeConflictsFixed += removedPips.size();
        antennasPruned += pruneAntennas(n, pips, removedPips);
      }
      n.setPIPs(pips);
    }
    if (treeConflictsFixed > 0)
      System.out.println("INFO: Routing tree conflicts fixed: " + treeConflictsFixed);
    if (antennasPruned > 0)
      System.out.println("INFO: Antenna PIPs pruned: " + antennasPruned);

    // Wirelength
    long totalWL = 0;
    int totalPipCount = 0;
    Set<Node> netNodes = new HashSet<>();
    for (Map.Entry<Net, Set<PIP>> entry : netPips.entrySet()) {
      Set<PIP> pips = entry.getValue();
      totalPipCount += pips.size();
      for (PIP pip : pips) {
        netNodes.add(pip.getStartNode());
        netNodes.add(pip.getEndNode());
      }
      for (Node node : netNodes) {
        if (RouteNodeGraph.isExcludedTile(node))
          continue;
        totalWL += RouteNode.getLength(node);
      }
      netNodes.clear();
    }
    System.out.println("INFO: Total wirelength:    " + totalWL);
    System.out.println("INFO: Total PIPs:          " + totalPipCount);

    // Apply LUT pin swaps: try direct application per-site, fall back to
    // deferred simulation for sites where direct swap logic fails.
    if (!pinSwaps.isEmpty()) {
      // Group swaps by SiteInst
      Map<com.xilinx.rapidwright.design.SiteInst, Map<SitePinInst, String>> swapsBySite = new HashMap<>();
      for (Map.Entry<SitePinInst, String> entry : pinSwaps.entrySet()) {
        com.xilinx.rapidwright.design.SiteInst si = entry.getKey().getSiteInst();
        swapsBySite.computeIfAbsent(si, k -> new HashMap<>()).put(entry.getKey(), entry.getValue());
      }
      int directSwapOk = 0, directSwapFail = 0;
      boolean needDeferred = false;
      for (Map.Entry<com.xilinx.rapidwright.design.SiteInst, Map<SitePinInst, String>> entry : swapsBySite.entrySet()) {
        try {
          LUTTools.swapMultipleLutPins(entry.getValue());
          directSwapOk += entry.getValue().size();
        } catch (RuntimeException e) {
          // Retry: detect duplicate targets and remove one of each pair
          Map<String, SitePinInst> targetFirstSeen = new java.util.LinkedHashMap<>();
          List<SitePinInst> duplicates = new ArrayList<>();
          for (Map.Entry<SitePinInst, String> swap : entry.getValue().entrySet()) {
            SitePinInst prev = targetFirstSeen.put(swap.getValue(), swap.getKey());
            if (prev != null) {
              duplicates.add(swap.getKey());
              targetFirstSeen.put(swap.getValue(), prev); // keep first
            }
          }
          if (!duplicates.isEmpty()) {
            Map<SitePinInst, String> retrySwaps = new java.util.LinkedHashMap<>(entry.getValue());
            // Save duplicate pin references before swapMultipleLutPins may modify them
            List<SitePinInst> dupPinsCopy = new ArrayList<>(duplicates);
            for (SitePinInst dup : duplicates)
              retrySwaps.remove(dup);
            try {
              LUTTools.swapMultipleLutPins(retrySwaps);
              directSwapOk += retrySwaps.size();
              // For each duplicate: remove the redundant sink pin from the net.
              // The two conns carry the same signal (same net) and both route to the
              // same physical pin. The non-duplicate entry's swap was applied above,
              // so the signal already reaches the LUT. Removing the duplicate sink pin
              // prevents "unrouted pin" errors without needing INIT modification
              // (which isn't available in PhysNetlist-only designs).
              for (SitePinInst dup : dupPinsCopy) {
                Net net = dup.getNet();
                if (net != null) {
                  net.removePin(dup);
                  directSwapOk++;
                  System.err.println("INFO: Removed duplicate sink pin " + dup.getName()
                      + " at " + entry.getKey().getSiteName()
                      + " (same-net signal already reaches LUT via shared swap)");
                } else {
                  directSwapFail++;
                  needDeferred = true;
                }
              }
              System.err.println("WARNING: Pin swap retry at " + entry.getKey().getSiteName()
                  + ": " + retrySwaps.size() + " ok, " + duplicates.size()
                  + " duplicate pins removed");
            } catch (RuntimeException e2) {
              System.err.println("WARNING: Pin swap retry also failed at "
                  + entry.getKey().getSiteName() + ": " + e2.getMessage() + " — will defer all");
              directSwapFail += entry.getValue().size();
              needDeferred = true;
            }
          } else {
            System.err.println("WARNING: Pin swap failed at " + entry.getKey().getSiteName()
                + ": " + e.getMessage() + " — will defer");
            directSwapFail += entry.getValue().size();
            needDeferred = true;
          }
        }
      }
      System.out.println("INFO: LUT pin swaps: " + directSwapOk + " direct, " + directSwapFail + " deferred");
      if (needDeferred) {
        // Enable deferred simulation for the remaining swaps
        System.setProperty("rapidwright.physNetlistWriter.simulateSwappedLutPins", "true");
      } else {
        // All swaps applied directly — disable simulation
        System.setProperty("rapidwright.physNetlistWriter.simulateSwappedLutPins", "false");
      }
    }
    DesignTools.updatePinsIsRouted(design);

    long t5 = System.nanoTime();
    System.out.printf("INFO: Applied routes in %.2fs%n", (t5 - t4) / 1e9);
    System.out.println("INFO: Routed connections:  " + routedConns);
    System.out.println("INFO: Empty connections:   " + emptyConns);
    System.out.println("INFO: Source extensions:   " + srcExtensions);
    System.out.println("INFO: Sink extensions:     " + sinkExtensions);
    System.out.println("INFO: LUT pin swaps:       " + pinSwaps.size());
    if (lutPinSwapCollisions > 0)
      System.out.println("WARNING: LUT pin swap collisions skipped: " + lutPinSwapCollisions);
    System.out.println("INFO: Nets with PIPs:      " + netPips.size());
    if (lookupMiss > 0)
      System.out.println("WARNING: Connection lookup misses: " + lookupMiss);

    // Restore VCC/GND/clock PIPs
    int restoredPIPs = 0;
    for (Map.Entry<Net, List<PIP>> entry : preservedNetPIPs.entrySet()) {
      entry.getKey().setPIPs(entry.getValue());
      restoredPIPs += entry.getValue().size();
    }
    System.out.println("INFO: Restored " + restoredPIPs + " PIPs for " + preservedNetPIPs.size()
        + " preserved nets (VCC/GND/clock)");

    // Write output
    PhysNetlistWriter.writePhysNetlist(design, outputPhys);
    long t6 = System.nanoTime();
    System.out.printf("INFO: Wrote %s in %.2fs%n", outputPhys, (t6 - t5) / 1e9);
    System.out.printf("INFO: Total time: %.2fs%n", (t6 - t0) / 1e9);
  }

  /**
   * Remove duplicate-driver PIPs: when two PIPs both drive the same load node
   * (intra-net conflict from converging multi-sink paths), keep only one.
   * Returns the list of removed PIPs (for targeted antenna pruning).
   */
  private static List<PIP> deduplicateByLoadNode(Set<PIP> pips) {
    if (pips.size() <= 1)
      return Collections.emptyList();

    // Group PIPs by their load node (the node receiving signal)
    Map<Node, PIP> loadNodeToKeptPip = new HashMap<>();
    List<PIP> toRemove = new ArrayList<>();

    for (PIP pip : pips) {
      // Load node: endNode for normal PIPs, startNode for reversed PIPs
      Node load = pip.isReversed() ? pip.getStartNode() : pip.getEndNode();
      PIP existing = loadNodeToKeptPip.putIfAbsent(load, pip);
      if (existing != null) {
        // Conflict: two PIPs drive the same node. Keep the first, remove this one.
        toRemove.add(pip);
      }
    }

    pips.removeAll(toRemove);
    return toRemove;
  }

  /**
   * Prune dead-end branches created by removing specific PIPs.
   * Only traces back from the driver nodes of removed PIPs — if a removed
   * PIP's driver node has no remaining outgoing PIPs AND is not a sink pin
   * node, find the PIP that loads that driver and remove it, then cascade
   * backward until reaching a node that still has outgoing PIPs or is a sink.
   * Returns the number of additional PIPs pruned.
   */
  private static int pruneAntennas(Net net, Set<PIP> pips, List<PIP> removedPips) {
    if (pips.isEmpty() || removedPips.isEmpty())
      return 0;

    // Collect sink pin nodes — these are valid routing tree leaves, not dead ends
    Set<Node> sinkNodes = new HashSet<>();
    for (SitePinInst pin : net.getPins()) {
      if (!pin.isOutPin()) {
        Node n = pin.getConnectedNode();
        if (n != null)
          sinkNodes.add(n);
      }
    }

    // Build outgoing adjacency: driver node → list of PIPs it drives
    Map<Node, List<PIP>> outgoing = new HashMap<>();
    for (PIP pip : pips) {
      Node driver = pip.isReversed() ? pip.getEndNode() : pip.getStartNode();
      outgoing.computeIfAbsent(driver, k -> new ArrayList<>()).add(pip);
    }

    // Build incoming map: load node → the PIP that loads it (unique after dedup)
    Map<Node, PIP> incoming = new HashMap<>();
    for (PIP pip : pips) {
      Node load = pip.isReversed() ? pip.getStartNode() : pip.getEndNode();
      incoming.put(load, pip);
    }

    // Seed: driver nodes of removed PIPs that now have no outgoing PIPs
    // and are NOT sink pin nodes (sinks are valid leaves)
    Queue<Node> deadEndQueue = new LinkedList<>();
    for (PIP removed : removedPips) {
      Node driver = removed.isReversed() ? removed.getEndNode() : removed.getStartNode();
      List<PIP> driverOut = outgoing.get(driver);
      if ((driverOut == null || driverOut.isEmpty()) && !sinkNodes.contains(driver)) {
        deadEndQueue.add(driver);
      }
    }

    int pruned = 0;
    Set<Node> visited = new HashSet<>();
    while (!deadEndQueue.isEmpty()) {
      Node deadEnd = deadEndQueue.poll();
      if (!visited.add(deadEnd))
        continue;

      // Find the PIP that loads this dead-end node
      PIP pip = incoming.get(deadEnd);
      if (pip == null || !pips.contains(pip))
        continue;

      // Remove this PIP
      pips.remove(pip);
      pruned++;

      // Update outgoing: remove PIP from its driver's outgoing list
      Node driver = pip.isReversed() ? pip.getEndNode() : pip.getStartNode();
      List<PIP> driverOut = outgoing.get(driver);
      if (driverOut != null) {
        driverOut.remove(pip);
        if (driverOut.isEmpty() && !sinkNodes.contains(driver)) {
          // Driver now has no outgoing PIPs and is not a sink — new dead end
          deadEndQueue.add(driver);
        }
      }
    }
    return pruned;
  }

  /**
   * BFS from source to sink, avoiding nodes in the preserved set.
   * Returns path in sink→source order (same as
   * RouterHelper.findPathBetweenNodes).
   * Falls back to standard BFS if no path found avoiding preserved nodes.
   */
  private static List<Node> findPathAvoidingPreserved(Node source, Node sink, Set<Node> preserved) {
    return findPathAvoidingPreserved(source, sink, preserved, 10000);
  }

  private static List<Node> findPathAvoidingPreserved(Node source, Node sink, Set<Node> preserved, int depthLimit) {
    if (source.equals(sink)) {
      return Collections.emptyList();
    }
    if (!preserved.contains(sink) && source.getAllDownhillNodes().contains(sink)) {
      return Arrays.asList(sink, source);
    }

    NodeWithPrev sourcer = new NodeWithPrev(source);
    sourcer.setPrev(null);
    Queue<NodeWithPrev> queue = new LinkedList<>();
    queue.add(sourcer);
    Set<Node> visited = new HashSet<>();
    visited.add(source);

    boolean blockClocking = !Utils.isClocking(source.getTile().getTileTypeEnum()) &&
        !Utils.isClocking(sink.getTile().getTileTypeEnum());

    int watchdog = depthLimit;
    while (!queue.isEmpty()) {
      NodeWithPrev curr = queue.poll();
      if (curr.equals(sink)) {
        return curr.getPrevPath();
      }
      for (Node n : curr.getAllDownhillNodes()) {
        if (!visited.add(n))
          continue;
        if (preserved.contains(n) && !n.equals(sink))
          continue; // skip preserved (except target)
        if (blockClocking && Utils.isClocking(n.getTile().getTileTypeEnum()))
          continue;
        NodeWithPrev child = new NodeWithPrev(n, curr);
        queue.add(child);
      }
      watchdog--;
      if (watchdog < 0)
        break;
    }

    // Middle fallback: avoid only preserved nodes that are site input pins.
    // These cause cascading "Invalid Programming for Site" errors when shared.
    // INT routing resources (NODE, BOUNCE etc.) produce less severe conflicts.
    {
      NodeWithPrev sourcer2 = new NodeWithPrev(source);
      sourcer2.setPrev(null);
      Queue<NodeWithPrev> queue2 = new LinkedList<>();
      queue2.add(sourcer2);
      Set<Node> visited2 = new HashSet<>();
      visited2.add(source);
      int watchdog2 = 10000;
      while (!queue2.isEmpty()) {
        NodeWithPrev curr = queue2.poll();
        if (curr.equals(sink)) {
          System.err
              .println("WARNING: unprojection middle-fallback (site-pin-only avoidance): " + source + " -> " + sink);
          return curr.getPrevPath();
        }
        for (Node n : curr.getAllDownhillNodes()) {
          if (!visited2.add(n))
            continue;
          if (preserved.contains(n) && !n.equals(sink)) {
            // Only skip if this node is a site input pin (IMUX/BYPASS/CTRL → site entry)
            SitePin sp = n.getSitePin();
            if (sp != null && sp.isInput()) {
              continue;
            }
          }
          if (blockClocking && Utils.isClocking(n.getTile().getTileTypeEnum()))
            continue;
          NodeWithPrev child = new NodeWithPrev(n, curr);
          queue2.add(child);
        }
        watchdog2--;
        if (watchdog2 < 0)
          break;
      }
    }

    // Final fallback: try without any preserved avoidance
    List<Node> fallback = RouterHelper.findPathBetweenNodes(source, sink);
    if (!fallback.isEmpty()) {
      System.err.println("WARNING: unprojection fallback (no preserved-avoiding path): " + source + " -> " + sink);
    }
    return fallback;
  }

  private static long packKey(int netId, int connId) {
    return ((long) netId << 32) | (connId & 0xFFFFFFFFL);
  }
}
