#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "device_index.h"
#include "device_reader.h"
#include "route_graph.h"
#include "route_node_types.h"

class RwRouteNodeGraph {
 public:
  RwRouteNodeGraph(const DeviceReader& device_reader,
                   const DeviceIndex& device_index,
                   const RouteGraph& route_graph);

  void SetLutRoutethru(bool enabled) { lut_routethru_ = enabled; }
  void SetBlockedNodes(const std::vector<std::uint8_t>* blocked_nodes) {
    blocked_nodes_ = blocked_nodes;
  }
  void SetSlrHints(const std::vector<int>& int_y_to_slr);

  bool IsVersal() const { return is_versal_; }

  RwRouteNodeInfo GetNodeInfo(std::uint32_t node_id);
  RwRouteNodeType GetNodeType(std::uint32_t node_id);
  LocalType GetLocalType(std::uint32_t node_id);

  void ForceNodeType(std::uint32_t node_id, RwRouteNodeType type);
  void TouchNode(std::uint32_t node_id);

  template <typename Callback>
  void ForEachChildEdge(std::uint32_t node_id, Callback cb) {
    EnsureChildren(node_id);
    if (node_id >= children_edges_.size()) {
      return;
    }
    const auto& edges = children_edges_[node_id];
    for (const auto& edge : edges) {
      cb(edge);
    }
  }

  bool IsExcluded(std::uint32_t parent_node_id,
                  const RouteGraph::Edge& edge);
  bool IsAccessible(std::uint32_t child_node_id,
                    std::uint32_t sink_node_id,
                    bool is_cross_slr);

 private:
  struct NodeCacheEntry {
    bool created = false;
    bool info_ready = false;
    RwRouteNodeInfo info;
  };

  void EnsureChildren(std::uint32_t node_id);
  void EnsureNodeInfo(std::uint32_t node_id);
  void EnsureNodeCreated(std::uint32_t node_id);
  RwRouteNodeInfo ComputeNodeInfo(std::uint32_t node_id);
  RwRouteIntentKind IntentFromName(const std::string& name) const;
  bool IsExcludedTileType(std::uint32_t tile_type_id) const;
  bool IsClbTileType(std::uint32_t tile_type_id) const;
  bool AllowRoutethru(std::uint32_t base_tile_type_id,
                      const RouteGraph::Edge& edge) const;
  bool IsIntTileTypeId(std::uint32_t tile_type_id) const;
  bool IsTiedToVcc(const std::string& wire_name) const;
  bool GetTileXY(std::uint32_t tile_id, int* out_x, int* out_y) const;
  bool GetWireName(std::uint32_t tile_id,
                   std::uint32_t local_wire_id,
                   std::string* out_name) const;
  std::uint32_t GetBaseWireId(std::uint32_t node_id) const;
  bool IsUsLocalExclude(const std::string& wire_name) const;
  bool IsUsPlusLocalExclude(const std::string& wire_name) const;
  LocalType LookupLocalType(std::uint32_t tile_type_id,
                            std::uint32_t local_wire_id) const;
  void EnsureEastWestBits(std::uint32_t tile_type_id,
                          std::size_t wire_count);
  void EnsureLocalBits(std::uint32_t tile_type_id,
                       std::size_t wire_count);
  void BuildEastWestAndLocal();
  void BuildLagunaColumnHints();
  float ComputeBaseCost(std::uint32_t node_id,
                        RwRouteIntentKind intent,
                        RwRouteNodeInfo* info);
  int GetSlrForY(int y) const;

  const DeviceReader& device_reader_;
  const DeviceIndex& device_index_;
  const RouteGraph& route_graph_;
  bool is_versal_ = false;
  bool is_ultrascale_ = false;
  bool is_ultrascale_plus_ = false;
  bool lut_routethru_ = false;
  std::uint32_t int_tile_type_id_ = DeviceIndex::kInvalidId;
  std::uint32_t lag_lag_tile_type_id_ = DeviceIndex::kInvalidId;
  std::uint32_t laguna_tile_type_id_ = DeviceIndex::kInvalidId;

  const std::vector<std::uint8_t>* blocked_nodes_ = nullptr;

  std::vector<std::uint8_t> allowed_tile_type_;
  std::vector<int> tile_name_x_;
  std::vector<int> tile_name_y_;
  std::vector<std::uint8_t> tile_name_ok_;
  std::vector<std::uint32_t> tile_id_by_xy_;
  int tile_max_col_ = 0;
  int tile_max_row_ = 0;

  struct EastWestBits {
    std::vector<std::uint8_t> east;
    std::vector<std::uint8_t> west;
  };
  std::vector<EastWestBits> east_west_wires_;
  std::vector<std::vector<std::uint8_t>> local_wires_;
  std::vector<std::vector<std::uint8_t>> mux_wires_block_;
  std::unordered_map<std::uint32_t, std::vector<std::uint8_t>> laguna_i_;

  std::vector<int> next_laguna_column_;
  std::vector<int> prev_laguna_column_;
  std::vector<int> int_y_to_slr_;
  bool has_slr_hints_ = false;

  std::vector<NodeCacheEntry> node_cache_;
  std::vector<std::uint8_t> children_ready_;
  std::vector<std::vector<RouteGraph::Edge>> children_edges_;
};
