#!/usr/bin/env python3

import argparse
import gzip
import os
import sys
import time

import capnp


def find_repo_root(start_dir):
    current = os.path.abspath(start_dir)
    while True:
        candidate = os.path.join(current, "fpga-interchange-schema")
        if os.path.isdir(candidate):
            return current
        parent = os.path.dirname(current)
        if parent == current:
            break
        current = parent
    return None


def read_gzip_bytes(path):
    with open(path, "rb") as raw_file:
        with gzip.GzipFile(fileobj=raw_file) as gz_file:
            return gz_file.read()


def summarize_phys(path, top_n, schema_dir):
    t0 = time.time()
    data = read_gzip_bytes(path)
    t_read = time.time()
    physical_schema = capnp.load(os.path.join(schema_dir, "PhysicalNetlist.capnp"))
    netlist = physical_schema.PhysNetlist.from_bytes(
        data, traversal_limit_in_words=sys.maxsize, nesting_limit=2**16
    )
    t_parse = time.time()

    strings = list(netlist.strList)
    total_nets = len(netlist.physNets)

    signal_nets = []
    for net in netlist.physNets:
        if net.type == "signal":
            signal_nets.append(net)

    signal_count = len(signal_nets)
    source_counts = []
    stub_counts = []
    stub_total = 0
    top_entries = []

    for net in signal_nets:
        sources = len(net.sources)
        stubs = len(net.stubs)
        source_counts.append(sources)
        stub_counts.append(stubs)
        stub_total += stubs

        if top_n > 0:
            name = strings[net.name] if net.name < len(strings) else f"<idx {net.name}>"
            top_entries.append((stubs, sources, name))

    def stats(counts):
        if not counts:
            return 0, 0.0, 0
        total = sum(counts)
        return min(counts), total / float(len(counts)), max(counts)

    src_min, src_avg, src_max = stats(source_counts)
    stub_min, stub_avg, stub_max = stats(stub_counts)

    print("[phys] total_nets: {}".format(total_nets))
    print("[phys] signal_nets: {}".format(signal_count))
    print(
        "[phys] signal_sources min/avg/max: {}/{:.2f}/{}".format(
            src_min, src_avg, src_max
        )
    )
    print(
        "[phys] signal_stubs   min/avg/max: {}/{:.2f}/{}".format(
            stub_min, stub_avg, stub_max
        )
    )
    print("[phys] signal_stubs total: {}".format(stub_total))
    print("[phys] read_sec: {:.3f} parse_sec: {:.3f}".format(t_read - t0, t_parse - t_read))

    if top_n > 0:
        if top_entries:
            top_entries.sort(key=lambda x: (-x[0], -x[1], x[2]))
            print("[phys] top_fanout_nets (by stubs):")
            for stubs, sources, name in top_entries[:top_n]:
                print("  - {} | stubs={} sources={}".format(name, stubs, sources))
        else:
            print("[phys] top_fanout_nets: <none>")


def main():
    parser = argparse.ArgumentParser(description="ETRoute M2 stats")
    parser.add_argument("--device", required=True, help="Path to xcvu3p.device")
    parser.add_argument("--phys", required=True, help="Path to input *.phys")
    parser.add_argument("--top", type=int, default=5, help="Top fanout nets to show")
    parser.add_argument("--wiretype-top", type=int, default=5, help="Wire types to show")
    args = parser.parse_args()

    script_dir = os.path.dirname(os.path.realpath(__file__))
    repo_root = find_repo_root(script_dir)
    if not repo_root:
        raise RuntimeError("Failed to locate repo root (missing fpga-interchange-schema).")
    schema_dir = os.path.join(repo_root, "fpga-interchange-schema", "interchange")

    print("[phys] ETRoute stats")
    print("[phys] Device file: {}".format(args.device))
    print("[phys] Phys file:   {}".format(args.phys))

    summarize_phys(args.phys, args.top, schema_dir)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print("[phys] ERROR: {}".format(exc), file=sys.stderr)
        sys.exit(1)
