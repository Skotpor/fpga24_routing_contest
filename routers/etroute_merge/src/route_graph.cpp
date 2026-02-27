#include "route_graph.h"

#include <chrono>
#include <iostream>

bool RouteGraph::Build(const DeviceReader& device_reader,
                       const DeviceIndex& device_index,
                       bool allow_pseudo_pips) {
  device_index_ = nullptr;
  tile_type_indices_.clear();
  total_pips_ = 0;
  edge_cache_index_.assign(
      static_cast<std::size_t>(device_reader.node_count()), kEdgeCacheMissing);
  edge_cache_storage_.clear();

  if (!device_reader.loaded()) {
    return false;
  }

  auto start_time = std::chrono::steady_clock::now();
  const auto& device = device_reader.device();
  auto tile_types = device.getTileTypeList();

  tile_type_indices_.resize(tile_types.size());

  std::uint64_t pip_total = 0;
  std::uint64_t pseudo_pips_total = 0;
  std::uint64_t pseudo_pips_filtered = 0;

  for (std::uint32_t tile_type_id = 0; tile_type_id < tile_types.size(); ++tile_type_id) {
    auto tile_type = tile_types[tile_type_id];
    auto local_wires = tile_type.getWires();
    auto pips = tile_type.getPips();

    TileTypeIndex& index = tile_type_indices_[tile_type_id];
    index.out_pips_by_wire0.clear();
    index.out_pips_by_wire0.resize(local_wires.size());

    std::vector<std::uint32_t> counts(local_wires.size(), 0);
    for (std::uint32_t pip_id = 0; pip_id < pips.size(); ++pip_id) {
      auto pip = pips[pip_id];
      bool is_pseudo = pip.isPseudoCells();
      if (is_pseudo) {
        ++pseudo_pips_total;
        if (!allow_pseudo_pips) {
          ++pseudo_pips_filtered;
          continue;
        }
      }
      pip_total += 1;
      std::uint32_t wire0 = pip.getWire0();
      std::uint32_t wire1 = pip.getWire1();
      bool directional = pip.getDirectional();
      if (wire0 < counts.size()) {
        counts[wire0] += 1;
      }
      if (!directional && wire1 < counts.size()) {
        counts[wire1] += 1;
      }
    }

    for (std::uint32_t wire_id = 0; wire_id < counts.size(); ++wire_id) {
      index.out_pips_by_wire0[wire_id].reserve(counts[wire_id]);
    }

    for (std::uint32_t pip_id = 0; pip_id < pips.size(); ++pip_id) {
      auto pip = pips[pip_id];
      if (pip.isPseudoCells() && !allow_pseudo_pips) {
        continue;
      }
      std::uint32_t wire0 = pip.getWire0();
      std::uint32_t wire1 = pip.getWire1();
      bool directional = pip.getDirectional();

      if (wire0 < index.out_pips_by_wire0.size()) {
        OutPip out;
        out.wire1_local_id = wire1;
        out.pip_id = pip_id;
        out.forward = true;
        index.out_pips_by_wire0[wire0].push_back(out);
      }
      if (!directional && wire1 < index.out_pips_by_wire0.size()) {
        OutPip out;
        out.wire1_local_id = wire0;
        out.pip_id = pip_id;
        out.forward = false;
        index.out_pips_by_wire0[wire1].push_back(out);
      }
    }
  }

  total_pips_ = pip_total;
  device_index_ = &device_index;

  auto build_pips_time = std::chrono::steady_clock::now();
  std::chrono::duration<double> elapsed_pips = build_pips_time - start_time;
  std::cout << "[route] graph tileTypes=" << tile_type_indices_.size()
            << " totalPips=" << total_pips_
            << " build_sec=" << elapsed_pips.count() << "\n";
  std::cout << "[route] graph pseudo_pips_total=" << pseudo_pips_total
            << " pseudo_pips_filtered=" << pseudo_pips_filtered
            << " allow_pseudo_pips=" << (allow_pseudo_pips ? 1 : 0) << "\n";

  auto end_time = std::chrono::steady_clock::now();
  std::chrono::duration<double> total_elapsed = end_time - start_time;
  std::cout << "[route] graph total build time: " << total_elapsed.count() << "s\n";
  std::cout.flush();

  return true;
}
