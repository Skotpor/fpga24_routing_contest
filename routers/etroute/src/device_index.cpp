#include "device_index.h"

#include <algorithm>
#include <iostream>
#include <random>
#include <unordered_set>

namespace {

std::string LookupString(const std::vector<std::string>& strings, std::uint32_t index) {
  if (index < strings.size()) {
    return strings[index];
  }
  return "<idx " + std::to_string(index) + ">";
}

const std::vector<std::uint32_t>& EmptyWireList() {
  static const std::vector<std::uint32_t> empty;
  return empty;
}

}  // namespace

void DeviceIndex::Reset() {
  tile_name_to_id_.clear();
  tile_id_to_type_id_.clear();
  wire_id_to_node_id_.clear();
  wire_id_to_tile_id_.clear();
  wire_id_to_tile_type_id_.clear();
  wire_id_to_local_wire_id_.clear();
  node_wires_.clear();
  tile_local_wire_to_wire_id_.clear();
  wire_type_id_by_wire_.clear();
  wire_type_names_.clear();
  wire_type_categories_.clear();
  last_error_.clear();
}

bool DeviceIndex::Build(const DeviceResources::Device::Reader& device,
                        const std::vector<std::string>& strings,
                        std::string* error) {
  if (error) {
    error->clear();
  }
  Reset();

  auto tile_types = device.getTileTypeList();
  auto tiles = device.getTileList();
  auto wire_types = device.getWireTypes();
  auto wires = device.getWires();
  auto nodes = device.getNodes();

  tile_id_to_type_id_.assign(tiles.size(), kInvalidId);
  tile_local_wire_to_wire_id_.assign(tiles.size(), {});
  tile_name_to_id_.reserve(tiles.size());

  std::unordered_map<std::uint32_t, std::uint32_t> tile_name_idx_to_id;
  tile_name_idx_to_id.reserve(tiles.size());

  std::vector<std::unordered_map<std::uint32_t, std::uint32_t>> tile_type_wire_name_to_local;
  tile_type_wire_name_to_local.resize(tile_types.size());

  for (std::uint32_t tile_type_id = 0; tile_type_id < tile_types.size(); ++tile_type_id) {
    auto tile_type = tile_types[tile_type_id];
    auto type_wires = tile_type.getWires();
    auto& map = tile_type_wire_name_to_local[tile_type_id];
    map.reserve(type_wires.size());
    for (std::uint32_t local_id = 0; local_id < type_wires.size(); ++local_id) {
      map.emplace(type_wires[local_id], local_id);
    }
  }

  for (std::uint32_t tile_id = 0; tile_id < tiles.size(); ++tile_id) {
    auto tile = tiles[tile_id];
    std::uint32_t tile_type_id = tile.getType();
    if (tile_type_id >= tile_types.size()) {
      last_error_ = "Tile type index out of range for tile " + std::to_string(tile_id);
      if (error) {
        *error = last_error_;
      }
      return false;
    }
    tile_id_to_type_id_[tile_id] = tile_type_id;

    std::uint32_t name_idx = tile.getName();
    if (name_idx < strings.size()) {
      tile_name_to_id_.emplace(strings[name_idx], tile_id);
    }
    tile_name_idx_to_id.emplace(name_idx, tile_id);

    std::size_t local_wire_count = tile_types[tile_type_id].getWires().size();
    tile_local_wire_to_wire_id_[tile_id].assign(local_wire_count, kInvalidId);
  }

  wire_type_names_.reserve(wire_types.size());
  wire_type_categories_.reserve(wire_types.size());
  for (auto wire_type : wire_types) {
    std::uint32_t name_idx = wire_type.getName();
    wire_type_names_.push_back(LookupString(strings, name_idx));
    wire_type_categories_.push_back(wire_type.getCategory());
  }

  wire_type_id_by_wire_.assign(wires.size(), kInvalidId);
  wire_id_to_tile_id_.assign(wires.size(), kInvalidId);
  wire_id_to_tile_type_id_.assign(wires.size(), kInvalidId);
  wire_id_to_local_wire_id_.assign(wires.size(), kInvalidId);
  for (std::uint32_t wire_id = 0; wire_id < wires.size(); ++wire_id) {
    auto wire = wires[wire_id];
    std::uint32_t tile_name_idx = wire.getTile();
    std::uint32_t wire_name_idx = wire.getWire();
    std::uint32_t wire_type_id = wire.getType();

    wire_type_id_by_wire_[wire_id] = wire_type_id;

    auto tile_it = tile_name_idx_to_id.find(tile_name_idx);
    if (tile_it == tile_name_idx_to_id.end()) {
      continue;
    }
    std::uint32_t tile_id = tile_it->second;
    std::uint32_t tile_type_id = tile_id_to_type_id_[tile_id];
    wire_id_to_tile_id_[wire_id] = tile_id;
    wire_id_to_tile_type_id_[wire_id] = tile_type_id;
    if (tile_type_id >= tile_type_wire_name_to_local.size()) {
      continue;
    }
    auto& map = tile_type_wire_name_to_local[tile_type_id];
    auto local_it = map.find(wire_name_idx);
    if (local_it == map.end()) {
      continue;
    }
    std::uint32_t local_wire_id = local_it->second;
    wire_id_to_local_wire_id_[wire_id] = local_wire_id;
    if (local_wire_id < tile_local_wire_to_wire_id_[tile_id].size()) {
      tile_local_wire_to_wire_id_[tile_id][local_wire_id] = wire_id;
    }
  }

  wire_id_to_node_id_.assign(wires.size(), kInvalidId);
  node_wires_.assign(nodes.size(), {});
  for (std::uint32_t node_id = 0; node_id < nodes.size(); ++node_id) {
    auto node = nodes[node_id];
    auto node_wires = node.getWires();
    auto& list = node_wires_[node_id];
    list.reserve(node_wires.size());
    for (std::uint32_t idx = 0; idx < node_wires.size(); ++idx) {
      std::uint32_t wire_id = node_wires[idx];
      list.push_back(wire_id);
      if (wire_id < wire_id_to_node_id_.size()) {
        wire_id_to_node_id_[wire_id] = node_id;
      }
    }
  }

  return true;
}

std::uint32_t DeviceIndex::GetTileId(const std::string& tile_name) const {
  auto it = tile_name_to_id_.find(tile_name);
  if (it == tile_name_to_id_.end()) {
    return kInvalidId;
  }
  return it->second;
}

std::uint32_t DeviceIndex::GetTileTypeId(std::uint32_t tile_id) const {
  if (tile_id >= tile_id_to_type_id_.size()) {
    return kInvalidId;
  }
  return tile_id_to_type_id_[tile_id];
}

std::uint32_t DeviceIndex::GetTileIdForWire(std::uint32_t wire_id) const {
  if (wire_id >= wire_id_to_tile_id_.size()) {
    return kInvalidId;
  }
  return wire_id_to_tile_id_[wire_id];
}

std::uint32_t DeviceIndex::GetTileTypeIdForWire(std::uint32_t wire_id) const {
  if (wire_id >= wire_id_to_tile_type_id_.size()) {
    return kInvalidId;
  }
  return wire_id_to_tile_type_id_[wire_id];
}

std::uint32_t DeviceIndex::GetLocalWireIdForWire(std::uint32_t wire_id) const {
  if (wire_id >= wire_id_to_local_wire_id_.size()) {
    return kInvalidId;
  }
  return wire_id_to_local_wire_id_[wire_id];
}

std::uint32_t DeviceIndex::GetNodeIdForWire(std::uint32_t wire_id) const {
  if (wire_id >= wire_id_to_node_id_.size()) {
    return kInvalidId;
  }
  return wire_id_to_node_id_[wire_id];
}

const std::vector<std::uint32_t>& DeviceIndex::GetNodeWires(std::uint32_t node_id) const {
  if (node_id >= node_wires_.size()) {
    return EmptyWireList();
  }
  return node_wires_[node_id];
}

std::uint32_t DeviceIndex::GetWireIdForTileWire(std::uint32_t tile_id,
                                                std::uint32_t local_wire_id) const {
  if (tile_id >= tile_local_wire_to_wire_id_.size()) {
    return kInvalidId;
  }
  const auto& list = tile_local_wire_to_wire_id_[tile_id];
  if (local_wire_id >= list.size()) {
    return kInvalidId;
  }
  return list[local_wire_id];
}

std::uint32_t DeviceIndex::GetWireTypeIdForWire(std::uint32_t wire_id) const {
  if (wire_id >= wire_type_id_by_wire_.size()) {
    return kInvalidId;
  }
  return wire_type_id_by_wire_[wire_id];
}

const std::string& DeviceIndex::GetWireTypeNameById(std::uint32_t wire_type_id) const {
  static const std::string empty;
  if (wire_type_id >= wire_type_names_.size()) {
    return empty;
  }
  return wire_type_names_[wire_type_id];
}

const std::string& DeviceIndex::GetWireTypeNameForWire(std::uint32_t wire_id) const {
  std::uint32_t wire_type_id = GetWireTypeIdForWire(wire_id);
  return GetWireTypeNameById(wire_type_id);
}

DeviceResources::Device::WireCategory DeviceIndex::GetWireCategoryForWire(
    std::uint32_t wire_id) const {
  if (wire_id >= wire_type_id_by_wire_.size()) {
    return DeviceResources::Device::WireCategory::SPECIAL;
  }
  std::uint32_t type_id = wire_type_id_by_wire_[wire_id];
  if (type_id >= wire_type_categories_.size()) {
    return DeviceResources::Device::WireCategory::SPECIAL;
  }
  return wire_type_categories_[type_id];
}

bool DeviceIndex::IsGeneralWire(std::uint32_t wire_id) const {
  return GetWireCategoryForWire(wire_id) == DeviceResources::Device::WireCategory::GENERAL;
}

void DeviceIndex::LogSampledNodes(std::size_t sample_count) const {
  if (node_wires_.empty()) {
    std::cout << "[index] sample_nodes: <none>\n";
    return;
  }

  std::size_t count = std::min(sample_count, node_wires_.size());
  std::mt19937 rng(12345);
  std::uniform_int_distribution<std::uint32_t> dist(
      0, static_cast<std::uint32_t>(node_wires_.size() - 1));
  std::unordered_set<std::uint32_t> picked;
  picked.reserve(count);

  while (picked.size() < count) {
    picked.insert(dist(rng));
  }

  std::vector<std::uint32_t> ordered(picked.begin(), picked.end());
  std::sort(ordered.begin(), ordered.end());

  for (std::uint32_t node_id : ordered) {
    const auto& wires = node_wires_[node_id];
    std::uint32_t base_wire = wires.empty() ? kInvalidId : wires.front();
    std::string base_type = "<none>";
    if (base_wire != kInvalidId && base_wire < wire_type_id_by_wire_.size()) {
      std::uint32_t type_id = wire_type_id_by_wire_[base_wire];
      if (type_id < wire_type_names_.size()) {
        base_type = wire_type_names_[type_id];
      } else {
        base_type = "<wireType " + std::to_string(type_id) + ">";
      }
    }
    long long base_wire_print = (base_wire == kInvalidId)
                                    ? -1
                                    : static_cast<long long>(base_wire);
    std::cout << "[index] nodeId=" << node_id << " wireCount=" << wires.size()
              << " baseWireId=" << base_wire_print
              << " baseWireTypeName=" << base_type << "\n";
  }
}
