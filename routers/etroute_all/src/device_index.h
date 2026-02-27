#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

#include "DeviceResources.capnp.h"

class DeviceIndex {
 public:
  static constexpr std::uint32_t kInvalidId =
      std::numeric_limits<std::uint32_t>::max();

  bool Build(const DeviceResources::Device::Reader& device,
             const std::vector<std::string>& strings,
             std::string* error);

  std::uint32_t GetTileId(const std::string& tile_name) const;
  std::uint32_t GetTileTypeId(std::uint32_t tile_id) const;
  std::uint32_t GetTileIdForWire(std::uint32_t wire_id) const;
  std::uint32_t GetTileTypeIdForWire(std::uint32_t wire_id) const;
  std::uint32_t GetLocalWireIdForWire(std::uint32_t wire_id) const;
  std::uint32_t GetNodeIdForWire(std::uint32_t wire_id) const;
  const std::vector<std::uint32_t>& GetNodeWires(std::uint32_t node_id) const;
  std::uint32_t GetWireIdForTileWire(std::uint32_t tile_id,
                                     std::uint32_t local_wire_id) const;
  std::uint32_t GetWireTypeIdForWire(std::uint32_t wire_id) const;
  const std::string& GetWireTypeNameById(std::uint32_t wire_type_id) const;
  const std::string& GetWireTypeNameForWire(std::uint32_t wire_id) const;
  DeviceResources::Device::WireCategory GetWireCategoryForWire(
      std::uint32_t wire_id) const;
  bool IsGeneralWire(std::uint32_t wire_id) const;

  void LogSampledNodes(std::size_t sample_count) const;

  // Tile name → type_id iteration (for embedding tile map export).
  const std::unordered_map<std::string, std::uint32_t>& TileNameMap() const {
    return tile_name_to_id_;
  }
  std::uint32_t NumTiles() const {
    return static_cast<std::uint32_t>(tile_id_to_type_id_.size());
  }

  const std::string& last_error() const { return last_error_; }

 private:
  void Reset();

  std::unordered_map<std::string, std::uint32_t> tile_name_to_id_;
  std::vector<std::uint32_t> tile_id_to_type_id_;
  std::vector<std::uint32_t> wire_id_to_node_id_;
  std::vector<std::uint32_t> wire_id_to_tile_id_;
  std::vector<std::uint32_t> wire_id_to_tile_type_id_;
  std::vector<std::uint32_t> wire_id_to_local_wire_id_;
  std::vector<std::vector<std::uint32_t>> node_wires_;
  std::vector<std::vector<std::uint32_t>> tile_local_wire_to_wire_id_;
  std::vector<std::uint32_t> wire_type_id_by_wire_;
  std::vector<std::string> wire_type_names_;
  std::vector<DeviceResources::Device::WireCategory> wire_type_categories_;
  std::string last_error_;
};
