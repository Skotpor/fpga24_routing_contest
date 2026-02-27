#include <iostream>
#include <string>

#include "rwgraph_reader.h"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "USAGE: rwgraph_dump <graph.bin>\n";
    return 1;
  }

  const std::string path = argv[1];
  RWGraph graph;
  std::string err;
  if (!graph.LoadFromFile(path, &err)) {
    std::cerr << "ERROR: failed to load graph: " << err << "\n";
    return 1;
  }

  const auto& hdr = graph.header;
  std::cout << "magic=0x" << std::hex << hdr.magic << std::dec << "\n";
  std::cout << "version=" << hdr.version << "\n";
  std::cout << "series=" << hdr.series << " is_versal=" << hdr.is_versal << "\n";
  std::cout << "lut_routethru=" << hdr.lut_routethru << " timing_driven=" << hdr.timing_driven << "\n";
  std::cout << "rows=" << hdr.rows << " cols=" << hdr.cols << "\n";
  std::cout << "node_count=" << hdr.node_count << " edge_count=" << hdr.edge_count << "\n";
  double avg_children = hdr.node_count == 0 ? 0.0 : static_cast<double>(hdr.edge_count) / hdr.node_count;
  std::cout << "avg_children=" << avg_children << "\n";

  auto dump_node = [&](std::uint32_t id) {
    if (id >= graph.nodes.size()) {
      return;
    }
    const auto& n = graph.nodes[id];
    std::uint32_t begin = graph.edge_offsets[id];
    std::uint32_t end = graph.edge_offsets[id + 1];
    std::string tile_name;
    if (!graph.tile_names.empty() &&
        n.tile_name_idx >= 0 &&
        static_cast<std::size_t>(n.tile_name_idx) < graph.tile_names.size()) {
      tile_name = graph.tile_names[static_cast<std::size_t>(n.tile_name_idx)];
    }
    std::cout << "sample id=" << id
              << " tile=(" << n.tile_x << "," << n.tile_y << ")"
              << " tile_name=" << (tile_name.empty() ? "<none>" : tile_name)
              << " wire=" << n.wire_index
              << " end=(" << n.end_x << "," << n.end_y << ")"
              << " type=" << n.type
              << " intent=" << n.intent
              << " children=" << (end - begin)
              << "\n";
  };

  dump_node(0);
  dump_node(graph.nodes.empty() ? 0 : static_cast<std::uint32_t>(graph.nodes.size() / 2));
  if (!graph.nodes.empty()) {
    dump_node(static_cast<std::uint32_t>(graph.nodes.size() - 1));
  }

  return 0;
}
