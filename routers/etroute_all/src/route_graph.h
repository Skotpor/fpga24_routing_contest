#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

#include "device_index.h"
#include "device_reader.h"

class RouteGraph {
 public:
  // Full edge struct for callback compatibility
  struct Edge {
    std::uint32_t to_node_id = DeviceIndex::kInvalidId;
    std::uint32_t tile_id = DeviceIndex::kInvalidId;
    std::uint32_t tile_type_id = DeviceIndex::kInvalidId;
    std::uint32_t wire0_id = DeviceIndex::kInvalidId;
    std::uint32_t wire1_id = DeviceIndex::kInvalidId;
    std::uint32_t wire0_local_id = DeviceIndex::kInvalidId;
    std::uint32_t wire1_local_id = DeviceIndex::kInvalidId;
    std::uint32_t pip_id = DeviceIndex::kInvalidId;
    bool forward = true;
  };

  bool Build(const DeviceReader& device_reader,
             const DeviceIndex& device_index,
             bool allow_pseudo_pips);

  template <typename Callback>
  bool ForEachOutgoingEdgeUnsorted(std::uint32_t node_id, Callback cb) const {
    if (device_index_ == nullptr || node_id == DeviceIndex::kInvalidId) {
      return true;
    }
    const auto& node_wires = device_index_->GetNodeWires(node_id);
    for (std::uint32_t wire0_id : node_wires) {
      std::uint32_t tile_id = device_index_->GetTileIdForWire(wire0_id);
      if (tile_id == DeviceIndex::kInvalidId) {
        continue;
      }
      std::uint32_t tile_type_id = device_index_->GetTileTypeIdForWire(wire0_id);
      if (tile_type_id == DeviceIndex::kInvalidId ||
          tile_type_id >= tile_type_indices_.size()) {
        continue;
      }
      std::uint32_t local_wire0 = device_index_->GetLocalWireIdForWire(wire0_id);
      if (local_wire0 == DeviceIndex::kInvalidId) {
        continue;
      }
      const auto& out_list = tile_type_indices_[tile_type_id].out_pips_by_wire0[local_wire0];
      for (const auto& out_pip : out_list) {
        std::uint32_t wire1_id =
            device_index_->GetWireIdForTileWire(tile_id, out_pip.wire1_local_id);
        if (wire1_id == DeviceIndex::kInvalidId) {
          continue;
        }
        std::uint32_t node1 = device_index_->GetNodeIdForWire(wire1_id);
        if (node1 == DeviceIndex::kInvalidId) {
          continue;
        }
        Edge edge;
        edge.to_node_id = node1;
        edge.tile_id = tile_id;
        edge.tile_type_id = tile_type_id;
        edge.wire0_id = wire0_id;
        edge.wire1_id = wire1_id;
        edge.wire0_local_id = local_wire0;
        edge.wire1_local_id = out_pip.wire1_local_id;
        edge.pip_id = out_pip.pip_id;
        edge.forward = out_pip.forward;
        if (!cb(edge)) {
          return false;
        }
      }
    }
    return true;
  }

  const std::vector<Edge>* GetOutgoingEdges(std::uint32_t node_id) const {
    if (node_id == DeviceIndex::kInvalidId) {
      return nullptr;
    }
    if (node_id >= edge_cache_index_.size()) {
      return nullptr;
    }
    int cache_index = edge_cache_index_[node_id];
    if (cache_index >= 0) {
      return &edge_cache_storage_[static_cast<std::size_t>(cache_index)];
    }
    if (cache_index == kEdgeCacheEmpty) {
      return nullptr;
    }
    if (device_index_ == nullptr) {
      return nullptr;
    }
    const auto& node_wires = device_index_->GetNodeWires(node_id);
    scratch_edges_.clear();
    for (std::uint32_t wire0_id : node_wires) {
      std::uint32_t tile_id = device_index_->GetTileIdForWire(wire0_id);
      if (tile_id == DeviceIndex::kInvalidId) {
        continue;
      }
      std::uint32_t tile_type_id = device_index_->GetTileTypeIdForWire(wire0_id);
      if (tile_type_id == DeviceIndex::kInvalidId ||
          tile_type_id >= tile_type_indices_.size()) {
        continue;
      }
      std::uint32_t local_wire0 = device_index_->GetLocalWireIdForWire(wire0_id);
      if (local_wire0 == DeviceIndex::kInvalidId) {
        continue;
      }
      const auto& out_list = tile_type_indices_[tile_type_id].out_pips_by_wire0[local_wire0];
      for (const auto& out_pip : out_list) {
        std::uint32_t wire1_id =
            device_index_->GetWireIdForTileWire(tile_id, out_pip.wire1_local_id);
        if (wire1_id == DeviceIndex::kInvalidId) {
          continue;
        }
        std::uint32_t node1 = device_index_->GetNodeIdForWire(wire1_id);
        if (node1 == DeviceIndex::kInvalidId) {
          continue;
        }
        Edge edge;
        edge.to_node_id = node1;
        edge.tile_id = tile_id;
        edge.tile_type_id = tile_type_id;
        edge.wire0_id = wire0_id;
        edge.wire1_id = wire1_id;
        edge.wire0_local_id = local_wire0;
        edge.wire1_local_id = out_pip.wire1_local_id;
        edge.pip_id = out_pip.pip_id;
        edge.forward = out_pip.forward;
        scratch_edges_.push_back(edge);
      }
    }
    if (scratch_edges_.empty()) {
      edge_cache_index_[node_id] = kEdgeCacheEmpty;
      return nullptr;
    }
    std::sort(scratch_edges_.begin(), scratch_edges_.end(),
              [](const Edge& a, const Edge& b) {
                if (a.to_node_id != b.to_node_id) {
                  return a.to_node_id < b.to_node_id;
                }
                if (a.tile_id != b.tile_id) {
                  return a.tile_id < b.tile_id;
                }
                if (a.pip_id != b.pip_id) {
                  return a.pip_id < b.pip_id;
                }
                if (a.wire0_local_id != b.wire0_local_id) {
                  return a.wire0_local_id < b.wire0_local_id;
                }
                if (a.wire1_local_id != b.wire1_local_id) {
                  return a.wire1_local_id < b.wire1_local_id;
                }
                if (a.forward != b.forward) {
                  return a.forward < b.forward;
                }
                return false;
              });
    edge_cache_storage_.push_back(scratch_edges_);
    edge_cache_index_[node_id] =
        static_cast<int>(edge_cache_storage_.size() - 1);
    return &edge_cache_storage_.back();
  }

  template <typename Callback>
  void ForEachOutgoingEdge(std::uint32_t node_id, Callback cb) const {
    const auto* edges = GetOutgoingEdges(node_id);
    if (!edges) {
      return;
    }
    for (const auto& edge : *edges) {
      cb(edge);
    }
  }

 private:
  static constexpr int kEdgeCacheMissing = -1;
  static constexpr int kEdgeCacheEmpty = -2;

  struct OutPip {
    std::uint32_t wire1_local_id = DeviceIndex::kInvalidId;
    std::uint32_t pip_id = DeviceIndex::kInvalidId;
    bool forward = true;
  };

  struct TileTypeIndex {
    std::vector<std::vector<OutPip>> out_pips_by_wire0;
  };

  const DeviceIndex* device_index_ = nullptr;
  std::vector<TileTypeIndex> tile_type_indices_;
  std::uint64_t total_pips_ = 0;
  mutable std::vector<Edge> scratch_edges_;
  mutable std::vector<int> edge_cache_index_;
  mutable std::vector<std::vector<Edge>> edge_cache_storage_;

};
