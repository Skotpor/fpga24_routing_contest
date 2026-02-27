#!/usr/bin/env python3
"""
Embedding-Guided Corridor Analysis
===================================
Reads a .topo_emb v3 file and an rwgraph binary to:
1. Map rwgraph nodes → roles → int8 embeddings
2. For each wire-type intent, sample PIP edges from the rwgraph
3. For each edge (src → dst_wire), compute the spatial offset between
   the wire's end position and the connection sink position
4. Fit per-intent corridor parameters from 95th/99th percentiles
5. Optionally: use embedding similarity to weight/cluster wire types

Output: C++ corridor table ready to paste into route_engine_pathfinder.cpp

Usage:
  python3 corridor_analysis.py \
    --emb xcvu3p_v3_infonce.topo_emb \
    --rwgraph /path/to/rwgraph_logicnets_jscl.bin \
    --conns /path/to/rwgraph_logicnets_jscl_conns.csv \
    [--sample-conns 50000] [--percentile 95]
"""

import argparse
import struct
import sys
import csv
import math
import numpy as np
from collections import defaultdict
from pathlib import Path


# ============================================================================
# Java IntentCode ordinal → name mapping (from route_node_types.h)
# ============================================================================
JAVA_INTENT_TO_NAME = {
    0:  "INTENT_DEFAULT",
    1:  "NODE_OUTPUT",
    2:  "NODE_DEDICATED",
    3:  "NODE_GLOBAL_VDISTR",
    4:  "NODE_GLOBAL_HROUTE",
    5:  "NODE_GLOBAL_HDISTR",
    6:  "NODE_PINFEED",
    7:  "NODE_PINBOUNCE",
    8:  "NODE_LOCAL",
    9:  "NODE_HLONG",
    10: "NODE_SINGLE",
    11: "NODE_DOUBLE",
    12: "NODE_HQUAD",
    13: "NODE_VLONG",
    14: "NODE_VQUAD",
    15: "NODE_OPTDELAY",
    16: "NODE_GLOBAL_VROUTE",
    17: "NODE_GLOBAL_LEAF",
    18: "NODE_GLOBAL_BUFG",
    19: "NODE_LAGUNA_DATA",
    20: "NODE_CLE_OUTPUT",
    21: "NODE_INT_INTERFACE",
    22: "NODE_LAGUNA_OUTPUT",
    56: "NODE_INTF4",
    57: "NODE_INTF2",
    58: "NODE_CLE_BNODE",
    59: "NODE_CLE_CNODE",
    60: "NODE_CLE_CTRL",
    61: "NODE_HLONG10",
    62: "NODE_HLONG6",
    63: "NODE_VLONG12",
    64: "NODE_VLONG7",
    65: "NODE_SDQNODE",
    66: "NODE_IMUX",
    67: "NODE_INODE",
    68: "NODE_HSINGLE",
    69: "NODE_HDOUBLE",
    70: "NODE_VSINGLE",
    71: "NODE_VDOUBLE",
    72: "NODE_INTF_BNODE",
    73: "NODE_INTF_CNODE",
    74: "NODE_INTF_CTRL",
    76: "NODE_OPTDELAY_MUX",
}

# Wire-type intents that we want to filter (same as in C++ hot loop)
WIRE_INTENTS = {
    "NODE_HSINGLE", "NODE_VSINGLE",
    "NODE_HDOUBLE", "NODE_VDOUBLE",
    "NODE_HLONG",   "NODE_VLONG",
    "NODE_HQUAD",   "NODE_VQUAD",
    "NODE_SINGLE",  "NODE_DOUBLE",
    "NODE_HLONG6",  "NODE_HLONG10",
    "NODE_VLONG7",  "NODE_VLONG12",
}

# Classification: horizontal vs vertical vs bidirectional
H_INTENTS = {"NODE_HSINGLE", "NODE_HDOUBLE", "NODE_HLONG", "NODE_HQUAD",
             "NODE_HLONG6", "NODE_HLONG10"}
V_INTENTS = {"NODE_VSINGLE", "NODE_VDOUBLE", "NODE_VLONG", "NODE_VQUAD",
             "NODE_VLONG7", "NODE_VLONG12"}
BI_INTENTS = {"NODE_SINGLE", "NODE_DOUBLE"}


# ============================================================================
# Read .topo_emb v3 binary
# ============================================================================
def read_topo_emb(path):
    """Read v3 topo_emb file. Returns (role_embs, role_map, tile_name_to_type)."""
    with open(path, 'rb') as f:
        # Header: 32 bytes
        hdr = struct.unpack('<IIIIIIII', f.read(32))
        magic, version, num_roles, num_map, dim, num_tile_map = hdr[:6]
        assert version == 3, f"Expected v3, got v{version}"
        assert dim == 8, f"Expected dim=8, got {dim}"

        # Role embeddings: num_roles × 8 bytes (int8[8])
        emb_data = np.frombuffer(f.read(num_roles * 8), dtype=np.int8).reshape(num_roles, 8)

        # Role map: num_map × 12 bytes (tile_type_id, wire_index, role_id)
        role_map = {}  # (tile_type_id, wire_index) → role_id
        for _ in range(num_map):
            tt, wi, rid = struct.unpack('<III', f.read(12))
            role_map[(tt, wi)] = rid

        # Tile name → dev_type map
        tile_name_to_type = {}
        for _ in range(num_tile_map):
            name_len = struct.unpack('<H', f.read(2))[0]
            name = f.read(name_len).decode('utf-8')
            dev_type = struct.unpack('<I', f.read(4))[0]
            tile_name_to_type[name] = dev_type

    print(f"[emb] {num_roles} roles, {num_map} map entries, "
          f"{num_tile_map} tile types, dim={dim}")
    return emb_data, role_map, tile_name_to_type


# ============================================================================
# Read rwgraph binary (lightweight: only nodes, skip edges)
# ============================================================================
def read_rwgraph_nodes(path):
    """Read rwgraph binary, returns (header_dict, tile_names, nodes_array)."""
    with open(path, 'rb') as f:
        # Header: 13 × int32 = 52 bytes
        hdr_raw = struct.unpack('<IIiiiiiiIIiii', f.read(52))
        hdr = {
            'magic': hdr_raw[0], 'version': hdr_raw[1],
            'series': hdr_raw[2], 'is_versal': hdr_raw[3],
            'lut_routethru': hdr_raw[4], 'timing_driven': hdr_raw[5],
            'rows': hdr_raw[6], 'cols': hdr_raw[7],
            'node_count': hdr_raw[8], 'edge_count': hdr_raw[9],
            'int_tile_type': hdr_raw[10],
            'laguna_tile_type': hdr_raw[11],
            'lag_lag_tile_type': hdr_raw[12],
        }

        # If version < 3, we over-read 3 ints (rewind)
        if hdr['version'] < 3:
            f.seek(-12, 1)
            hdr['int_tile_type'] = -1
            hdr['laguna_tile_type'] = -1
            hdr['lag_lag_tile_type'] = -1

        rows, cols = hdr['rows'], hdr['cols']
        node_count = hdr['node_count']
        edge_count = hdr['edge_count']

        # Skip laguna columns and SLR arrays
        f.read(cols * 4)  # next_laguna_column
        f.read(cols * 4)  # prev_laguna_column
        f.read(rows * 4)  # inty_to_slr

        # Read tile names (version >= 2)
        tile_names = []
        if hdr['version'] >= 2:
            name_count = struct.unpack('<i', f.read(4))[0]
            for _ in range(name_count):
                nlen = struct.unpack('<i', f.read(4))[0]
                name = f.read(nlen).decode('utf-8') if nlen > 0 else ""
                tile_names.append(name)

        # Read nodes: each node is 14 × 4 bytes = 56 bytes (version >= 2)
        # Fields: tile_x, tile_y, tile_type, end_x, end_y, begin_x, begin_y,
        #         length, type, intent, wire_index, base_cost(u32), delay(u32),
        #         tile_name_idx
        node_fields = 14 if hdr['version'] >= 2 else 13
        node_dtype = np.dtype([
            ('tile_x', '<i4'), ('tile_y', '<i4'), ('tile_type', '<i4'),
            ('end_x', '<i4'), ('end_y', '<i4'),
            ('begin_x', '<i4'), ('begin_y', '<i4'),
            ('length', '<i4'), ('type', '<i4'),
            ('intent', '<i4'), ('wire_index', '<i4'),
            ('base_cost_raw', '<u4'), ('delay_raw', '<u4'),
        ] + ([('tile_name_idx', '<i4')] if hdr['version'] >= 2 else []))

        nodes = np.frombuffer(f.read(node_count * node_fields * 4),
                              dtype=node_dtype)

        # Read edge offsets and edge_to
        edge_offsets = np.frombuffer(f.read((node_count + 1) * 4), dtype='<u4')
        edge_to = np.frombuffer(f.read(edge_count * 4), dtype='<u4')

    print(f"[rwgraph] {node_count} nodes, {edge_count} edges, "
          f"{len(tile_names)} tile names, {rows}×{cols}")
    return hdr, tile_names, nodes, edge_offsets, edge_to


# ============================================================================
# Read connections (source_node, sink_node pairs)
# ============================================================================
def read_connections(path, max_conns=None):
    """Read rwgraph_conns.csv → list of (source_id, sink_id)."""
    conns = []
    with open(path) as f:
        reader = csv.reader(f)
        header = next(reader, None)  # may have header
        for row in reader:
            if len(row) < 2:
                continue
            try:
                src = int(row[0])
                sink = int(row[1])
                conns.append((src, sink))
            except ValueError:
                continue
            if max_conns and len(conns) >= max_conns:
                break
    print(f"[conns] {len(conns)} connections loaded")
    return conns


# ============================================================================
# Main analysis
# ============================================================================
def main():
    parser = argparse.ArgumentParser(description="Embedding corridor analysis")
    parser.add_argument("--emb", required=True, help="Path to .topo_emb v3 file")
    parser.add_argument("--rwgraph", required=True, help="Path to rwgraph .bin")
    parser.add_argument("--conns", required=True, help="Path to rwgraph _conns.csv")
    parser.add_argument("--sample-conns", type=int, default=50000,
                        help="Max connections to sample")
    parser.add_argument("--percentile", type=float, default=97,
                        help="Percentile for corridor width (default 97)")
    args = parser.parse_args()

    # 1. Load data
    role_embs, role_map, tile_name_to_type = read_topo_emb(args.emb)
    hdr, tile_names, nodes, edge_offsets, edge_to = read_rwgraph_nodes(args.rwgraph)
    conns = read_connections(args.conns, max_conns=args.sample_conns)

    # 2. Build tile_name_idx → dev_tile_type mapping
    rw_tile_to_dev = {}
    for idx, name in enumerate(tile_names):
        if name in tile_name_to_type:
            rw_tile_to_dev[idx] = tile_name_to_type[name]

    # 3. Build node → role mapping for fast lookup
    node_count = len(nodes)
    node_role = np.full(node_count, -1, dtype=np.int32)
    for i in range(node_count):
        tni = int(nodes[i]['tile_name_idx'])
        if tni < 0 or tni not in rw_tile_to_dev:
            continue
        dev_tt = rw_tile_to_dev[tni]
        wi = int(nodes[i]['wire_index'])
        key = (dev_tt, wi)
        if key in role_map:
            node_role[i] = role_map[key]

    mapped = np.sum(node_role >= 0)
    print(f"[mapping] {mapped}/{node_count} nodes mapped to roles")

    # 4. For each connection, trace the A* search space:
    #    For each wire-type neighbor of each node along the way,
    #    record (intent, off_x, off_y) relative to the connection bbox.
    #
    #    Simpler approach: for each connection (src, sink), examine all
    #    wire-type nodes within the global routing bbox and record their
    #    orthogonal offset from the src-sink corridor.
    #
    #    Even simpler (and more accurate): trace actual PIP edges from
    #    the rwgraph and record which wire nodes are reachable.
    #
    #    Simplest (and sufficient): for each connection, scan outgoing
    #    edges from nodes in a BFS of depth 1-2, record (intent_name,
    #    |wire_end_y - sink_y|, |wire_end_x - sink_x|) for each wire node.

    # Actually the most useful data: for each connection, what corridor
    # around the source-sink line does each wire type need?
    # We measure: for a wire at (end_x, end_y), how far is it from the
    # source-sink bounding box in the orthogonal direction?

    # 4a. Wire span statistics (physical extent of each wire type)
    print("\n=== Phase 0: Per-Intent Wire Span Statistics ===\n")
    intent_span_x = defaultdict(list)
    intent_span_y = defaultdict(list)
    intent_node_count = defaultdict(int)

    # Sample up to 2M nodes for wire span analysis
    sample_n = min(node_count, 2000000)
    for i in range(sample_n):
        java_intent = int(nodes[i]['intent'])
        intent_name = JAVA_INTENT_TO_NAME.get(java_intent, None)
        if intent_name is None or intent_name not in WIRE_INTENTS:
            continue
        bx = int(nodes[i]['begin_x'])
        by = int(nodes[i]['begin_y'])
        ex = int(nodes[i]['end_x'])
        ey = int(nodes[i]['end_y'])
        dx = abs(ex - bx)
        dy = abs(ey - by)
        intent_span_x[intent_name].append(dx)
        intent_span_y[intent_name].append(dy)
        intent_node_count[intent_name] += 1

    print(f"{'Intent':<18} {'Count':>8} {'SpanX P50':>9} {'SpanX P99':>9} "
          f"{'SpanY P50':>9} {'SpanY P99':>9}")
    print("-" * 75)
    for iname in sorted(intent_node_count.keys()):
        sx = np.array(intent_span_x[iname])
        sy = np.array(intent_span_y[iname])
        cnt = intent_node_count[iname]
        print(f"{iname:<18} {cnt:>8} {int(np.median(sx)):>9} {int(np.percentile(sx, 99)):>9} "
              f"{int(np.median(sy)):>9} {int(np.percentile(sy, 99)):>9}")

    # 4b. Connection-level corridor analysis
    # For each connection, do BFS to depth 4 and record orthogonal offsets
    # of wire-type nodes relative to the connection bbox
    print(f"\n=== Phase 1: Per-Intent Corridor Analysis (BFS depth=4) ===")
    print(f"Sampling {len(conns)} connections...\n")

    intent_offsets_x = defaultdict(list)  # intent_name → list of x-offsets
    intent_offsets_y = defaultdict(list)  # intent_name → list of y-offsets

    intent_sink_off_x = defaultdict(list)
    intent_sink_off_y = defaultdict(list)

    np.random.seed(42)
    sample_indices = np.random.permutation(len(conns))[:args.sample_conns]

    processed = 0
    for ci in sample_indices:
        src_id, sink_id = conns[ci]
        if src_id >= node_count or sink_id >= node_count:
            continue

        src_node = nodes[src_id]
        sink_node = nodes[sink_id]

        # Connection bbox (without extension)
        sx, sy = int(src_node['end_x']), int(src_node['end_y'])
        tx, ty = int(sink_node['end_x']), int(sink_node['end_y'])
        conn_min_x = min(sx, tx)
        conn_max_x = max(sx, tx)
        conn_min_y = min(sy, ty)
        conn_max_y = max(sy, ty)

        # BFS to depth 4 with broader fanout to capture all wire types
        frontier = [src_id]
        visited = {src_id}

        for depth in range(4):
            next_frontier = []
            for nid in frontier:
                if nid >= node_count:
                    continue
                e_start = int(edge_offsets[nid])
                e_end = int(edge_offsets[nid + 1])
                for ei in range(e_start, min(e_end, e_start + 30)):
                    child = int(edge_to[ei])
                    if child >= node_count or child in visited:
                        continue
                    visited.add(child)

                    child_node = nodes[child]
                    java_intent = int(child_node['intent'])
                    intent_name = JAVA_INTENT_TO_NAME.get(java_intent, None)

                    next_frontier.append(child)

                    if intent_name is None or intent_name not in WIRE_INTENTS:
                        continue

                    cx = int(child_node['end_x'])
                    cy = int(child_node['end_y'])

                    # Orthogonal offset from connection bbox
                    off_x = max(0, conn_min_x - cx, cx - conn_max_x)
                    off_y = max(0, conn_min_y - cy, cy - conn_max_y)

                    if intent_name in H_INTENTS:
                        intent_offsets_y[intent_name].append(off_y)
                    elif intent_name in V_INTENTS:
                        intent_offsets_x[intent_name].append(off_x)
                    else:  # BI
                        intent_offsets_x[intent_name].append(off_x)
                        intent_offsets_y[intent_name].append(off_y)

                    intent_sink_off_x[intent_name].append(abs(cx - tx))
                    intent_sink_off_y[intent_name].append(abs(cy - ty))

            frontier = next_frontier

        processed += 1
        if processed % 10000 == 0:
            print(f"  processed {processed}/{len(sample_indices)} connections...")

    print(f"\nProcessed {processed} connections total.\n")

    # 5. Compute corridor widths
    pct = args.percentile
    print(f"=== Phase 2: Corridor Parameters (P{pct:.0f}) ===\n")
    print(f"{'Intent':<18} {'Dir':>4} {'Samples':>8} {'P50':>5} {'P90':>5} "
          f"{'P95':>5} {'P97':>5} {'P99':>5} {'Max':>5}")
    print("-" * 80)

    corridor_results = {}
    all_intents = sorted(set(list(intent_offsets_x.keys()) +
                             list(intent_offsets_y.keys())))

    for intent_name in all_intents:
        # For H-type: corridor_y is the orthogonal extent
        if intent_name in H_INTENTS:
            offs = np.array(intent_offsets_y.get(intent_name, [0]))
            if len(offs) == 0:
                continue
            p50 = int(np.percentile(offs, 50))
            p90 = int(np.percentile(offs, 90))
            p95 = int(np.percentile(offs, 95))
            p97 = int(np.percentile(offs, 97))
            p99 = int(np.percentile(offs, 99))
            mx = int(np.max(offs))
            corridor_y = int(np.percentile(offs, pct))
            print(f"{intent_name:<18} {'Y':>4} {len(offs):>8} {p50:>5} {p90:>5} "
                  f"{p95:>5} {p97:>5} {p99:>5} {mx:>5}")
            corridor_results[intent_name] = {'corridor_y': corridor_y, 'corridor_x': 999}

        elif intent_name in V_INTENTS:
            offs = np.array(intent_offsets_x.get(intent_name, [0]))
            if len(offs) == 0:
                continue
            p50 = int(np.percentile(offs, 50))
            p90 = int(np.percentile(offs, 90))
            p95 = int(np.percentile(offs, 95))
            p97 = int(np.percentile(offs, 97))
            p99 = int(np.percentile(offs, 99))
            mx = int(np.max(offs))
            corridor_x = int(np.percentile(offs, pct))
            print(f"{intent_name:<18} {'X':>4} {len(offs):>8} {p50:>5} {p90:>5} "
                  f"{p95:>5} {p97:>5} {p99:>5} {mx:>5}")
            corridor_results[intent_name] = {'corridor_x': corridor_x, 'corridor_y': 999}

        else:  # BI
            for axis, offs_dict, label in [('Y', intent_offsets_y, 'corridor_y'),
                                           ('X', intent_offsets_x, 'corridor_x')]:
                offs = np.array(offs_dict.get(intent_name, [0]))
                if len(offs) == 0:
                    continue
                p50 = int(np.percentile(offs, 50))
                p90 = int(np.percentile(offs, 90))
                p95 = int(np.percentile(offs, 95))
                p97 = int(np.percentile(offs, 97))
                p99 = int(np.percentile(offs, 99))
                mx = int(np.max(offs))
                corridor_val = int(np.percentile(offs, pct))
                print(f"{intent_name:<18} {axis:>4} {len(offs):>8} {p50:>5} {p90:>5} "
                      f"{p95:>5} {p97:>5} {p99:>5} {mx:>5}")
                if intent_name not in corridor_results:
                    corridor_results[intent_name] = {}
                corridor_results[intent_name][label] = corridor_val

    # 6. Embedding similarity analysis
    print(f"\n=== Phase 3: Embedding-Based Wire Type Clustering ===\n")

    # Compute per-intent average embedding
    intent_embs = {}
    intent_role_counts = defaultdict(int)

    for (tt, wi), rid in role_map.items():
        # Find the intent for this role by scanning nodes
        # (We'll use a faster approach: build role→intent from nodes)
        pass

    # Build role → intent mapping from rwgraph nodes
    role_to_intent = {}
    for i in range(min(node_count, 500000)):  # Sample for speed
        rid = node_role[i]
        if rid < 0:
            continue
        java_intent = int(nodes[i]['intent'])
        intent_name = JAVA_INTENT_TO_NAME.get(java_intent, "UNKNOWN")
        if rid not in role_to_intent:
            role_to_intent[rid] = intent_name

    # Compute average embedding per intent
    intent_emb_sum = defaultdict(lambda: np.zeros(8, dtype=np.float64))
    intent_emb_cnt = defaultdict(int)
    for rid, iname in role_to_intent.items():
        if iname not in WIRE_INTENTS:
            continue
        emb = role_embs[rid].astype(np.float64)
        intent_emb_sum[iname] += emb
        intent_emb_cnt[iname] += 1

    print(f"{'Intent':<18} {'Roles':>6}  {'Avg Embedding (normalized)':>50}")
    print("-" * 80)
    intent_avg_emb = {}
    for iname in sorted(intent_emb_cnt.keys()):
        cnt = intent_emb_cnt[iname]
        avg = intent_emb_sum[iname] / cnt
        norm = np.linalg.norm(avg)
        if norm > 1e-8:
            avg_n = avg / norm
        else:
            avg_n = avg
        intent_avg_emb[iname] = avg_n
        emb_str = ' '.join(f'{v:+.3f}' for v in avg_n)
        print(f"{iname:<18} {cnt:>6}  [{emb_str}]")

    # Cross-intent similarity matrix
    wire_names = sorted(intent_avg_emb.keys())
    if len(wire_names) > 1:
        print(f"\nCross-intent NormDot similarity matrix:")
        print(f"{'':>18}", end='')
        for n in wire_names:
            short = n.replace("NODE_", "")[:7]
            print(f" {short:>7}", end='')
        print()
        for i, n1 in enumerate(wire_names):
            short = n1.replace("NODE_", "")[:7]
            print(f"{short:>18}", end='')
            for j, n2 in enumerate(wire_names):
                e1 = intent_avg_emb[n1]
                e2 = intent_avg_emb[n2]
                sim = np.dot(e1, e2)
                print(f" {sim:>7.3f}", end='')
            print()

    # 7. Generate C++ code
    print(f"\n=== Phase 4: Generated C++ Corridor Table ===\n")

    # Map intent names to the C++ enum-compatible index
    # We use the order from the hot loop's is_wire_intent check
    wire_order = [
        "NODE_HSINGLE", "NODE_VSINGLE",
        "NODE_HDOUBLE", "NODE_VDOUBLE",
        "NODE_HLONG",   "NODE_VLONG",
        "NODE_HQUAD",   "NODE_VQUAD",
        "NODE_SINGLE",  "NODE_DOUBLE",
        "NODE_HLONG6",  "NODE_HLONG10",
        "NODE_VLONG7",  "NODE_VLONG12",
    ]

    print("// Per-intent corridor parameters (auto-generated from embedding analysis)")
    print("// corridor_y[i] = max orthogonal Y offset for H-type wires")
    print("// corridor_x[i] = max orthogonal X offset for V-type wires")
    print(f"// Source: P{pct:.0f} of observed offsets from {processed} connections")
    print("// 999 = no constraint on that axis")
    print()
    print("// Index mapping: intent → corridor index")
    print("static int CorridorIndex(RwRouteIntentKind intent) {")
    print("  switch (intent) {")
    for idx, name in enumerate(wire_order):
        print(f"    case RwRouteIntentKind::{name}: return {idx};")
    print("    default: return -1;")
    print("  }")
    print("}")
    print()

    corr_y_vals = []
    corr_x_vals = []
    for name in wire_order:
        if name in corridor_results:
            cy = corridor_results[name].get('corridor_y', 999)
            cx = corridor_results[name].get('corridor_x', 999)
        else:
            cy = 999
            cx = 999
        corr_y_vals.append(cy)
        corr_x_vals.append(cx)

    print(f"static const int kCorridorY[{len(wire_order)}] = {{")
    print(f"  // " + ", ".join(f"{n.replace('NODE_',''):>7}" for n in wire_order))
    print(f"     " + ", ".join(f"{v:>7}" for v in corr_y_vals))
    print("};")
    print()
    print(f"static const int kCorridorX[{len(wire_order)}] = {{")
    print(f"  // " + ", ".join(f"{n.replace('NODE_',''):>7}" for n in wire_order))
    print(f"     " + ", ".join(f"{v:>7}" for v in corr_x_vals))
    print("};")

    # Summary
    print(f"\n=== Summary ===")
    print(f"Total wire intents analyzed: {len(corridor_results)}")
    for name in wire_order:
        if name not in corridor_results:
            continue
        cr = corridor_results[name]
        cy = cr.get('corridor_y', 999)
        cx = cr.get('corridor_x', 999)
        direction = "H" if name in H_INTENTS else ("V" if name in V_INTENTS else "BI")
        constraint = f"Y≤{cy}" if cy < 999 else ""
        constraint += (", " if constraint else "") + (f"X≤{cx}" if cx < 999 else "")
        if not constraint:
            constraint = "unconstrained"
        print(f"  {name:<18} ({direction})  → {constraint}")


if __name__ == "__main__":
    main()
