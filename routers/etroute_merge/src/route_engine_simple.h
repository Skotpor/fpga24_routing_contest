#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

#include "device_index.h"
#include "device_reader.h"
#include "phys_netlist.h"
#include "route_graph.h"

struct SimpleRouteConfig {
  std::uint32_t max_explore_nodes = 50000;
  double wirelength_weight = 1.0;
  bool use_bbox = false;
  int bbox_margin = 0;
};

struct SimpleRouteStats {
  std::uint32_t expansions = 0;
  std::uint32_t visited = 0;
};

enum class FailReason {
  NO_ENDPOINT,
  NO_PATH,
  OVER_BUDGET,
  INTERNAL,
};

enum class EndpointDir {
  kUnknown,
  kSource,
  kSink,
};

class RouteEngineSimple {
 public:
  RouteEngineSimple(const DeviceReader& device_reader,
                    const DeviceIndex& device_index,
                    const RouteGraph& route_graph,
                    const PhysNetlist& phys_netlist);

  void SetConfig(const SimpleRouteConfig& config) { config_ = config; }
  void SetEndpointFallbackEnabled(bool enabled) {
    endpoint_fallback_enabled_ = enabled;
  }

  bool ResolveSourceNodeId(std::uint32_t net_index,
                           std::uint32_t source_index,
                           std::uint32_t* out_node_id,
                           PhysNetlist::StubEndpoint::Kind* out_kind = nullptr,
                           bool* out_fallback_used = nullptr) const;
  bool ResolveStubTargetNodeId(const PhysNetlist::ConnKey& key,
                               std::uint32_t* out_node_id,
                               PhysNetlist::StubEndpoint::Kind* out_kind = nullptr,
                               bool* out_fallback_used = nullptr) const;
  bool ResolveSitePinToNodeByName(const std::string& site_name,
                                  const std::string& pin_name,
                                  std::uint32_t* out_node_id,
                                  EndpointDir dir = EndpointDir::kUnknown) const;
  bool CollectSitePinPinfeedCandidates(const std::string& site_name,
                                       const std::string& pin_name,
                                       EndpointDir dir,
                                       std::vector<std::uint32_t>* out_nodes,
                                       std::uint32_t max_explore = 200) const;
  bool CollectSitePinAltNodes(const std::string& site_name,
                              const std::string& pin_name,
                              EndpointDir dir,
                              std::vector<std::uint32_t>* out_nodes) const;
  bool ResolveTileWireToNode(const std::string& tile_name,
                             const std::string& wire_name,
                             std::uint32_t* out_node_id) const;

  bool RouteOneStub(std::uint32_t source_node_id,
                    std::uint32_t target_node_id,
                    std::vector<PhysNetlist::PipStep>& out_steps,
                    FailReason* out_reason,
                    SimpleRouteStats* out_stats);

 private:
  struct SiteInfo {
    std::uint32_t tile_id = DeviceIndex::kInvalidId;
    std::uint32_t tile_type_id = DeviceIndex::kInvalidId;
    std::uint32_t site_type_index = DeviceIndex::kInvalidId;
  };
  struct SitePinWireInfo {
    SiteInfo info;
    std::uint32_t node_id = DeviceIndex::kInvalidId;
    std::string wire_name;
    bool pin_is_input = false;
    bool pin_is_output = false;
  };

  struct PrevEdge {
    std::uint32_t tile_id = DeviceIndex::kInvalidId;
    std::uint32_t wire0_local_id = DeviceIndex::kInvalidId;
    std::uint32_t wire1_local_id = DeviceIndex::kInvalidId;
    std::uint32_t pip_id = DeviceIndex::kInvalidId;
    bool forward = true;
  };

  struct BBox {
    bool valid = false;
    int minx = 0;
    int miny = 0;
    int maxx = 0;
    int maxy = 0;
  };

  bool BuildMaps();
  bool ResolveEndpointToNode(const PhysNetlist::StubEndpoint& endpoint,
                             std::uint32_t* out_node_id,
                             EndpointDir dir) const;
  bool ResolveEndpointCandidates(
      const std::vector<PhysNetlist::StubEndpoint>& candidates,
      std::uint32_t* out_node_id,
      PhysNetlist::StubEndpoint::Kind* out_kind,
      bool* out_fallback_used,
      EndpointDir dir) const;
  bool IsHardBlockTileType(std::uint32_t tile_type_id) const;
  bool IsIntTileType(std::uint32_t tile_type_id) const;
  bool NodeHasIntTile(std::uint32_t node_id) const;
  bool NodeIsCtrlIntent(std::uint32_t node_id) const;
  bool NodeIsPinfeedOrPinbounce(std::uint32_t node_id) const;
  bool NodeHasOutgoingEdges(std::uint32_t node_id) const;
  bool NodeHasDownhillToInt(std::uint32_t node_id) const;
  bool ProjectInputPinToIntNode(std::uint32_t site_node_id,
                                std::uint32_t* out_node_id) const;
  bool ProjectOutputPinToIntNode(std::uint32_t site_node_id,
                                 std::uint32_t* out_node_id) const;
  bool ProjectHardBlockInputToIntNode(std::uint32_t site_node_id,
                                      std::uint32_t* out_node_id) const;
  bool ProjectHardBlockOutputToIntNode(std::uint32_t site_node_id,
                                       std::uint32_t* out_node_id) const;
  template <typename Callback>
  void ForEachIncomingEdge(std::uint32_t node_id, Callback cb) const;
  bool RemapCtrlWireToIntTile(const SiteInfo& info,
                              const std::string& wire_name,
                              std::uint32_t* out_node_id) const;
  bool RemapWireToNearbyIntTile(const SiteInfo& info,
                                const std::string& wire_name,
                                std::uint32_t* out_node_id) const;
  bool ResolveSitePinWire(const std::string& site_name,
                          const std::string& pin_name,
                          SitePinWireInfo* out) const;
  bool ResolveSitePinWireToNode(const SitePinWireInfo& pin_info,
                                const std::string& pin_name,
                                EndpointDir dir,
                                std::uint32_t* out_node_id) const;
  bool ResolveSitePinToNode(const std::string& site_name,
                            const std::string& pin_name,
                            std::uint32_t* out_node_id,
                            EndpointDir dir) const;
  bool ResolvePipToNode(const std::string& tile_name,
                        const std::string& wire_name,
                        std::uint32_t* out_node_id) const;

  bool ComputeBBox(std::uint32_t source_node,
                   std::uint32_t target_node,
                   int margin,
                   BBox* out_bbox) const;
  bool AllowNode(std::uint32_t node_id, const BBox& bbox) const;
  std::uint32_t Heuristic(std::uint32_t node_id,
                          std::uint32_t target_node_id,
                          const BBox& bbox) const;

  const DeviceReader& device_reader_;
  const DeviceIndex& device_index_;
  const RouteGraph& route_graph_;
  const PhysNetlist& phys_netlist_;
  SimpleRouteConfig config_;
  bool endpoint_fallback_enabled_ = true;

  std::unordered_map<std::string, SiteInfo> site_name_to_info_;
  std::vector<std::unordered_map<std::string, std::uint32_t>> site_type_pin_to_index_;
  std::vector<std::unordered_map<std::string, std::uint32_t>> tile_type_wire_name_to_local_;
  struct InPip {
    std::uint32_t wire0_local_id = DeviceIndex::kInvalidId;
    std::uint32_t pip_id = DeviceIndex::kInvalidId;
    bool forward = true;
  };
  std::vector<std::vector<std::vector<InPip>>> tile_type_in_pips_by_wire1_;

  std::vector<std::uint32_t> stamp_;
  std::vector<std::uint32_t> best_g_;
  std::vector<std::uint32_t> prev_node_;
  std::vector<PrevEdge> prev_edge_;
  std::uint32_t current_stamp_ = 1;
  mutable std::vector<std::uint32_t> endpoint_stamp_;
  mutable std::uint32_t endpoint_stamp_counter_ = 1;
  mutable std::unordered_map<std::string, std::uint32_t> ctrl_remap_cache_;
};
