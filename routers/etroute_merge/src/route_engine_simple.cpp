#include "route_engine_simple.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstddef>
#include <cstring>
#include <deque>
#include <iostream>
#include <limits>

#include "d_ary_heap.h"

namespace {

struct QueueEntry {
  std::uint32_t node = DeviceIndex::kInvalidId;
  std::uint32_t g = 0;
  std::uint32_t f = 0;
};

struct QueueCompare {
  bool operator()(const QueueEntry& a, const QueueEntry& b) const {
    if (a.f != b.f) {
      return a.f > b.f;
    }
    if (a.g != b.g) {
      return a.g > b.g;
    }
    return a.node > b.node;
  }
};

bool StartsWith(const std::string& value, const char* prefix) {
  if (prefix == nullptr) {
    return false;
  }
  std::size_t len = std::strlen(prefix);
  return value.size() >= len && value.compare(0, len, prefix) == 0;
}

bool IsPinfeedWireName(const std::string& wire_name) {
  return StartsWith(wire_name, "IMUX_") ||
         StartsWith(wire_name, "BYPASS_") ||
         StartsWith(wire_name, "BOUNCE_") ||
         StartsWith(wire_name, "INT_NODE_IMUX_");
}

}  // namespace

RouteEngineSimple::RouteEngineSimple(const DeviceReader& device_reader,
                                     const DeviceIndex& device_index,
                                     const RouteGraph& route_graph,
                                     const PhysNetlist& phys_netlist)
    : device_reader_(device_reader),
      device_index_(device_index),
      route_graph_(route_graph),
      phys_netlist_(phys_netlist) {
  BuildMaps();
  std::size_t node_count = static_cast<std::size_t>(device_reader_.node_count());
  stamp_.assign(node_count, 0);
  best_g_.assign(node_count, 0);
  prev_node_.assign(node_count, DeviceIndex::kInvalidId);
  prev_edge_.assign(node_count, PrevEdge());
  endpoint_stamp_.assign(node_count, 0);
}

bool RouteEngineSimple::BuildMaps() {
  site_name_to_info_.clear();
  site_type_pin_to_index_.clear();
  tile_type_wire_name_to_local_.clear();

  auto device = device_reader_.device();
  auto tile_types = device.getTileTypeList();
  auto tiles = device.getTileList();
  auto site_types = device.getSiteTypeList();
  const auto& strings = device_reader_.strings();

  site_name_to_info_.reserve(tiles.size());
  for (std::uint32_t tile_id = 0; tile_id < tiles.size(); ++tile_id) {
    auto tile = tiles[tile_id];
    std::uint32_t tile_type_id = tile.getType();
    auto sites = tile.getSites();
    for (std::uint32_t site_idx = 0; site_idx < sites.size(); ++site_idx) {
      auto site = sites[site_idx];
      std::uint32_t name_idx = site.getName();
      if (name_idx < strings.size()) {
        SiteInfo info;
        info.tile_id = tile_id;
        info.tile_type_id = tile_type_id;
        info.site_type_index = site.getType();
        site_name_to_info_[strings[name_idx]] = info;
      }
    }
  }

  site_type_pin_to_index_.resize(site_types.size());
  for (std::uint32_t site_type_id = 0; site_type_id < site_types.size(); ++site_type_id) {
    auto site_type = site_types[site_type_id];
    auto pins = site_type.getPins();
    auto& map = site_type_pin_to_index_[site_type_id];
    map.reserve(pins.size());
    for (std::uint32_t pin_idx = 0; pin_idx < pins.size(); ++pin_idx) {
      std::uint32_t pin_name_idx = pins[pin_idx].getName();
      if (pin_name_idx < strings.size()) {
        map[strings[pin_name_idx]] = pin_idx;
      }
    }
  }

  tile_type_wire_name_to_local_.resize(tile_types.size());
  for (std::uint32_t tile_type_id = 0; tile_type_id < tile_types.size(); ++tile_type_id) {
    auto tile_type = tile_types[tile_type_id];
    auto wires = tile_type.getWires();
    auto& map = tile_type_wire_name_to_local_[tile_type_id];
    map.reserve(wires.size());
    for (std::uint32_t local_wire_id = 0; local_wire_id < wires.size(); ++local_wire_id) {
      std::uint32_t wire_name_idx = wires[local_wire_id];
      if (wire_name_idx < strings.size()) {
        map[strings[wire_name_idx]] = local_wire_id;
      }
    }
  }

  tile_type_in_pips_by_wire1_.clear();
  tile_type_in_pips_by_wire1_.resize(tile_types.size());
  for (std::uint32_t tile_type_id = 0; tile_type_id < tile_types.size(); ++tile_type_id) {
    auto tile_type = tile_types[tile_type_id];
    auto wires = tile_type.getWires();
    auto pips = tile_type.getPips();
    auto& in_map = tile_type_in_pips_by_wire1_[tile_type_id];
    in_map.clear();
    in_map.resize(wires.size());
    for (std::uint32_t pip_id = 0; pip_id < pips.size(); ++pip_id) {
      auto pip = pips[pip_id];
      std::uint32_t wire0 = pip.getWire0();
      std::uint32_t wire1 = pip.getWire1();
      bool directional = pip.getDirectional();
      if (wire1 < in_map.size()) {
        InPip in;
        in.wire0_local_id = wire0;
        in.pip_id = pip_id;
        in.forward = true;
        in_map[wire1].push_back(in);
      }
      if (!directional && wire0 < in_map.size()) {
        InPip in;
        in.wire0_local_id = wire1;
        in.pip_id = pip_id;
        in.forward = false;
        in_map[wire0].push_back(in);
      }
    }
  }

  return true;
}

bool RouteEngineSimple::ResolveSourceNodeId(std::uint32_t net_index,
                                            std::uint32_t source_index,
                                            std::uint32_t* out_node_id,
                                            PhysNetlist::StubEndpoint::Kind* out_kind,
                                            bool* out_fallback_used) const {
  if (out_node_id == nullptr) {
    return false;
  }
  std::vector<PhysNetlist::StubEndpoint> candidates;
  if (!phys_netlist_.GetSourceEndpointCandidates(net_index, source_index,
                                                 &candidates)) {
    return false;
  }
  if (!endpoint_fallback_enabled_) {
    candidates.erase(
        std::remove_if(candidates.begin(), candidates.end(),
                       [](const PhysNetlist::StubEndpoint& ep) {
                         return ep.kind != PhysNetlist::StubEndpoint::Kind::SitePin;
                       }),
        candidates.end());
  }
  if (candidates.empty()) {
    return false;
  }
  return ResolveEndpointCandidates(candidates, out_node_id, out_kind,
                                   out_fallback_used,
                                   EndpointDir::kSource);
}

bool RouteEngineSimple::ResolveStubTargetNodeId(const PhysNetlist::ConnKey& key,
                                                std::uint32_t* out_node_id,
                                                PhysNetlist::StubEndpoint::Kind* out_kind,
                                                bool* out_fallback_used) const {
  if (out_node_id == nullptr) {
    return false;
  }
  std::vector<PhysNetlist::StubEndpoint> candidates;
  if (!phys_netlist_.GetStubEndpointCandidates(key, &candidates)) {
    return false;
  }
  if (!endpoint_fallback_enabled_) {
    candidates.erase(
        std::remove_if(candidates.begin(), candidates.end(),
                       [](const PhysNetlist::StubEndpoint& ep) {
                         return ep.kind != PhysNetlist::StubEndpoint::Kind::SitePin;
                       }),
        candidates.end());
  }
  if (candidates.empty()) {
    return false;
  }
  return ResolveEndpointCandidates(candidates, out_node_id, out_kind,
                                   out_fallback_used,
                                   EndpointDir::kSink);
}

bool RouteEngineSimple::ResolveSitePinToNodeByName(
    const std::string& site_name,
    const std::string& pin_name,
    std::uint32_t* out_node_id,
    EndpointDir dir) const {
  return ResolveSitePinToNode(site_name, pin_name, out_node_id, dir);
}

bool RouteEngineSimple::ResolveTileWireToNode(
    const std::string& tile_name,
    const std::string& wire_name,
    std::uint32_t* out_node_id) const {
  return ResolvePipToNode(tile_name, wire_name, out_node_id);
}

bool RouteEngineSimple::ResolveEndpointToNode(const PhysNetlist::StubEndpoint& endpoint,
                                              std::uint32_t* out_node_id,
                                              EndpointDir dir) const {
  if (out_node_id == nullptr) {
    return false;
  }

  switch (endpoint.kind) {
    case PhysNetlist::StubEndpoint::Kind::SitePin:
    case PhysNetlist::StubEndpoint::Kind::BelPin: {
      const std::string& site_name = phys_netlist_.GetString(endpoint.site);
      const std::string& pin_name = phys_netlist_.GetString(endpoint.pin);
      return ResolveSitePinToNode(site_name, pin_name, out_node_id, dir);
    }
    case PhysNetlist::StubEndpoint::Kind::Pip: {
      const std::string& tile_name = phys_netlist_.GetString(endpoint.tile);
      const std::string& wire_name = phys_netlist_.GetString(endpoint.wire1);
      return ResolvePipToNode(tile_name, wire_name, out_node_id);
    }
    default:
      return false;
  }
}

bool RouteEngineSimple::ResolveEndpointCandidates(
    const std::vector<PhysNetlist::StubEndpoint>& candidates,
    std::uint32_t* out_node_id,
    PhysNetlist::StubEndpoint::Kind* out_kind,
    bool* out_fallback_used,
    EndpointDir dir) const {
  if (out_node_id == nullptr) {
    return false;
  }
  if (out_kind) {
    *out_kind = PhysNetlist::StubEndpoint::Kind::Unknown;
  }
  if (out_fallback_used) {
    *out_fallback_used = false;
  }
  for (std::size_t idx = 0; idx < candidates.size(); ++idx) {
    if (ResolveEndpointToNode(candidates[idx], out_node_id, dir)) {
      if (out_kind) {
        *out_kind = candidates[idx].kind;
      }
      if (out_fallback_used) {
        *out_fallback_used = (idx > 0);
      }
      return true;
    }
  }
  return false;
}

bool RouteEngineSimple::IsHardBlockTileType(std::uint32_t tile_type_id) const {
  auto tile_types = device_reader_.device().getTileTypeList();
  const auto& strings = device_reader_.strings();
  if (tile_type_id >= tile_types.size()) {
    return false;
  }
  std::uint32_t name_idx = tile_types[tile_type_id].getName();
  if (name_idx >= strings.size()) {
    return false;
  }
  const std::string& name = strings[name_idx];
  return name.find("BRAM") != std::string::npos ||
         name.find("DSP") != std::string::npos;
}

bool RouteEngineSimple::IsIntTileType(std::uint32_t tile_type_id) const {
  auto tile_types = device_reader_.device().getTileTypeList();
  const auto& strings = device_reader_.strings();
  if (tile_type_id >= tile_types.size()) {
    return false;
  }
  std::uint32_t name_idx = tile_types[tile_type_id].getName();
  if (name_idx >= strings.size()) {
    return false;
  }
  const std::string& name = strings[name_idx];
  if (name == "INT") {
    return true;
  }
  if (StartsWith(name, "INT_") && !StartsWith(name, "INTF")) {
    return true;
  }
  return false;
}

bool RouteEngineSimple::NodeHasIntTile(std::uint32_t node_id) const {
  if (node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const auto& wires = device_index_.GetNodeWires(node_id);
  for (std::uint32_t wire_id : wires) {
    std::uint32_t tile_type_id = device_index_.GetTileTypeIdForWire(wire_id);
    if (tile_type_id == DeviceIndex::kInvalidId) {
      continue;
    }
    if (IsIntTileType(tile_type_id)) {
      return true;
    }
  }
  return false;
}

bool RouteEngineSimple::NodeIsCtrlIntent(std::uint32_t node_id) const {
  if (node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const auto& wires = device_index_.GetNodeWires(node_id);
  for (std::uint32_t wire_id : wires) {
    const std::string& intent = device_index_.GetWireTypeNameForWire(wire_id);
    if (intent == "NODE_CLE_CTRL" || intent == "NODE_INTF_CTRL") {
      return true;
    }
  }
  return false;
}

bool RouteEngineSimple::NodeIsPinfeedOrPinbounce(std::uint32_t node_id) const {
  if (node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const auto& wires = device_index_.GetNodeWires(node_id);
  for (std::uint32_t wire_id : wires) {
    const std::string& intent = device_index_.GetWireTypeNameForWire(wire_id);
    if (intent == "NODE_PINFEED" || intent == "NODE_PINBOUNCE") {
      return true;
    }
  }
  return false;
}

bool RouteEngineSimple::NodeHasOutgoingEdges(std::uint32_t node_id) const {
  if (node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const auto* edges = route_graph_.GetOutgoingEdges(node_id);
  return edges != nullptr && !edges->empty();
}

bool RouteEngineSimple::NodeHasDownhillToInt(std::uint32_t node_id) const {
  if (node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  bool found = false;
  route_graph_.ForEachOutgoingEdgeUnsorted(
      node_id, [&](const RouteGraph::Edge& edge) {
        if (NodeHasIntTile(edge.to_node_id)) {
          found = true;
          return false;
        }
        return true;
      });
  return found;
}

bool RouteEngineSimple::ProjectInputPinToIntNode(
    std::uint32_t site_node_id,
    std::uint32_t* out_node_id) const {
  if (out_node_id == nullptr || site_node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const std::size_t node_count = endpoint_stamp_.size();
  if (node_count == 0 || site_node_id >= node_count) {
    return false;
  }
  if (NodeHasIntTile(site_node_id) || NodeIsCtrlIntent(site_node_id)) {
    *out_node_id = site_node_id;
    return true;
  }

  std::uint32_t stamp = ++endpoint_stamp_counter_;
  if (stamp == 0) {
    std::fill(endpoint_stamp_.begin(), endpoint_stamp_.end(), 0);
    stamp = ++endpoint_stamp_counter_;
  }

  std::deque<std::uint32_t> queue;
  queue.push_back(site_node_id);
  endpoint_stamp_[site_node_id] = stamp;

  const std::size_t max_explore = 40;
  std::size_t explored = 0;
  bool found = false;

  while (!queue.empty() && explored < max_explore && !found) {
    std::uint32_t node_id = queue.front();
    queue.pop_front();
    ++explored;

    ForEachIncomingEdge(node_id, [&](std::uint32_t prev_node) {
      if (found || prev_node >= node_count) {
        return;
      }
      if (endpoint_stamp_[prev_node] == stamp) {
        return;
      }
      endpoint_stamp_[prev_node] = stamp;
      if (NodeHasIntTile(prev_node) || NodeIsCtrlIntent(prev_node)) {
        *out_node_id = prev_node;
        found = true;
        return;
      }
      queue.push_back(prev_node);
    });
  }

  return found;
}

bool RouteEngineSimple::ProjectOutputPinToIntNode(
    std::uint32_t site_node_id,
    std::uint32_t* out_node_id) const {
  if (out_node_id == nullptr || site_node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const std::size_t node_count = endpoint_stamp_.size();
  if (node_count == 0 || site_node_id >= node_count) {
    return false;
  }
  if (NodeHasDownhillToInt(site_node_id)) {
    *out_node_id = site_node_id;
    return true;
  }

  std::uint32_t stamp = ++endpoint_stamp_counter_;
  if (stamp == 0) {
    std::fill(endpoint_stamp_.begin(), endpoint_stamp_.end(), 0);
    stamp = ++endpoint_stamp_counter_;
  }

  std::deque<std::uint32_t> queue;
  queue.push_back(site_node_id);
  endpoint_stamp_[site_node_id] = stamp;

  const std::size_t max_explore = 20;
  std::size_t explored = 0;
  bool found = false;

  while (!queue.empty() && explored < max_explore && !found) {
    std::uint32_t node_id = queue.front();
    queue.pop_front();
    ++explored;

    route_graph_.ForEachOutgoingEdgeUnsorted(
        node_id, [&](const RouteGraph::Edge& edge) {
          if (found) {
            return true;
          }
          std::uint32_t next = edge.to_node_id;
          if (next >= node_count) {
            return true;
          }
          if (endpoint_stamp_[next] == stamp) {
            return true;
          }
          endpoint_stamp_[next] = stamp;
          if (NodeHasDownhillToInt(next)) {
            *out_node_id = next;
            found = true;
            return true;
          }
          queue.push_back(next);
          return true;
        });
  }

  return found;
}

template <typename Callback>
void RouteEngineSimple::ForEachIncomingEdge(std::uint32_t node_id, Callback cb) const {
  if (node_id == DeviceIndex::kInvalidId) {
    return;
  }
  const auto& node_wires = device_index_.GetNodeWires(node_id);
  for (std::uint32_t wire1_id : node_wires) {
    std::uint32_t tile_id = device_index_.GetTileIdForWire(wire1_id);
    if (tile_id == DeviceIndex::kInvalidId) {
      continue;
    }
    std::uint32_t tile_type_id = device_index_.GetTileTypeIdForWire(wire1_id);
    if (tile_type_id == DeviceIndex::kInvalidId ||
        tile_type_id >= tile_type_in_pips_by_wire1_.size()) {
      continue;
    }
    std::uint32_t local_wire1 = device_index_.GetLocalWireIdForWire(wire1_id);
    if (local_wire1 == DeviceIndex::kInvalidId) {
      continue;
    }
    const auto& in_list = tile_type_in_pips_by_wire1_[tile_type_id];
    if (local_wire1 >= in_list.size()) {
      continue;
    }
    for (const auto& in_pip : in_list[local_wire1]) {
      std::uint32_t wire0_id =
          device_index_.GetWireIdForTileWire(tile_id, in_pip.wire0_local_id);
      if (wire0_id == DeviceIndex::kInvalidId) {
        continue;
      }
      std::uint32_t node0 = device_index_.GetNodeIdForWire(wire0_id);
      if (node0 == DeviceIndex::kInvalidId) {
        continue;
      }
      cb(node0);
    }
  }
}

bool RouteEngineSimple::ProjectHardBlockInputToIntNode(
    std::uint32_t site_node_id,
    std::uint32_t* out_node_id) const {
  if (out_node_id == nullptr || site_node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const std::size_t node_count = endpoint_stamp_.size();
  if (node_count == 0) {
    return false;
  }
  std::uint32_t stamp = ++endpoint_stamp_counter_;
  if (stamp == 0) {
    std::fill(endpoint_stamp_.begin(), endpoint_stamp_.end(), 0);
    stamp = ++endpoint_stamp_counter_;
  }

  std::deque<std::uint32_t> queue;
  queue.push_back(site_node_id);
  endpoint_stamp_[site_node_id] = stamp;

  const std::size_t max_explore = 200;
  std::size_t explored = 0;
  std::uint32_t fallback_int = DeviceIndex::kInvalidId;

  while (!queue.empty() && explored < max_explore) {
    std::uint32_t node_id = queue.front();
    queue.pop_front();
    ++explored;

    if (NodeHasIntTile(node_id)) {
      if (NodeIsPinfeedOrPinbounce(node_id)) {
        *out_node_id = node_id;
        return true;
      }
      if (fallback_int == DeviceIndex::kInvalidId) {
        fallback_int = node_id;
      }
    }

    ForEachIncomingEdge(node_id, [&](std::uint32_t prev_node) {
      if (prev_node >= node_count) {
        return;
      }
      if (endpoint_stamp_[prev_node] == stamp) {
        return;
      }
      endpoint_stamp_[prev_node] = stamp;
      queue.push_back(prev_node);
    });
  }

  if (fallback_int != DeviceIndex::kInvalidId) {
    *out_node_id = fallback_int;
    return true;
  }
  return false;
}

bool RouteEngineSimple::ProjectHardBlockOutputToIntNode(
    std::uint32_t site_node_id,
    std::uint32_t* out_node_id) const {
  if (out_node_id == nullptr || site_node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const std::size_t node_count = endpoint_stamp_.size();
  if (node_count == 0) {
    return false;
  }
  std::uint32_t stamp = ++endpoint_stamp_counter_;
  if (stamp == 0) {
    std::fill(endpoint_stamp_.begin(), endpoint_stamp_.end(), 0);
    stamp = ++endpoint_stamp_counter_;
  }

  std::deque<std::uint32_t> queue;
  queue.push_back(site_node_id);
  endpoint_stamp_[site_node_id] = stamp;

  const std::size_t max_explore = 200;
  std::size_t explored = 0;
  std::uint32_t fallback_int = DeviceIndex::kInvalidId;
  std::uint32_t fallback_downhill = DeviceIndex::kInvalidId;
  std::uint32_t fallback_any = DeviceIndex::kInvalidId;

  while (!queue.empty() && explored < max_explore) {
    std::uint32_t node_id = queue.front();
    queue.pop_front();
    ++explored;

    if (NodeHasIntTile(node_id) && NodeHasOutgoingEdges(node_id)) {
      *out_node_id = node_id;
      return true;
    }
    if (NodeHasDownhillToInt(node_id)) {
      *out_node_id = node_id;
      return true;
    }
    if (fallback_any == DeviceIndex::kInvalidId &&
        NodeHasOutgoingEdges(node_id)) {
      fallback_any = node_id;
    }
    if (fallback_int == DeviceIndex::kInvalidId && NodeHasIntTile(node_id)) {
      fallback_int = node_id;
    }

    route_graph_.ForEachOutgoingEdgeUnsorted(
        node_id, [&](const RouteGraph::Edge& edge) {
          std::uint32_t next = edge.to_node_id;
          if (next >= node_count) {
            return true;
          }
          if (endpoint_stamp_[next] == stamp) {
            return true;
          }
          endpoint_stamp_[next] = stamp;
          queue.push_back(next);
          return true;
        });
  }

  if (fallback_int != DeviceIndex::kInvalidId) {
    *out_node_id = fallback_int;
    return true;
  }
  if (fallback_downhill != DeviceIndex::kInvalidId) {
    *out_node_id = fallback_downhill;
    return true;
  }
  if (fallback_any != DeviceIndex::kInvalidId) {
    *out_node_id = fallback_any;
    return true;
  }
  return false;
}

bool RouteEngineSimple::RemapCtrlWireToIntTile(const SiteInfo& info,
                                               const std::string& wire_name,
                                               std::uint32_t* out_node_id) const {
  if (out_node_id == nullptr) {
    return false;
  }
  std::string cache_key = std::to_string(info.tile_id);
  cache_key.push_back('|');
  cache_key.append(wire_name);
  auto cache_it = ctrl_remap_cache_.find(cache_key);
  if (cache_it != ctrl_remap_cache_.end()) {
    if (cache_it->second == DeviceIndex::kInvalidId) {
      return false;
    }
    *out_node_id = cache_it->second;
    return true;
  }
  const char* debug_env = std::getenv("ETROUTE_DEBUG_CTRL_REMAP");
  const bool debug = (debug_env != nullptr && *debug_env != '\0');
  const auto& tiles = device_reader_.device().getTileList();
  const auto& strings = device_reader_.strings();
  if (info.tile_id == DeviceIndex::kInvalidId || info.tile_id >= tiles.size()) {
    return false;
  }
  if (debug) {
    std::string tile_name = std::to_string(info.tile_id);
    std::uint32_t name_idx = tiles[info.tile_id].getName();
    if (name_idx < strings.size()) {
      tile_name = strings[name_idx];
    }
    std::cout << "[route] ctrl_remap src_tile=" << tile_name
              << " wire=" << wire_name << "\n";
  }
  int col = 0;
  int row = 0;
  auto parse_tile_xy = [&](const std::string& name,
                           int* out_x,
                           int* out_y) -> bool {
    if (out_x == nullptr || out_y == nullptr) {
      return false;
    }
    std::size_t x_pos = name.rfind("_X");
    if (x_pos == std::string::npos) {
      return false;
    }
    std::size_t y_pos = name.find('Y', x_pos + 2);
    if (y_pos == std::string::npos || y_pos <= x_pos + 2) {
      return false;
    }
    std::string x_str = name.substr(x_pos + 2, y_pos - (x_pos + 2));
    std::string y_str = name.substr(y_pos + 1);
    if (x_str.empty() || y_str.empty()) {
      return false;
    }
    int x_val = 0;
    for (char c : x_str) {
      if (!std::isdigit(static_cast<unsigned char>(c))) {
        return false;
      }
      x_val = x_val * 10 + (c - '0');
    }
    int y_val = 0;
    for (char c : y_str) {
      if (!std::isdigit(static_cast<unsigned char>(c))) {
        return false;
      }
      y_val = y_val * 10 + (c - '0');
    }
    *out_x = x_val;
    *out_y = y_val;
    return true;
  };
  std::uint32_t name_idx = tiles[info.tile_id].getName();
  if (name_idx >= strings.size()) {
    ctrl_remap_cache_[cache_key] = DeviceIndex::kInvalidId;
    return false;
  }
  if (!parse_tile_xy(strings[name_idx], &col, &row)) {
    ctrl_remap_cache_[cache_key] = DeviceIndex::kInvalidId;
    return false;
  }
  auto try_tile = [&](std::uint32_t tile_id,
                      const std::string& tile_name) -> std::uint32_t {
    if (tile_id == DeviceIndex::kInvalidId) {
      return DeviceIndex::kInvalidId;
    }
    std::uint32_t tile_type = device_index_.GetTileTypeId(tile_id);
    if (tile_type == DeviceIndex::kInvalidId ||
        tile_type >= tile_type_wire_name_to_local_.size()) {
      return DeviceIndex::kInvalidId;
    }
    auto wire_it = tile_type_wire_name_to_local_[tile_type].find(wire_name);
    if (debug) {
      std::cout << "[route] ctrl_remap cand_tile=" << tile_name
                << " tile_id=" << tile_id
                << " wire_hit="
                << (wire_it != tile_type_wire_name_to_local_[tile_type].end() ? 1 : 0)
                << "\n";
    }
    if (wire_it == tile_type_wire_name_to_local_[tile_type].end()) {
      return DeviceIndex::kInvalidId;
    }
    std::uint32_t local_wire_id = wire_it->second;
    std::uint32_t wire_id =
        device_index_.GetWireIdForTileWire(tile_id, local_wire_id);
    if (wire_id == DeviceIndex::kInvalidId) {
      return DeviceIndex::kInvalidId;
    }
    std::uint32_t node_id = device_index_.GetNodeIdForWire(wire_id);
    return node_id;
  };

  // Fast path: check the adjacent INT tiles first (legacy behavior)
  const int candidate_rows[] = {row + 1, row - 1};
  for (int cand_row : candidate_rows) {
    if (cand_row < 0) {
      continue;
    }
    std::string int_name = "INT_X" + std::to_string(col) +
                           "Y" + std::to_string(cand_row);
    std::uint32_t int_tile_id = device_index_.GetTileId(int_name);
    if (debug) {
      std::cout << "[route] ctrl_remap cand_tile=" << int_name
                << " tile_id=" << int_tile_id << "\n";
    }
    std::uint32_t node_id = try_tile(int_tile_id, int_name);
    if (node_id != DeviceIndex::kInvalidId) {
      ctrl_remap_cache_[cache_key] = node_id;
      *out_node_id = node_id;
      return true;
    }
  }

  // Fallback: search nearest tile in same column that exposes this CTRL wire.
  std::uint32_t best_node = DeviceIndex::kInvalidId;
  int best_dist = std::numeric_limits<int>::max();
  bool best_is_int = false;
  for (std::uint32_t tile_id = 0; tile_id < tiles.size(); ++tile_id) {
    std::uint32_t tile_name_idx = tiles[tile_id].getName();
    if (tile_name_idx >= strings.size()) {
      continue;
    }
    int tx = 0;
    int ty = 0;
    if (!parse_tile_xy(strings[tile_name_idx], &tx, &ty)) {
      continue;
    }
    if (tx != col) {
      continue;
    }
    std::uint32_t node_id = try_tile(tile_id, strings[tile_name_idx]);
    if (node_id == DeviceIndex::kInvalidId) {
      continue;
    }
    int dist = std::abs(ty - row);
    std::uint32_t tile_type = device_index_.GetTileTypeId(tile_id);
    bool is_int = (tile_type != DeviceIndex::kInvalidId &&
                   IsIntTileType(tile_type));
    if (dist < best_dist || (dist == best_dist && is_int && !best_is_int)) {
      best_dist = dist;
      best_is_int = is_int;
      best_node = node_id;
    }
  }
  if (best_node != DeviceIndex::kInvalidId) {
    ctrl_remap_cache_[cache_key] = best_node;
    *out_node_id = best_node;
    return true;
  }

  ctrl_remap_cache_[cache_key] = DeviceIndex::kInvalidId;
  return false;
}

bool RouteEngineSimple::RemapWireToNearbyIntTile(const SiteInfo& info,
                                                 const std::string& wire_name,
                                                 std::uint32_t* out_node_id) const {
  if (out_node_id == nullptr) {
    return false;
  }
  const auto& tiles = device_reader_.device().getTileList();
  const auto& strings = device_reader_.strings();
  if (info.tile_id == DeviceIndex::kInvalidId || info.tile_id >= tiles.size()) {
    return false;
  }
  int col = static_cast<int>(tiles[info.tile_id].getCol());
  int row = static_cast<int>(tiles[info.tile_id].getRow());
  auto try_tile = [&](int tx, int ty) -> std::uint32_t {
    if (tx < 0 || ty < 0) {
      return DeviceIndex::kInvalidId;
    }
    std::string int_name = "INT_X" + std::to_string(tx) +
                           "Y" + std::to_string(ty);
    std::uint32_t tile_id = device_index_.GetTileId(int_name);
    if (tile_id == DeviceIndex::kInvalidId) {
      return DeviceIndex::kInvalidId;
    }
    std::uint32_t tile_type = device_index_.GetTileTypeId(tile_id);
    if (tile_type == DeviceIndex::kInvalidId ||
        tile_type >= tile_type_wire_name_to_local_.size()) {
      return DeviceIndex::kInvalidId;
    }
    if (!IsIntTileType(tile_type)) {
      return DeviceIndex::kInvalidId;
    }
    auto wire_it = tile_type_wire_name_to_local_[tile_type].find(wire_name);
    if (wire_it == tile_type_wire_name_to_local_[tile_type].end()) {
      return DeviceIndex::kInvalidId;
    }
    std::uint32_t local_wire_id = wire_it->second;
    std::uint32_t wire_id =
        device_index_.GetWireIdForTileWire(tile_id, local_wire_id);
    if (wire_id == DeviceIndex::kInvalidId) {
      return DeviceIndex::kInvalidId;
    }
    return device_index_.GetNodeIdForWire(wire_id);
  };

  const int max_radius = 1;
  for (int dist = 0; dist <= max_radius; ++dist) {
    for (int dy = -dist; dy <= dist; ++dy) {
      int dx_abs = dist - std::abs(dy);
      int dxs[2] = {dx_abs, -dx_abs};
      for (int i = 0; i < 2; ++i) {
        int dx = dxs[i];
        if (dx == 0 && i == 1) {
          continue;
        }
        std::uint32_t node_id = try_tile(col + dx, row + dy);
        if (node_id != DeviceIndex::kInvalidId) {
          *out_node_id = node_id;
          return true;
        }
      }
    }
  }

  (void)strings;
  return false;
}

bool RouteEngineSimple::ResolveSitePinToNode(const std::string& site_name,
                                             const std::string& pin_name,
                                             std::uint32_t* out_node_id,
                                             EndpointDir dir) const {
  SitePinWireInfo pin_info;
  if (!ResolveSitePinWire(site_name, pin_name, &pin_info)) {
    return false;
  }
  bool ok = ResolveSitePinWireToNode(pin_info, pin_name, dir, out_node_id);
  const char* debug_env = std::getenv("ETROUTE_DEBUG_PINFEED_MAP");
  if (ok && debug_env != nullptr && *debug_env != '\0') {
    std::cout << "[route] pinfeed_map site=" << site_name
              << " pin=" << pin_name
              << " site_node=" << pin_info.node_id
              << " int_node=" << *out_node_id << "\n";
  }
  return ok;
}

bool RouteEngineSimple::ResolveSitePinWire(const std::string& site_name,
                                           const std::string& pin_name,
                                           SitePinWireInfo* out) const {
  if (out == nullptr) {
    return false;
  }
  auto site_it = site_name_to_info_.find(site_name);
  if (site_it == site_name_to_info_.end()) {
    return false;
  }
  const SiteInfo& info = site_it->second;
  auto device = device_reader_.device();
  auto tile_types = device.getTileTypeList();
  auto site_types = device.getSiteTypeList();
  if (info.tile_type_id >= tile_types.size()) {
    return false;
  }
  auto tile_type = tile_types[info.tile_type_id];
  auto site_types_in_tile = tile_type.getSiteTypes();
  if (info.site_type_index >= site_types_in_tile.size()) {
    return false;
  }
  auto site_type_in_tile = site_types_in_tile[info.site_type_index];
  std::uint32_t primary_site_type = site_type_in_tile.getPrimaryType();
  if (primary_site_type >= site_types.size()) {
    return false;
  }

  std::uint32_t primary_pin_idx = DeviceIndex::kInvalidId;
  auto primary_it = site_type_pin_to_index_[primary_site_type].find(pin_name);
  if (primary_it != site_type_pin_to_index_[primary_site_type].end()) {
    primary_pin_idx = primary_it->second;
  } else {
    auto alt_site_types = site_types[primary_site_type].getAltSiteTypes();
    auto alt_maps = site_type_in_tile.getAltPinsToPrimaryPins();
    for (std::uint32_t alt_idx = 0; alt_idx < alt_site_types.size(); ++alt_idx) {
      std::uint32_t alt_site_type = alt_site_types[alt_idx];
      if (alt_site_type >= site_type_pin_to_index_.size()) {
        continue;
      }
      auto alt_it = site_type_pin_to_index_[alt_site_type].find(pin_name);
      if (alt_it == site_type_pin_to_index_[alt_site_type].end()) {
        continue;
      }
      if (alt_idx >= alt_maps.size()) {
        continue;
      }
      auto pins = alt_maps[alt_idx].getPins();
      std::uint32_t alt_pin_idx = alt_it->second;
      if (alt_pin_idx >= pins.size()) {
        continue;
      }
      primary_pin_idx = pins[alt_pin_idx];
      break;
    }
  }

  if (primary_pin_idx == DeviceIndex::kInvalidId) {
    return false;
  }

  LogicalNetlist::Netlist::Direction pin_dir =
      LogicalNetlist::Netlist::Direction::INOUT;
  auto primary_pin_list = site_types[primary_site_type].getPins();
  if (primary_pin_idx < primary_pin_list.size()) {
    pin_dir = primary_pin_list[primary_pin_idx].getDir();
  }
  bool pin_is_input =
      (pin_dir == LogicalNetlist::Netlist::Direction::INPUT ||
       pin_dir == LogicalNetlist::Netlist::Direction::INOUT);
  bool pin_is_output =
      (pin_dir == LogicalNetlist::Netlist::Direction::OUTPUT ||
       pin_dir == LogicalNetlist::Netlist::Direction::INOUT);

  auto primary_pins = site_type_in_tile.getPrimaryPinsToTileWires();
  if (primary_pin_idx >= primary_pins.size()) {
    return false;
  }
  std::uint32_t wire_name_idx = primary_pins[primary_pin_idx];
  const auto& device_strings = device_reader_.strings();
  if (wire_name_idx >= device_strings.size()) {
    return false;
  }
  const std::string& wire_name = device_strings[wire_name_idx];

  auto wire_it = tile_type_wire_name_to_local_[info.tile_type_id].find(wire_name);
  if (wire_it == tile_type_wire_name_to_local_[info.tile_type_id].end()) {
    return false;
  }
  std::uint32_t local_wire_id = wire_it->second;
  std::uint32_t wire_id =
      device_index_.GetWireIdForTileWire(info.tile_id, local_wire_id);
  if (wire_id == DeviceIndex::kInvalidId) {
    return false;
  }
  std::uint32_t node_id = device_index_.GetNodeIdForWire(wire_id);
  if (node_id == DeviceIndex::kInvalidId) {
    return false;
  }

  out->info = info;
  out->node_id = node_id;
  out->wire_name = wire_name;
  out->pin_is_input = pin_is_input;
  out->pin_is_output = pin_is_output;
  return true;
}

bool RouteEngineSimple::ResolveSitePinWireToNode(
    const SitePinWireInfo& pin_info,
    const std::string& pin_name,
    EndpointDir dir,
    std::uint32_t* out_node_id) const {
  if (out_node_id == nullptr) {
    return false;
  }
  const SiteInfo& info = pin_info.info;
  const std::string& wire_name = pin_info.wire_name;
  std::uint32_t node_id = pin_info.node_id;
  bool pin_is_input = pin_info.pin_is_input;
  bool pin_is_output = pin_info.pin_is_output;

  if (IsHardBlockTileType(info.tile_type_id)) {
    const char* ctrl_override = nullptr;
    if (pin_name == "ENBL") {
      ctrl_override = "CTRL_W6";
    } else if (pin_name == "ENBU") {
      ctrl_override = "CTRL_W7";
    }
    if (ctrl_override != nullptr || wire_name.rfind("CTRL_", 0) == 0) {
      std::string ctrl_wire = wire_name;
      if (ctrl_override != nullptr) {
        ctrl_wire = ctrl_override;
      }
      std::uint32_t remap_node = DeviceIndex::kInvalidId;
      if (RemapCtrlWireToIntTile(info, ctrl_wire, &remap_node)) {
        *out_node_id = remap_node;
        return true;
      }
    }
  }
  if (IsHardBlockTileType(info.tile_type_id) && pin_is_input) {
    std::uint32_t int_node = DeviceIndex::kInvalidId;
    if (ProjectHardBlockInputToIntNode(node_id, &int_node)) {
      *out_node_id = int_node;
      return true;
    }
  } else if (IsHardBlockTileType(info.tile_type_id) && pin_is_output) {
    std::uint32_t int_node = DeviceIndex::kInvalidId;
    if (ProjectHardBlockOutputToIntNode(node_id, &int_node)) {
      *out_node_id = int_node;
      return true;
    }
  } else if (dir == EndpointDir::kSink && pin_is_input) {
    if (NodeHasIntTile(node_id) || NodeIsCtrlIntent(node_id)) {
      *out_node_id = node_id;
      return true;
    }
    std::uint32_t int_node = DeviceIndex::kInvalidId;
    if (ProjectInputPinToIntNode(node_id, &int_node)) {
      *out_node_id = int_node;
      return true;
    }
    if (IsPinfeedWireName(wire_name) &&
        RemapWireToNearbyIntTile(info, wire_name, &int_node)) {
      *out_node_id = int_node;
      return true;
    }
    return false;
  } else if (dir == EndpointDir::kSource && pin_is_output) {
    std::uint32_t int_node = DeviceIndex::kInvalidId;
    if (ProjectOutputPinToIntNode(node_id, &int_node)) {
      *out_node_id = int_node;
      return true;
    }
    return false;
  }
  *out_node_id = node_id;
  return true;
}

bool RouteEngineSimple::CollectSitePinPinfeedCandidates(
    const std::string& site_name,
    const std::string& pin_name,
    EndpointDir dir,
    std::vector<std::uint32_t>* out_nodes,
    std::uint32_t max_explore) const {
  if (out_nodes == nullptr) {
    return false;
  }
  out_nodes->clear();

  SitePinWireInfo pin_info;
  if (!ResolveSitePinWire(site_name, pin_name, &pin_info)) {
    return false;
  }
  if (dir == EndpointDir::kSink && !pin_info.pin_is_input) {
    return false;
  }
  if (dir == EndpointDir::kSource && !pin_info.pin_is_output) {
    return false;
  }

  const std::size_t node_count = endpoint_stamp_.size();
  if (node_count == 0 || pin_info.node_id >= node_count) {
    return false;
  }

  std::uint32_t stamp = ++endpoint_stamp_counter_;
  if (stamp == 0) {
    std::fill(endpoint_stamp_.begin(), endpoint_stamp_.end(), 0);
    stamp = ++endpoint_stamp_counter_;
  }

  std::deque<std::uint32_t> queue;
  queue.push_back(pin_info.node_id);
  endpoint_stamp_[pin_info.node_id] = stamp;

  std::size_t explored = 0;
  while (!queue.empty() && explored < max_explore) {
    std::uint32_t node_id = queue.front();
    queue.pop_front();
    ++explored;

    if (NodeIsPinfeedOrPinbounce(node_id) && NodeHasIntTile(node_id)) {
      out_nodes->push_back(node_id);
    }

    if (dir == EndpointDir::kSink) {
      ForEachIncomingEdge(node_id, [&](std::uint32_t prev_node) {
        if (prev_node >= node_count) {
          return;
        }
        if (endpoint_stamp_[prev_node] == stamp) {
          return;
        }
        endpoint_stamp_[prev_node] = stamp;
        queue.push_back(prev_node);
      });
    } else {
      route_graph_.ForEachOutgoingEdgeUnsorted(
          node_id, [&](const RouteGraph::Edge& edge) {
            std::uint32_t next = edge.to_node_id;
            if (next >= node_count) {
              return true;
            }
            if (endpoint_stamp_[next] == stamp) {
              return true;
            }
            endpoint_stamp_[next] = stamp;
            queue.push_back(next);
            return true;
          });
    }
  }

  if (!out_nodes->empty()) {
    std::sort(out_nodes->begin(), out_nodes->end());
    out_nodes->erase(std::unique(out_nodes->begin(), out_nodes->end()),
                     out_nodes->end());
  }
  return !out_nodes->empty();
}

bool RouteEngineSimple::CollectSitePinAltNodes(
    const std::string& site_name,
    const std::string& pin_name,
    EndpointDir dir,
    std::vector<std::uint32_t>* out_nodes) const {
  if (out_nodes == nullptr) {
    return false;
  }
  out_nodes->clear();

  auto site_it = site_name_to_info_.find(site_name);
  if (site_it == site_name_to_info_.end()) {
    return false;
  }
  const SiteInfo& info = site_it->second;
  auto device = device_reader_.device();
  auto tile_types = device.getTileTypeList();
  auto site_types = device.getSiteTypeList();
  if (info.tile_type_id >= tile_types.size()) {
    return false;
  }
  auto tile_type = tile_types[info.tile_type_id];
  auto site_types_in_tile = tile_type.getSiteTypes();
  if (info.site_type_index >= site_types_in_tile.size()) {
    return false;
  }
  auto site_type_in_tile = site_types_in_tile[info.site_type_index];
  std::uint32_t primary_site_type = site_type_in_tile.getPrimaryType();
  if (primary_site_type >= site_types.size()) {
    return false;
  }

  std::vector<std::uint32_t> primary_pin_indices;
  auto primary_it = site_type_pin_to_index_[primary_site_type].find(pin_name);
  if (primary_it != site_type_pin_to_index_[primary_site_type].end()) {
    primary_pin_indices.push_back(primary_it->second);
  }
  auto alt_site_types = site_types[primary_site_type].getAltSiteTypes();
  auto alt_maps = site_type_in_tile.getAltPinsToPrimaryPins();
  for (std::uint32_t alt_idx = 0; alt_idx < alt_site_types.size(); ++alt_idx) {
    std::uint32_t alt_site_type = alt_site_types[alt_idx];
    if (alt_site_type >= site_type_pin_to_index_.size()) {
      continue;
    }
    auto alt_it = site_type_pin_to_index_[alt_site_type].find(pin_name);
    if (alt_it == site_type_pin_to_index_[alt_site_type].end()) {
      continue;
    }
    if (alt_idx >= alt_maps.size()) {
      continue;
    }
    auto pins = alt_maps[alt_idx].getPins();
    std::uint32_t alt_pin_idx = alt_it->second;
    if (alt_pin_idx >= pins.size()) {
      continue;
    }
    primary_pin_indices.push_back(pins[alt_pin_idx]);
  }
  if (primary_pin_indices.empty()) {
    return false;
  }
  std::sort(primary_pin_indices.begin(), primary_pin_indices.end());
  primary_pin_indices.erase(
      std::unique(primary_pin_indices.begin(), primary_pin_indices.end()),
      primary_pin_indices.end());

  LogicalNetlist::Netlist::Direction pin_dir =
      LogicalNetlist::Netlist::Direction::INOUT;
  auto primary_pin_list = site_types[primary_site_type].getPins();
  if (primary_pin_list.size() > 0) {
    pin_dir = primary_pin_list[primary_pin_indices.front()].getDir();
  }
  bool pin_is_input =
      (pin_dir == LogicalNetlist::Netlist::Direction::INPUT ||
       pin_dir == LogicalNetlist::Netlist::Direction::INOUT);
  bool pin_is_output =
      (pin_dir == LogicalNetlist::Netlist::Direction::OUTPUT ||
       pin_dir == LogicalNetlist::Netlist::Direction::INOUT);
  if (dir == EndpointDir::kSink && !pin_is_input) {
    return false;
  }
  if (dir == EndpointDir::kSource && !pin_is_output) {
    return false;
  }

  auto primary_pins = site_type_in_tile.getPrimaryPinsToTileWires();
  const auto& device_strings = device_reader_.strings();
  for (std::uint32_t primary_pin_idx : primary_pin_indices) {
    if (primary_pin_idx >= primary_pins.size()) {
      continue;
    }
    std::uint32_t wire_name_idx = primary_pins[primary_pin_idx];
    if (wire_name_idx >= device_strings.size()) {
      continue;
    }
    const std::string& wire_name = device_strings[wire_name_idx];
    auto wire_it = tile_type_wire_name_to_local_[info.tile_type_id].find(wire_name);
    if (wire_it == tile_type_wire_name_to_local_[info.tile_type_id].end()) {
      continue;
    }
    std::uint32_t local_wire_id = wire_it->second;
    std::uint32_t wire_id =
        device_index_.GetWireIdForTileWire(info.tile_id, local_wire_id);
    if (wire_id == DeviceIndex::kInvalidId) {
      continue;
    }
    std::uint32_t node_id = device_index_.GetNodeIdForWire(wire_id);
    if (node_id == DeviceIndex::kInvalidId) {
      continue;
    }
    SitePinWireInfo pin_info;
    pin_info.info = info;
    pin_info.node_id = node_id;
    pin_info.wire_name = wire_name;
    pin_info.pin_is_input = pin_is_input;
    pin_info.pin_is_output = pin_is_output;
    std::uint32_t resolved = DeviceIndex::kInvalidId;
    if (!ResolveSitePinWireToNode(pin_info, pin_name, dir, &resolved)) {
      continue;
    }
    if (resolved != DeviceIndex::kInvalidId) {
      out_nodes->push_back(resolved);
    }
  }

  if (!out_nodes->empty()) {
    std::sort(out_nodes->begin(), out_nodes->end());
    out_nodes->erase(std::unique(out_nodes->begin(), out_nodes->end()),
                     out_nodes->end());
  }
  return !out_nodes->empty();
}

bool RouteEngineSimple::ResolvePipToNode(const std::string& tile_name,
                                         const std::string& wire_name,
                                         std::uint32_t* out_node_id) const {
  std::uint32_t tile_id = device_index_.GetTileId(tile_name);
  if (tile_id == DeviceIndex::kInvalidId) {
    return false;
  }
  std::uint32_t tile_type_id = device_index_.GetTileTypeId(tile_id);
  if (tile_type_id == DeviceIndex::kInvalidId ||
      tile_type_id >= tile_type_wire_name_to_local_.size()) {
    return false;
  }
  auto wire_it = tile_type_wire_name_to_local_[tile_type_id].find(wire_name);
  if (wire_it == tile_type_wire_name_to_local_[tile_type_id].end()) {
    return false;
  }
  std::uint32_t local_wire_id = wire_it->second;
  std::uint32_t wire_id = device_index_.GetWireIdForTileWire(tile_id, local_wire_id);
  if (wire_id == DeviceIndex::kInvalidId) {
    return false;
  }
  std::uint32_t node_id = device_index_.GetNodeIdForWire(wire_id);
  if (node_id == DeviceIndex::kInvalidId) {
    return false;
  }
  *out_node_id = node_id;
  return true;
}

bool RouteEngineSimple::ComputeBBox(std::uint32_t source_node,
                                    std::uint32_t target_node,
                                    int margin,
                                    BBox* out_bbox) const {
  if (out_bbox == nullptr) {
    return false;
  }
  if (!config_.use_bbox) {
    out_bbox->valid = false;
    return false;
  }
  const auto& tile_list = device_reader_.device().getTileList();
  auto src_wires = device_index_.GetNodeWires(source_node);
  auto dst_wires = device_index_.GetNodeWires(target_node);
  if (src_wires.empty() || dst_wires.empty()) {
    out_bbox->valid = false;
    return false;
  }
  std::uint32_t src_tile = device_index_.GetTileIdForWire(src_wires.front());
  std::uint32_t dst_tile = device_index_.GetTileIdForWire(dst_wires.front());
  if (src_tile == DeviceIndex::kInvalidId || dst_tile == DeviceIndex::kInvalidId) {
    out_bbox->valid = false;
    return false;
  }
  if (src_tile >= tile_list.size() || dst_tile >= tile_list.size()) {
    out_bbox->valid = false;
    return false;
  }
  int sx = static_cast<int>(tile_list[src_tile].getCol());
  int sy = static_cast<int>(tile_list[src_tile].getRow());
  int tx = static_cast<int>(tile_list[dst_tile].getCol());
  int ty = static_cast<int>(tile_list[dst_tile].getRow());

  out_bbox->minx = std::min(sx, tx) - margin;
  out_bbox->maxx = std::max(sx, tx) + margin;
  out_bbox->miny = std::min(sy, ty) - margin;
  out_bbox->maxy = std::max(sy, ty) + margin;
  out_bbox->valid = true;
  return true;
}

bool RouteEngineSimple::AllowNode(std::uint32_t node_id, const BBox& bbox) const {
  if (!bbox.valid) {
    return true;
  }
  const auto& tile_list = device_reader_.device().getTileList();
  auto wires = device_index_.GetNodeWires(node_id);
  if (wires.empty()) {
    return true;
  }
  std::uint32_t tile_id = device_index_.GetTileIdForWire(wires.front());
  if (tile_id == DeviceIndex::kInvalidId || tile_id >= tile_list.size()) {
    return true;
  }
  int x = static_cast<int>(tile_list[tile_id].getCol());
  int y = static_cast<int>(tile_list[tile_id].getRow());
  return x >= bbox.minx && x <= bbox.maxx && y >= bbox.miny && y <= bbox.maxy;
}

std::uint32_t RouteEngineSimple::Heuristic(std::uint32_t node_id,
                                           std::uint32_t target_node_id,
                                           const BBox& bbox) const {
  if (!bbox.valid) {
    return 0;
  }
  const auto& tile_list = device_reader_.device().getTileList();
  auto node_wires = device_index_.GetNodeWires(node_id);
  auto target_wires = device_index_.GetNodeWires(target_node_id);
  if (node_wires.empty() || target_wires.empty()) {
    return 0;
  }
  std::uint32_t node_tile = device_index_.GetTileIdForWire(node_wires.front());
  std::uint32_t target_tile = device_index_.GetTileIdForWire(target_wires.front());
  if (node_tile == DeviceIndex::kInvalidId || target_tile == DeviceIndex::kInvalidId) {
    return 0;
  }
  if (node_tile >= tile_list.size() || target_tile >= tile_list.size()) {
    return 0;
  }
  int x0 = static_cast<int>(tile_list[node_tile].getCol());
  int y0 = static_cast<int>(tile_list[node_tile].getRow());
  int x1 = static_cast<int>(tile_list[target_tile].getCol());
  int y1 = static_cast<int>(tile_list[target_tile].getRow());
  int manhattan = std::abs(x0 - x1) + std::abs(y0 - y1);
  double weighted = manhattan * config_.wirelength_weight;
  if (weighted < 0.0) {
    weighted = 0.0;
  }
  if (weighted > static_cast<double>(std::numeric_limits<std::uint32_t>::max())) {
    weighted = static_cast<double>(std::numeric_limits<std::uint32_t>::max());
  }
  return static_cast<std::uint32_t>(weighted);
}

bool RouteEngineSimple::RouteOneStub(std::uint32_t source_node_id,
                                     std::uint32_t target_node_id,
                                     std::vector<PhysNetlist::PipStep>& out_steps,
                                     FailReason* out_reason,
                                     SimpleRouteStats* out_stats) {
  if (out_reason) {
    *out_reason = FailReason::INTERNAL;
  }
  if (out_stats) {
    out_stats->expansions = 0;
    out_stats->visited = 0;
  }
  out_steps.clear();

  if (source_node_id == DeviceIndex::kInvalidId ||
      target_node_id == DeviceIndex::kInvalidId) {
    if (out_reason) {
      *out_reason = FailReason::NO_ENDPOINT;
    }
    return false;
  }
  if (source_node_id >= stamp_.size() || target_node_id >= stamp_.size()) {
    if (out_reason) {
      *out_reason = FailReason::NO_ENDPOINT;
    }
    return false;
  }

  if (source_node_id == target_node_id) {
    if (out_reason) {
      *out_reason = FailReason::NO_PATH;
    }
    return false;
  }

  if (++current_stamp_ == 0) {
    std::fill(stamp_.begin(), stamp_.end(), 0);
    current_stamp_ = 1;
  }

  BBox bbox;
  ComputeBBox(source_node_id, target_node_id, config_.bbox_margin, &bbox);

  DaryPriorityQueue<4, QueueEntry, QueueCompare> queue;
  stamp_[source_node_id] = current_stamp_;
  best_g_[source_node_id] = 0;
  prev_node_[source_node_id] = DeviceIndex::kInvalidId;
  prev_edge_[source_node_id] = PrevEdge();

  QueueEntry start;
  start.node = source_node_id;
  start.g = 0;
  start.f = Heuristic(source_node_id, target_node_id, bbox);
  queue.push(start);

  std::uint32_t expansions = 0;
  std::uint32_t visited = 0;

  while (!queue.empty()) {
    QueueEntry current = queue.top();
    queue.pop();
    if (current.node >= stamp_.size()) {
      continue;
    }
    if (stamp_[current.node] != current_stamp_) {
      continue;
    }
    if (current.g != best_g_[current.node]) {
      continue;
    }

    if (current.node == target_node_id) {
      std::vector<PhysNetlist::PipStep> reversed;
      reversed.reserve(512);
      std::uint32_t node = target_node_id;
      while (node != source_node_id) {
        const PrevEdge& edge = prev_edge_[node];
        if (prev_node_[node] == DeviceIndex::kInvalidId) {
          break;
        }
        PhysNetlist::PipStep step;
        step.tile_id = edge.tile_id;
        step.pip_id = edge.pip_id;
        step.wire0_local_id = edge.wire0_local_id;
        step.wire1_local_id = edge.wire1_local_id;
        step.forward = edge.forward;
        reversed.push_back(step);
        node = prev_node_[node];
      }
      if (node != source_node_id) {
        if (out_reason) {
          *out_reason = FailReason::INTERNAL;
        }
        return false;
      }
      out_steps.assign(reversed.rbegin(), reversed.rend());
      if (out_stats) {
        out_stats->expansions = expansions;
        out_stats->visited = visited;
      }
      return true;
    }

    if (expansions >= config_.max_explore_nodes) {
      if (out_reason) {
        *out_reason = FailReason::OVER_BUDGET;
      }
      if (out_stats) {
        out_stats->expansions = expansions;
        out_stats->visited = visited;
      }
      return false;
    }

    ++expansions;

    route_graph_.ForEachOutgoingEdge(current.node, [&](const RouteGraph::Edge& edge) {
      std::uint32_t next_node = edge.to_node_id;
      if (next_node == DeviceIndex::kInvalidId) {
        return;
      }
      if (!AllowNode(next_node, bbox)) {
        return;
      }
      std::uint32_t new_g = current.g + 1;
      if (stamp_[next_node] != current_stamp_ || new_g < best_g_[next_node]) {
        stamp_[next_node] = current_stamp_;
        best_g_[next_node] = new_g;
        prev_node_[next_node] = current.node;
        PrevEdge prev;
        prev.tile_id = edge.tile_id;
        prev.wire0_local_id = edge.wire0_local_id;
        prev.wire1_local_id = edge.wire1_local_id;
        prev.pip_id = edge.pip_id;
        prev.forward = edge.forward;
        prev_edge_[next_node] = prev;
        QueueEntry next;
        next.node = next_node;
        next.g = new_g;
        next.f = new_g + Heuristic(next_node, target_node_id, bbox);
        queue.push(next);
        ++visited;
      }
    });
  }

  if (out_reason) {
    *out_reason = FailReason::NO_PATH;
  }
  if (out_stats) {
    out_stats->expansions = expansions;
    out_stats->visited = visited;
  }
  return false;
}
