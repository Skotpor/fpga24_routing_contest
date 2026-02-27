#include "rwroute_node_graph.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <regex>

namespace {

bool StartsWith(const std::string& value, const std::string& prefix) {
  return value.rfind(prefix, 0) == 0;
}

bool EndsWith(const std::string& value, const std::string& suffix) {
  if (suffix.size() > value.size()) {
    return false;
  }
  return value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool ParseTileNameXY(const std::string& name, int* out_x, int* out_y) {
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
}

bool ParseIntAfterPrefix(const std::string& name,
                         const std::string& prefix,
                         int* out_value) {
  if (out_value == nullptr) {
    return false;
  }
  if (name.rfind(prefix, 0) != 0) {
    return false;
  }
  std::size_t start = prefix.size();
  std::size_t end = start;
  while (end < name.size() &&
         std::isdigit(static_cast<unsigned char>(name[end]))) {
    ++end;
  }
  if (end == start || end >= name.size() || name[end] != '_') {
    return false;
  }
  int value = 0;
  for (std::size_t i = start; i < end; ++i) {
    value = value * 10 + (name[i] - '0');
  }
  *out_value = value;
  return true;
}

std::int16_t ClampI16(int value) {
  if (value > std::numeric_limits<std::int16_t>::max()) {
    value = std::numeric_limits<std::int16_t>::max();
  } else if (value < std::numeric_limits<std::int16_t>::min()) {
    value = std::numeric_limits<std::int16_t>::min();
  }
  return static_cast<std::int16_t>(value);
}

}  // namespace

RwRouteNodeGraph::RwRouteNodeGraph(const DeviceReader& device_reader,
                                   const DeviceIndex& device_index,
                                   const RouteGraph& route_graph)
    : device_reader_(device_reader),
      device_index_(device_index),
      route_graph_(route_graph) {
  const auto& device = device_reader_.device();
  const auto& tiles = device.getTileList();
  const auto& tile_types = device.getTileTypeList();
  const auto& strings = device_reader_.strings();

  allowed_tile_type_.assign(tile_types.size(), 0);
  bool versal_detected = false;
  bool lag_lag_detected = false;
  bool laguna_tile_detected = false;
  for (std::uint32_t tile_type_id = 0; tile_type_id < tile_types.size(); ++tile_type_id) {
    std::uint32_t name_idx = tile_types[tile_type_id].getName();
    if (name_idx >= strings.size()) {
      continue;
    }
    const std::string& name = strings[name_idx];
    if (name == "INT" || name == "LAG_LAG" || name == "LAGUNA_TILE") {
      allowed_tile_type_[tile_type_id] = 1;
    }
    if (name == "CLE_BC_CORE" ||
        name == "INTF_LOCF_TL_TILE" || name == "INTF_LOCF_TR_TILE" ||
        name == "INTF_LOCF_BL_TILE" || name == "INTF_LOCF_BR_TILE" ||
        name == "INTF_ROCF_TL_TILE" || name == "INTF_ROCF_TR_TILE" ||
        name == "INTF_ROCF_BL_TILE" || name == "INTF_ROCF_BR_TILE") {
      allowed_tile_type_[tile_type_id] = 1;
      versal_detected = true;
    }
    if (int_tile_type_id_ == DeviceIndex::kInvalidId && name == "INT") {
      int_tile_type_id_ = tile_type_id;
    }
    if (lag_lag_tile_type_id_ == DeviceIndex::kInvalidId && name == "LAG_LAG") {
      lag_lag_tile_type_id_ = tile_type_id;
    }
    if (laguna_tile_type_id_ == DeviceIndex::kInvalidId && name == "LAGUNA_TILE") {
      laguna_tile_type_id_ = tile_type_id;
    }
    if (name == "LAG_LAG") {
      lag_lag_detected = true;
    } else if (name == "LAGUNA_TILE") {
      laguna_tile_detected = true;
    }
  }

  tile_name_x_.assign(tiles.size(), 0);
  tile_name_y_.assign(tiles.size(), 0);
  tile_name_ok_.assign(tiles.size(), 0);
  tile_max_col_ = 0;
  tile_max_row_ = 0;
  for (std::uint32_t tile_id = 0; tile_id < tiles.size(); ++tile_id) {
    std::uint32_t name_idx = tiles[tile_id].getName();
    if (name_idx >= strings.size()) {
      continue;
    }
    int x = 0;
    int y = 0;
    if (!ParseTileNameXY(strings[name_idx], &x, &y)) {
      continue;
    }
    tile_name_x_[tile_id] = x;
    tile_name_y_[tile_id] = y;
    tile_name_ok_[tile_id] = 1;
    if (x > tile_max_col_) {
      tile_max_col_ = x;
    }
    if (y > tile_max_row_) {
      tile_max_row_ = y;
    }
  }

  if (tile_max_col_ < 0) {
    tile_max_col_ = 0;
  }
  if (tile_max_row_ < 0) {
    tile_max_row_ = 0;
  }
  std::size_t xy_size =
      static_cast<std::size_t>(tile_max_col_ + 1) *
      static_cast<std::size_t>(tile_max_row_ + 1);
  tile_id_by_xy_.assign(xy_size, DeviceIndex::kInvalidId);
  for (std::uint32_t tile_id = 0; tile_id < tiles.size(); ++tile_id) {
    int col = static_cast<int>(tiles[tile_id].getCol());
    int row = static_cast<int>(tiles[tile_id].getRow());
    if (col < 0 || row < 0) {
      continue;
    }
    std::size_t idx = static_cast<std::size_t>(row) *
                          static_cast<std::size_t>(tile_max_col_ + 1) +
                      static_cast<std::size_t>(col);
    if (idx < tile_id_by_xy_.size()) {
      tile_id_by_xy_[idx] = tile_id;
    }
  }

  std::size_t node_count = static_cast<std::size_t>(device_reader_.node_count());
  node_cache_.assign(node_count, NodeCacheEntry());
  children_ready_.assign(node_count, 0);
  children_edges_.assign(node_count, {});

  is_versal_ = versal_detected;
  if (!is_versal_) {
    is_ultrascale_plus_ = lag_lag_detected;
    is_ultrascale_ = (!is_ultrascale_plus_ && laguna_tile_detected);
  }

  BuildEastWestAndLocal();
  BuildLagunaColumnHints();
}

void RwRouteNodeGraph::SetSlrHints(const std::vector<int>& int_y_to_slr) {
  int_y_to_slr_ = int_y_to_slr;
  has_slr_hints_ = !int_y_to_slr_.empty();
}

void RwRouteNodeGraph::EnsureNodeInfo(std::uint32_t node_id) {
  if (node_id >= node_cache_.size()) {
    return;
  }
  auto& entry = node_cache_[node_id];
  if (entry.info_ready) {
    return;
  }
  entry.info = ComputeNodeInfo(node_id);
  entry.info_ready = true;
}

void RwRouteNodeGraph::EnsureNodeCreated(std::uint32_t node_id) {
  if (node_id >= node_cache_.size()) {
    return;
  }
  auto& entry = node_cache_[node_id];
  if (entry.created) {
    return;
  }
  entry.created = true;
  EnsureNodeInfo(node_id);
}

RwRouteNodeInfo RwRouteNodeGraph::GetNodeInfo(std::uint32_t node_id) {
  EnsureNodeInfo(node_id);
  if (node_id >= node_cache_.size()) {
    return RwRouteNodeInfo();
  }
  return node_cache_[node_id].info;
}

RwRouteNodeType RwRouteNodeGraph::GetNodeType(std::uint32_t node_id) {
  EnsureNodeInfo(node_id);
  if (node_id >= node_cache_.size()) {
    return RwRouteNodeType::NON_LOCAL;
  }
  return node_cache_[node_id].info.type;
}

LocalType RwRouteNodeGraph::GetLocalType(std::uint32_t node_id) {
  EnsureNodeInfo(node_id);
  if (node_id >= node_cache_.size()) {
    return LocalType::NONE;
  }
  return node_cache_[node_id].info.local_type;
}

void RwRouteNodeGraph::ForceNodeType(std::uint32_t node_id, RwRouteNodeType type) {
  if (node_id >= node_cache_.size()) {
    return;
  }
  EnsureNodeCreated(node_id);
  node_cache_[node_id].info.type = type;
  if (RwIsAnyLocal(type)) {
    switch (type) {
      case RwRouteNodeType::LOCAL_EAST:
        node_cache_[node_id].info.local_type = LocalType::EAST;
        break;
      case RwRouteNodeType::LOCAL_WEST:
        node_cache_[node_id].info.local_type = LocalType::WEST;
        break;
      case RwRouteNodeType::LOCAL_BOTH:
        node_cache_[node_id].info.local_type = LocalType::BOTH;
        break;
      case RwRouteNodeType::LOCAL_RESERVED:
        node_cache_[node_id].info.local_type = LocalType::RESERVED;
        break;
      default:
        break;
    }
  } else {
    node_cache_[node_id].info.local_type = LocalType::NONE;
  }
}

void RwRouteNodeGraph::TouchNode(std::uint32_t node_id) {
  EnsureNodeCreated(node_id);
}

void RwRouteNodeGraph::EnsureChildren(std::uint32_t node_id) {
  if (node_id >= children_ready_.size()) {
    return;
  }
  if (children_ready_[node_id]) {
    return;
  }
  children_ready_[node_id] = 1;
  EnsureNodeCreated(node_id);
  std::vector<RouteGraph::Edge> edges;
  route_graph_.ForEachOutgoingEdgeUnsorted(
      node_id, [&](const RouteGraph::Edge& edge) {
        if (IsExcluded(node_id, edge)) {
          return true;
        }
        EnsureNodeCreated(edge.to_node_id);
        if (edge.to_node_id < node_cache_.size()) {
          if (node_cache_[edge.to_node_id].info.type ==
              RwRouteNodeType::INACCESSIBLE) {
            return true;
          }
        }
        edges.push_back(edge);
        return true;
      });
  children_edges_[node_id] = std::move(edges);
}

bool RwRouteNodeGraph::IsExcluded(std::uint32_t parent_node_id,
                                  const RouteGraph::Edge& edge) {
  std::uint32_t child_node_id = edge.to_node_id;
  if (child_node_id == DeviceIndex::kInvalidId) {
    return true;
  }
  if (blocked_nodes_ && child_node_id < blocked_nodes_->size()) {
    if ((*blocked_nodes_)[child_node_id]) {
      return true;
    }
  }

  std::uint32_t base_wire_id = GetBaseWireId(child_node_id);
  if (base_wire_id == DeviceIndex::kInvalidId) {
    return true;
  }
  std::uint32_t base_tile_id = device_index_.GetTileIdForWire(base_wire_id);
  if (base_tile_id == DeviceIndex::kInvalidId) {
    return true;
  }
  std::uint32_t base_tile_type_id = device_index_.GetTileTypeId(base_tile_id);
  if (IsExcludedTileType(base_tile_type_id) &&
      !AllowRoutethru(base_tile_type_id, edge)) {
    return true;
  }

  const std::string& intent_name =
      device_index_.GetWireTypeNameForWire(base_wire_id);
  RwRouteIntentKind intent = IntentFromName(intent_name);

  if (is_versal_) {
    if ((!lut_routethru_ && intent == RwRouteIntentKind::NODE_IMUX) ||
        intent == RwRouteIntentKind::NODE_CLE_CTRL ||
        intent == RwRouteIntentKind::NODE_INTF_CTRL) {
      if (child_node_id >= node_cache_.size() ||
          !node_cache_[child_node_id].created) {
        return true;
      }
    }
    return false;
  }

  if (intent == RwRouteIntentKind::NODE_PINFEED) {
    if (child_node_id < node_cache_.size() && node_cache_[child_node_id].created) {
      RwRouteNodeType child_type = node_cache_[child_node_id].info.type;
      if (RwIsAnyExclusiveSink(child_type) ||
          child_type == RwRouteNodeType::LAGUNA_PINFEED ||
          (lut_routethru_ && RwIsAnyLocal(child_type))) {
        return false;
      }
    }
    if (!lut_routethru_) {
      auto it = laguna_i_.find(base_tile_id);
      if (it == laguna_i_.end()) {
        return true;
      }
      std::uint32_t local_wire_id = device_index_.GetLocalWireIdForWire(base_wire_id);
      if (local_wire_id == DeviceIndex::kInvalidId) {
        return true;
      }
      if (local_wire_id >= it->second.size() || !it->second[local_wire_id]) {
        return true;
      }
    }
  }

  return false;
}

bool RwRouteNodeGraph::IsAccessible(std::uint32_t child_node_id,
                                    std::uint32_t sink_node_id,
                                    bool is_cross_slr) {
  if (child_node_id == DeviceIndex::kInvalidId ||
      sink_node_id == DeviceIndex::kInvalidId) {
    return true;
  }
  RwRouteNodeInfo child = GetNodeInfo(child_node_id);
  RwRouteNodeInfo sink = GetNodeInfo(sink_node_id);

  if (!RwIsAnyLocal(child.type) || lut_routethru_) {
    return true;
  }

  if (!RwIsAnyExclusiveSink(sink.type)) {
    return true;
  }

  int child_x = static_cast<int>(child.begin_x);
  int child_y = static_cast<int>(child.begin_y);
  int sink_x = static_cast<int>(sink.begin_x);
  int sink_y = static_cast<int>(sink.begin_y);

  if (is_cross_slr && has_slr_hints_) {
    int child_slr = GetSlrForY(static_cast<int>(child.end_y));
    int sink_slr = GetSlrForY(static_cast<int>(sink.end_y));
    if (child_slr >= 0 && sink_slr >= 0 && child_slr != sink_slr) {
      if (child_x >= 0 &&
          child_x < static_cast<int>(next_laguna_column_.size()) &&
          next_laguna_column_[child_x] == child_x) {
        return true;
      }
    }
  }

  bool at_sink_tile = (child_x == sink_x && child_y == sink_y);
  switch (sink.type) {
    case RwRouteNodeType::EXCLUSIVE_SINK_EAST:
      if (child.type == RwRouteNodeType::LOCAL_WEST ||
          child.type == RwRouteNodeType::LOCAL_RESERVED) {
        return false;
      }
      break;
    case RwRouteNodeType::EXCLUSIVE_SINK_WEST:
      if (child.type == RwRouteNodeType::LOCAL_EAST ||
          child.type == RwRouteNodeType::LOCAL_RESERVED) {
        return false;
      }
      break;
    case RwRouteNodeType::EXCLUSIVE_SINK_BOTH:
      if (is_versal_) {
        if (at_sink_tile) {
          if (child.type != RwRouteNodeType::LOCAL_RESERVED) {
            return false;
          }
        } else {
          if (child_y != sink_y || std::abs(child_x - sink_x) > 1) {
            return false;
          }
          if (!IsIntTileTypeId(child.base_tile_type_id)) {
            return false;
          }
          if (!(child.intent == RwRouteIntentKind::NODE_INODE ||
                child.intent == RwRouteIntentKind::NODE_PINBOUNCE)) {
            return false;
          }
          return true;
        }
      } else {
        if (!at_sink_tile) {
          return false;
        }
        if (child.type != RwRouteNodeType::LOCAL_BOTH) {
          return false;
        }
      }
      break;
    default:
      break;
  }

  if (at_sink_tile) {
    return true;
  }

  if (is_versal_) {
    switch (child.intent) {
      case RwRouteIntentKind::NODE_INODE:
        return false;
      case RwRouteIntentKind::NODE_CLE_BNODE:
      case RwRouteIntentKind::NODE_INTF_BNODE:
      case RwRouteIntentKind::NODE_CLE_CNODE:
      case RwRouteIntentKind::NODE_INTF_CNODE:
        return (child_y == sink_y && child.end_x == sink.begin_x);
      case RwRouteIntentKind::NODE_PINBOUNCE:
        return false;
      case RwRouteIntentKind::NODE_IMUX:
        return false;
      case RwRouteIntentKind::NODE_PINFEED:
        return false;
      case RwRouteIntentKind::NODE_CLE_CTRL:
      case RwRouteIntentKind::NODE_INTF_CTRL:
        return false;
      default:
        return false;
    }
  }

  return (child_x == sink_x && std::abs(child_y - sink_y) <= 1);
}

RwRouteIntentKind
RwRouteNodeGraph::IntentFromName(const std::string& name) const {
  if (name == "NODE_LOCAL") return RwRouteIntentKind::NODE_LOCAL;
  if (name == "NODE_PINFEED") return RwRouteIntentKind::NODE_PINFEED;
  if (name == "NODE_PINBOUNCE") return RwRouteIntentKind::NODE_PINBOUNCE;
  if (name == "NODE_INODE") return RwRouteIntentKind::NODE_INODE;
  if (name == "NODE_IMUX") return RwRouteIntentKind::NODE_IMUX;
  if (name == "NODE_CLE_CNODE") return RwRouteIntentKind::NODE_CLE_CNODE;
  if (name == "NODE_CLE_BNODE") return RwRouteIntentKind::NODE_CLE_BNODE;
  if (name == "NODE_INTF_BNODE") return RwRouteIntentKind::NODE_INTF_BNODE;
  if (name == "NODE_INTF_CNODE") return RwRouteIntentKind::NODE_INTF_CNODE;
  if (name == "NODE_CLE_CTRL") return RwRouteIntentKind::NODE_CLE_CTRL;
  if (name == "NODE_INTF_CTRL") return RwRouteIntentKind::NODE_INTF_CTRL;
  if (name == "NODE_LAGUNA_OUTPUT") return RwRouteIntentKind::NODE_LAGUNA_OUTPUT;
  if (name == "NODE_LAGUNA_DATA") return RwRouteIntentKind::NODE_LAGUNA_DATA;
  if (name == "INTENT_DEFAULT") return RwRouteIntentKind::INTENT_DEFAULT;
  if (name == "NODE_OUTPUT") return RwRouteIntentKind::NODE_OUTPUT;
  if (name == "NODE_CLE_OUTPUT") return RwRouteIntentKind::NODE_CLE_OUTPUT;
  if (name == "NODE_VLONG") return RwRouteIntentKind::NODE_VLONG;
  if (name == "NODE_HLONG") return RwRouteIntentKind::NODE_HLONG;
  if (name == "NODE_HQUAD") return RwRouteIntentKind::NODE_HQUAD;
  if (name == "NODE_VQUAD") return RwRouteIntentKind::NODE_VQUAD;
  if (name == "NODE_SINGLE") return RwRouteIntentKind::NODE_SINGLE;
  if (name == "NODE_DOUBLE") return RwRouteIntentKind::NODE_DOUBLE;
  if (name == "NODE_HSINGLE") return RwRouteIntentKind::NODE_HSINGLE;
  if (name == "NODE_VSINGLE") return RwRouteIntentKind::NODE_VSINGLE;
  if (name == "NODE_HDOUBLE") return RwRouteIntentKind::NODE_HDOUBLE;
  if (name == "NODE_VDOUBLE") return RwRouteIntentKind::NODE_VDOUBLE;
  if (name == "NODE_HLONG6") return RwRouteIntentKind::NODE_HLONG6;
  if (name == "NODE_HLONG10") return RwRouteIntentKind::NODE_HLONG10;
  if (name == "NODE_VLONG7") return RwRouteIntentKind::NODE_VLONG7;
  if (name == "NODE_VLONG12") return RwRouteIntentKind::NODE_VLONG12;
  if (name == "NODE_SDQNODE") return RwRouteIntentKind::NODE_SDQNODE;
  if (name == "NODE_INTF2") return RwRouteIntentKind::NODE_INTF2;
  if (name == "NODE_INTF4") return RwRouteIntentKind::NODE_INTF4;
  if (name == "NODE_INT_INTERFACE") return RwRouteIntentKind::NODE_INT_INTERFACE;
  if (name == "NODE_OPTDELAY") return RwRouteIntentKind::NODE_OPTDELAY;
  if (name == "NODE_OPTDELAY_MUX") return RwRouteIntentKind::NODE_OPTDELAY_MUX;
  if (name == "NODE_DEDICATED") return RwRouteIntentKind::NODE_DEDICATED;
  if (name == "NODE_GLOBAL_VDISTR") return RwRouteIntentKind::NODE_GLOBAL_VDISTR;
  if (name == "NODE_GLOBAL_HROUTE") return RwRouteIntentKind::NODE_GLOBAL_HROUTE;
  if (name == "NODE_GLOBAL_HDISTR") return RwRouteIntentKind::NODE_GLOBAL_HDISTR;
  if (name == "NODE_GLOBAL_VROUTE") return RwRouteIntentKind::NODE_GLOBAL_VROUTE;
  if (name == "NODE_GLOBAL_LEAF") return RwRouteIntentKind::NODE_GLOBAL_LEAF;
  if (name == "NODE_GLOBAL_BUFG") return RwRouteIntentKind::NODE_GLOBAL_BUFG;
  return RwRouteIntentKind::UNKNOWN;
}

bool RwRouteNodeGraph::IsExcludedTileType(std::uint32_t tile_type_id) const {
  if (tile_type_id == DeviceIndex::kInvalidId) {
    return true;
  }
  if (tile_type_id >= allowed_tile_type_.size()) {
    return true;
  }
  return !allowed_tile_type_[tile_type_id];
}

bool RwRouteNodeGraph::IsClbTileType(std::uint32_t tile_type_id) const {
  if (tile_type_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const auto& tile_types = device_reader_.device().getTileTypeList();
  const auto& strings = device_reader_.strings();
  if (tile_type_id >= tile_types.size()) {
    return false;
  }
  std::uint32_t name_idx = tile_types[tile_type_id].getName();
  if (name_idx >= strings.size()) {
    return false;
  }
  const std::string& name = strings[name_idx];
  return StartsWith(name, "CLB") || StartsWith(name, "CLE");
}

bool RwRouteNodeGraph::AllowRoutethru(std::uint32_t base_tile_type_id,
                                      const RouteGraph::Edge& edge) const {
  if (!lut_routethru_ || is_versal_) {
    return false;
  }
  if (!IsClbTileType(base_tile_type_id)) {
    return false;
  }
  const auto& tile_types = device_reader_.device().getTileTypeList();
  if (edge.tile_type_id == DeviceIndex::kInvalidId ||
      edge.tile_type_id >= tile_types.size()) {
    return false;
  }
  auto pips = tile_types[edge.tile_type_id].getPips();
  if (edge.pip_id == DeviceIndex::kInvalidId || edge.pip_id >= pips.size()) {
    return false;
  }
  if (!pips[edge.pip_id].isPseudoCells()) {
    return false;
  }
  if (base_tile_type_id < mux_wires_block_.size()) {
    const auto& block = mux_wires_block_[base_tile_type_id];
    if (!block.empty() &&
        edge.wire1_local_id != DeviceIndex::kInvalidId &&
        edge.wire1_local_id < block.size() &&
        block[edge.wire1_local_id]) {
      return false;
    }
  }
  return true;
}

bool RwRouteNodeGraph::IsIntTileTypeId(std::uint32_t tile_type_id) const {
  if (tile_type_id == DeviceIndex::kInvalidId) {
    return false;
  }
  const auto& tile_types = device_reader_.device().getTileTypeList();
  const auto& strings = device_reader_.strings();
  if (tile_type_id >= tile_types.size()) {
    return false;
  }
  std::uint32_t name_idx = tile_types[tile_type_id].getName();
  if (name_idx >= strings.size()) {
    return false;
  }
  const std::string& name = strings[name_idx];
  return name == "INT";
}

bool RwRouteNodeGraph::IsTiedToVcc(const std::string& wire_name) const {
  if (wire_name == "VCC_WIRE") {
    return true;
  }
  return wire_name.find("VCC") != std::string::npos &&
         wire_name.find("GND") == std::string::npos;
}

bool RwRouteNodeGraph::GetTileXY(std::uint32_t tile_id,
                                 int* out_x,
                                 int* out_y) const {
  if (out_x == nullptr || out_y == nullptr) {
    return false;
  }
  const auto& tiles = device_reader_.device().getTileList();
  if (tile_id >= tiles.size()) {
    return false;
  }
  if (tile_id < tile_name_ok_.size() && tile_name_ok_[tile_id]) {
    *out_x = tile_name_x_[tile_id];
    *out_y = tile_name_y_[tile_id];
    return true;
  }
  *out_x = static_cast<int>(tiles[tile_id].getCol());
  *out_y = static_cast<int>(tiles[tile_id].getRow());
  return true;
}

bool RwRouteNodeGraph::GetWireName(std::uint32_t tile_id,
                                   std::uint32_t local_wire_id,
                                   std::string* out_name) const {
  if (out_name == nullptr) {
    return false;
  }
  const auto& tiles = device_reader_.device().getTileList();
  const auto& tile_types = device_reader_.device().getTileTypeList();
  const auto& strings = device_reader_.strings();
  if (tile_id >= tiles.size()) {
    return false;
  }
  std::uint32_t tile_type_id = tiles[tile_id].getType();
  if (tile_type_id >= tile_types.size()) {
    return false;
  }
  auto wires = tile_types[tile_type_id].getWires();
  if (local_wire_id >= wires.size()) {
    return false;
  }
  std::uint32_t name_idx = wires[local_wire_id];
  if (name_idx >= strings.size()) {
    return false;
  }
  *out_name = strings[name_idx];
  return true;
}

std::uint32_t RwRouteNodeGraph::GetBaseWireId(std::uint32_t node_id) const {
  const auto& wires = device_index_.GetNodeWires(node_id);
  if (wires.empty()) {
    return DeviceIndex::kInvalidId;
  }
  return wires.front();
}

bool RwRouteNodeGraph::IsUsLocalExclude(const std::string& wire_name) const {
  return StartsWith(wire_name, "INT_NODE_SINGLE_DOUBLE_") ||
         StartsWith(wire_name, "SDND") ||
         StartsWith(wire_name, "INT_NODE_QUAD_LONG") ||
         StartsWith(wire_name, "QLND");
}

bool RwRouteNodeGraph::IsUsPlusLocalExclude(const std::string& wire_name) const {
  return StartsWith(wire_name, "INT_NODE_SDQ_") ||
         StartsWith(wire_name, "SDQNODE_");
}

void RwRouteNodeGraph::EnsureEastWestBits(std::uint32_t tile_type_id,
                                          std::size_t wire_count) {
  if (tile_type_id >= east_west_wires_.size()) {
    return;
  }
  auto& bits = east_west_wires_[tile_type_id];
  if (bits.east.size() < wire_count) {
    bits.east.resize(wire_count, 0);
  }
  if (bits.west.size() < wire_count) {
    bits.west.resize(wire_count, 0);
  }
}

void RwRouteNodeGraph::EnsureLocalBits(std::uint32_t tile_type_id,
                                       std::size_t wire_count) {
  if (tile_type_id >= local_wires_.size()) {
    return;
  }
  auto& bits = local_wires_[tile_type_id];
  if (bits.size() < wire_count) {
    bits.resize(wire_count, 0);
  }
}

LocalType RwRouteNodeGraph::LookupLocalType(std::uint32_t tile_type_id,
                                            std::uint32_t local_wire_id) const {
  if (tile_type_id >= east_west_wires_.size()) {
    return LocalType::BOTH;
  }
  const auto& bits = east_west_wires_[tile_type_id];
  if (local_wire_id < bits.east.size() && bits.east[local_wire_id]) {
    return LocalType::EAST;
  }
  if (local_wire_id < bits.west.size() && bits.west[local_wire_id]) {
    return LocalType::WEST;
  }
  return LocalType::BOTH;
}

void RwRouteNodeGraph::BuildEastWestAndLocal() {
  const auto& device = device_reader_.device();
  const auto& tiles = device.getTileList();
  const auto& tile_types = device.getTileTypeList();
  const auto& strings = device_reader_.strings();

  east_west_wires_.assign(tile_types.size(), EastWestBits());
  local_wires_.assign(tile_types.size(), {});
  mux_wires_block_.assign(tile_types.size(), {});

  auto find_tile_of_type = [&](const std::string& type_name) -> std::uint32_t {
    for (std::uint32_t tile_id = 0; tile_id < tiles.size(); ++tile_id) {
      std::uint32_t type_id = tiles[tile_id].getType();
      if (type_id >= tile_types.size()) {
        continue;
      }
      std::uint32_t name_idx = tile_types[type_id].getName();
      if (name_idx >= strings.size()) {
        continue;
      }
      if (strings[name_idx] == type_name) {
        return tile_id;
      }
    }
    return DeviceIndex::kInvalidId;
  };

  auto tile_id_by_xy = [&](int col, int row) -> std::uint32_t {
    if (col < 0 || row < 0) {
      return DeviceIndex::kInvalidId;
    }
    std::size_t idx = static_cast<std::size_t>(row) *
                          static_cast<std::size_t>(tile_max_col_ + 1) +
                      static_cast<std::size_t>(col);
    if (idx >= tile_id_by_xy_.size()) {
      return DeviceIndex::kInvalidId;
    }
    return tile_id_by_xy_[idx];
  };

  std::uint32_t int_tile_id = DeviceIndex::kInvalidId;
  if (is_versal_) {
    std::uint32_t bc_tile_id = find_tile_of_type("CLE_BC_CORE");
    if (bc_tile_id != DeviceIndex::kInvalidId && bc_tile_id < tiles.size()) {
      int col = static_cast<int>(tiles[bc_tile_id].getCol());
      int row = static_cast<int>(tiles[bc_tile_id].getRow());
      std::uint32_t cand = tile_id_by_xy(col + 2, row);
      if (cand != DeviceIndex::kInvalidId) {
        std::uint32_t cand_type = tiles[cand].getType();
        if (cand_type < tile_types.size()) {
          std::uint32_t name_idx = tile_types[cand_type].getName();
          if (name_idx < strings.size() && strings[name_idx] == "INT") {
            int_tile_id = cand;
          }
        }
      }
    }
  }
  if (int_tile_id == DeviceIndex::kInvalidId) {
    int_tile_id = find_tile_of_type("INT");
  }
  if (int_tile_id != DeviceIndex::kInvalidId && int_tile_id < tiles.size()) {
    int col = static_cast<int>(tiles[int_tile_id].getCol());
    int row = static_cast<int>(tiles[int_tile_id].getRow());
    if (!is_versal_) {
      std::uint32_t below = tile_id_by_xy(col, row - 1);
      if (below != DeviceIndex::kInvalidId) {
        int_tile_id = below;
      }
    }
  }

  if (int_tile_id != DeviceIndex::kInvalidId) {
    std::uint32_t int_type_id = tiles[int_tile_id].getType();
    if (int_type_id < tile_types.size()) {
      auto wires = tile_types[int_type_id].getWires();
      EnsureEastWestBits(int_type_id, wires.size());
      EnsureLocalBits(int_type_id, wires.size());
      for (std::uint32_t local_wire_id = 0; local_wire_id < wires.size();
           ++local_wire_id) {
        std::uint32_t wire_name_idx = wires[local_wire_id];
        if (wire_name_idx >= strings.size()) {
          continue;
        }
        const std::string& wire_name = strings[wire_name_idx];
        std::uint32_t wire_id =
            device_index_.GetWireIdForTileWire(int_tile_id, local_wire_id);
        if (wire_id == DeviceIndex::kInvalidId) {
          continue;
        }
        const std::string& intent =
            device_index_.GetWireTypeNameForWire(wire_id);
        bool care = false;
        if (is_versal_) {
          care = (intent == "NODE_IMUX" || intent == "NODE_PINBOUNCE" ||
                  intent == "NODE_INODE" || intent == "NODE_CLE_BNODE" ||
                  intent == "NODE_CLE_CNODE");
        } else {
          care = (intent == "NODE_PINFEED" || intent == "NODE_PINBOUNCE" ||
                  intent == "NODE_LOCAL");
        }
        if (!care) {
          continue;
        }
        if (!is_versal_) {
          if (intent == "NODE_LOCAL") {
            if (is_ultrascale_plus_ && IsUsPlusLocalExclude(wire_name)) {
              continue;
            }
            if (is_ultrascale_ && IsUsLocalExclude(wire_name)) {
              continue;
            }
          }
          if (int_type_id < local_wires_.size() &&
              local_wire_id < local_wires_[int_type_id].size()) {
            local_wires_[int_type_id][local_wire_id] = 1;
          }
        }

        LocalType ew = LocalType::NONE;
        if (is_versal_) {
          if (StartsWith(wire_name, "BOUNCE_")) {
            char c = wire_name.size() > 7 ? wire_name[7] : '\0';
            if (c == 'E') ew = LocalType::EAST;
            if (c == 'W') ew = LocalType::WEST;
          } else if (StartsWith(wire_name, "IMUX_B_")) {
            char c = wire_name.size() > 7 ? wire_name[7] : '\0';
            if (c == 'E') ew = LocalType::EAST;
            if (c == 'W') ew = LocalType::WEST;
          } else if (StartsWith(wire_name, "BNODE_OUTS_") ||
                     StartsWith(wire_name, "CNODE_OUTS_")) {
            char c = wire_name.size() > 11 ? wire_name[11] : '\0';
            if (c == 'E') ew = LocalType::EAST;
            if (c == 'W') ew = LocalType::WEST;
          } else {
            int inode = 0;
            if (ParseIntAfterPrefix(wire_name, "INT_NODE_IMUX_ATOM_", &inode)) {
              if (inode < 32 || (inode >= 64 && inode < 96)) {
                ew = LocalType::EAST;
              } else {
                ew = LocalType::WEST;
              }
            }
          }
        } else {
          const struct { const char* prefix; std::size_t len; } prefixes[] = {
              {"INODE_1_", 8},
              {"INODE_2_", 8},
              {"INODE_", 6},
              {"BOUNCE_", 7},
              {"BYPASS_", 7},
              {"IMUX_", 5},
          };
          for (const auto& prefix : prefixes) {
            if (wire_name.size() > prefix.len &&
                wire_name.rfind(prefix.prefix, 0) == 0) {
              char c = wire_name[prefix.len];
              if (c == 'E') ew = LocalType::EAST;
              if (c == 'W') ew = LocalType::WEST;
              break;
            }
          }
          if (ew == LocalType::NONE) {
            int inode = 0;
            if (ParseIntAfterPrefix(wire_name, "INT_NODE_IMUX_", &inode)) {
              if (inode < 32 ||
                  ((is_ultrascale_ || is_versal_) && inode >= 64 && inode < 96)) {
                ew = LocalType::EAST;
              } else {
                ew = LocalType::WEST;
              }
            }
          }
        }
        if (intent == "NODE_CLE_BNODE" || intent == "NODE_CLE_CNODE") {
          if (ew == LocalType::EAST) {
            ew = LocalType::WEST;
          } else if (ew == LocalType::WEST) {
            ew = LocalType::EAST;
          }
        }
        if (ew == LocalType::EAST) {
          east_west_wires_[int_type_id].east[local_wire_id] = 1;
        } else if (ew == LocalType::WEST) {
          east_west_wires_[int_type_id].west[local_wire_id] = 1;
        }
      }
    }
  }

  if (is_versal_) {
    const std::string east_types[] = {
        "INTF_LOCF_TR_TILE", "INTF_LOCF_BR_TILE",
        "INTF_ROCF_TR_TILE", "INTF_ROCF_BR_TILE"};
    const std::string west_types[] = {
        "INTF_LOCF_TL_TILE", "INTF_LOCF_BL_TILE",
        "INTF_ROCF_TL_TILE", "INTF_ROCF_BL_TILE"};
    auto mark_intf = [&](const std::string& type_name, bool east) {
      std::uint32_t tile_id = find_tile_of_type(type_name);
      if (tile_id == DeviceIndex::kInvalidId) {
        return;
      }
      std::uint32_t type_id = tiles[tile_id].getType();
      if (type_id >= tile_types.size()) {
        return;
      }
      auto wires = tile_types[type_id].getWires();
      EnsureEastWestBits(type_id, wires.size());
      for (std::uint32_t local_wire_id = 0; local_wire_id < wires.size();
           ++local_wire_id) {
        std::uint32_t wire_id =
            device_index_.GetWireIdForTileWire(tile_id, local_wire_id);
        if (wire_id == DeviceIndex::kInvalidId) {
          continue;
        }
        const std::string& intent =
            device_index_.GetWireTypeNameForWire(wire_id);
        if (intent != "NODE_INTF_BNODE" && intent != "NODE_INTF_CNODE") {
          continue;
        }
        if (east) {
          east_west_wires_[type_id].east[local_wire_id] = 1;
        } else {
          east_west_wires_[type_id].west[local_wire_id] = 1;
        }
      }
    };
    for (const auto& name : east_types) {
      mark_intf(name, true);
    }
    for (const auto& name : west_types) {
      mark_intf(name, false);
    }
  }

  for (std::uint32_t tile_type_id = 0; tile_type_id < tile_types.size();
       ++tile_type_id) {
    std::uint32_t name_idx = tile_types[tile_type_id].getName();
    if (name_idx >= strings.size()) {
      continue;
    }
    const std::string& name = strings[name_idx];
    bool is_clb = StartsWith(name, "CLB") || StartsWith(name, "CLE");
    if (!is_clb) {
      continue;
    }
    auto wires = tile_types[tile_type_id].getWires();
    std::vector<std::uint8_t> mux_bits;
    mux_bits.assign(wires.size(), 0);
    for (std::uint32_t local_wire_id = 0; local_wire_id < wires.size();
         ++local_wire_id) {
      std::uint32_t wire_name_idx = wires[local_wire_id];
      if (wire_name_idx >= strings.size()) {
        continue;
      }
      const std::string& wire_name = strings[wire_name_idx];
      if (EndsWith(wire_name, "MUX")) {
        mux_bits[local_wire_id] = 1;
      }
    }
    if (!mux_bits.empty()) {
      mux_wires_block_[tile_type_id] = std::move(mux_bits);
    }
  }
}

void RwRouteNodeGraph::BuildLagunaColumnHints() {
  const auto& device = device_reader_.device();
  const auto& tiles = device.getTileList();
  const auto& tile_types = device.getTileTypeList();
  const auto& strings = device_reader_.strings();

  next_laguna_column_.clear();
  prev_laguna_column_.clear();
  laguna_i_.clear();

  bool has_laguna = is_ultrascale_ || is_ultrascale_plus_;
  if (!has_laguna) {
    return;
  }

  int max_col = tile_max_col_ + 1;
  if (max_col <= 0) {
    return;
  }
  next_laguna_column_.assign(static_cast<std::size_t>(max_col),
                             std::numeric_limits<int>::max());
  prev_laguna_column_.assign(static_cast<std::size_t>(max_col),
                             std::numeric_limits<int>::min());

  auto tile_id_by_xy = [&](int col, int row) -> std::uint32_t {
    if (col < 0 || row < 0) {
      return DeviceIndex::kInvalidId;
    }
    std::size_t idx = static_cast<std::size_t>(row) *
                          static_cast<std::size_t>(tile_max_col_ + 1) +
                      static_cast<std::size_t>(col);
    if (idx >= tile_id_by_xy_.size()) {
      return DeviceIndex::kInvalidId;
    }
    return tile_id_by_xy_[idx];
  };

  auto is_laguna_tile = [&](std::uint32_t tile_id) -> bool {
    if (tile_id == DeviceIndex::kInvalidId || tile_id >= tiles.size()) {
      return false;
    }
    std::uint32_t type_id = tiles[tile_id].getType();
    if (type_id >= tile_types.size()) {
      return false;
    }
    std::uint32_t name_idx = tile_types[type_id].getName();
    if (name_idx >= strings.size()) {
      return false;
    }
    const std::string& name = strings[name_idx];
    return name == "LAG_LAG" || name == "LAGUNA_TILE";
  };

  for (std::uint32_t tile_id = 0; tile_id < tiles.size(); ++tile_id) {
    if (!is_laguna_tile(tile_id)) {
      continue;
    }
    int x = static_cast<int>(tiles[tile_id].getCol());
    if (x < 0 || x >= max_col) {
      continue;
    }
    if (next_laguna_column_[x] == std::numeric_limits<int>::max()) {
      int int_x = x + 1;
      if (int_x >= max_col) {
        int_x = x;
      }
      for (int i = int_x; i >= 0; --i) {
        if (next_laguna_column_[i] != std::numeric_limits<int>::max()) {
          break;
        }
        next_laguna_column_[i] = int_x;
      }
      for (int i = int_x; i < max_col; ++i) {
        prev_laguna_column_[i] = int_x;
      }
    }
  }

  for (std::uint32_t tile_id = 0; tile_id < tiles.size(); ++tile_id) {
    if (!is_laguna_tile(tile_id)) {
      continue;
    }
    int x = static_cast<int>(tiles[tile_id].getCol());
    int y = static_cast<int>(tiles[tile_id].getRow());
    std::uint32_t int_tile_id = tile_id_by_xy(x + 1, y);
    if (int_tile_id == DeviceIndex::kInvalidId) {
      int_tile_id = tile_id_by_xy(x, y);
    }
    if (int_tile_id == DeviceIndex::kInvalidId ||
        int_tile_id >= tiles.size()) {
      continue;
    }
    std::uint32_t int_type_id = tiles[int_tile_id].getType();
    if (int_type_id >= tile_types.size()) {
      continue;
    }
    auto wires = tile_types[int_type_id].getWires();
    auto& bitset = laguna_i_[int_tile_id];
    if (bitset.size() < wires.size()) {
      bitset.assign(wires.size(), 0);
    }
    for (std::uint32_t local_wire_id = 0; local_wire_id < wires.size();
         ++local_wire_id) {
      std::uint32_t wire_id =
          device_index_.GetWireIdForTileWire(int_tile_id, local_wire_id);
      if (wire_id == DeviceIndex::kInvalidId) {
        continue;
      }
      const std::string& intent =
          device_index_.GetWireTypeNameForWire(wire_id);
      if (intent != "NODE_PINFEED") {
        continue;
      }
      std::uint32_t node_id = device_index_.GetNodeIdForWire(wire_id);
      if (node_id == DeviceIndex::kInvalidId) {
        continue;
      }
      bool hits_laguna = false;
      route_graph_.ForEachOutgoingEdgeUnsorted(
          node_id, [&](const RouteGraph::Edge& edge) {
            if (edge.to_node_id == DeviceIndex::kInvalidId) {
              return true;
            }
            std::uint32_t child_wire = GetBaseWireId(edge.to_node_id);
            if (child_wire == DeviceIndex::kInvalidId) {
              return true;
            }
            std::uint32_t child_tile = device_index_.GetTileIdForWire(child_wire);
            if (is_laguna_tile(child_tile)) {
              hits_laguna = true;
              return false;
            }
            return true;
          });
      if (hits_laguna) {
        if (local_wire_id < bitset.size()) {
          bitset[local_wire_id] = 1;
        }
      }
    }
  }
}

int RwRouteNodeGraph::GetSlrForY(int y) const {
  if (!has_slr_hints_) {
    return -1;
  }
  if (y < 0 || static_cast<std::size_t>(y) >= int_y_to_slr_.size()) {
    return -1;
  }
  return int_y_to_slr_[static_cast<std::size_t>(y)];
}

float RwRouteNodeGraph::ComputeBaseCost(std::uint32_t node_id,
                                        RwRouteIntentKind intent,
                                        RwRouteNodeInfo* info) {
  float base_cost = 0.4f;
  if (info == nullptr) {
    return base_cost;
  }
  int len = static_cast<int>(info->length);
  int base_x = static_cast<int>(info->begin_x);
  int end_x = static_cast<int>(info->end_x);
  std::size_t wire_count = device_index_.GetNodeWires(node_id).size();

  switch (info->type) {
    case RwRouteNodeType::EXCLUSIVE_SOURCE:
    case RwRouteNodeType::EXCLUSIVE_SINK_BOTH:
    case RwRouteNodeType::EXCLUSIVE_SINK_EAST:
    case RwRouteNodeType::EXCLUSIVE_SINK_WEST:
    case RwRouteNodeType::LOCAL_BOTH:
    case RwRouteNodeType::LOCAL_EAST:
    case RwRouteNodeType::LOCAL_WEST:
    case RwRouteNodeType::LOCAL_RESERVED:
      base_cost = 0.4f;
      break;
    case RwRouteNodeType::LAGUNA_PINFEED:
      return 0.0f;
    case RwRouteNodeType::SUPER_LONG_LINE:
      return 0.3f * 60.0f;
    case RwRouteNodeType::INACCESSIBLE:
      base_cost = 0.4f;
      break;
    case RwRouteNodeType::NON_LOCAL:
    default:
      switch (intent) {
        case RwRouteIntentKind::NODE_OUTPUT:
        case RwRouteIntentKind::NODE_CLE_OUTPUT:
        case RwRouteIntentKind::NODE_LAGUNA_OUTPUT:
        case RwRouteIntentKind::NODE_LAGUNA_DATA:
        case RwRouteIntentKind::NODE_PINFEED:
        case RwRouteIntentKind::INTENT_DEFAULT:
          base_cost = 0.4f;
          break;
        case RwRouteIntentKind::NODE_LOCAL:
        case RwRouteIntentKind::NODE_PINBOUNCE:
          base_cost = 0.4f;
          break;
        case RwRouteIntentKind::NODE_VLONG:
          base_cost = 0.7f;
          break;
        case RwRouteIntentKind::NODE_HLONG:
          if (len == 0) {
            info->type = RwRouteNodeType::INACCESSIBLE;
          } else {
            base_cost = 0.15f * static_cast<float>(len);
          }
          break;
        case RwRouteIntentKind::NODE_HQUAD:
          if (len == 0) {
            info->type = RwRouteNodeType::INACCESSIBLE;
          } else {
            base_cost = 0.35f * static_cast<float>(len);
          }
          break;
        case RwRouteIntentKind::NODE_VQUAD:
          if (len > 0) {
            base_cost = 0.15f * static_cast<float>(len);
          }
          break;
        case RwRouteIntentKind::NODE_HLONG6:
        case RwRouteIntentKind::NODE_HLONG10:
        case RwRouteIntentKind::NODE_VLONG7:
        case RwRouteIntentKind::NODE_VLONG12:
          base_cost = 0.15f * static_cast<float>(len == 0 ? 1 : len);
          break;
        case RwRouteIntentKind::NODE_HSINGLE:
        case RwRouteIntentKind::NODE_VSINGLE:
          if (len == 0 && wire_count == 1) {
            break;
          }
          // fallthrough
        case RwRouteIntentKind::NODE_SINGLE:
          if (len > 1) {
            base_cost *= static_cast<float>(len);
          }
          break;
        case RwRouteIntentKind::NODE_HDOUBLE:
        case RwRouteIntentKind::NODE_VDOUBLE:
          if (len == 0 && wire_count == 1) {
            info->type = RwRouteNodeType::INACCESSIBLE;
            break;
          }
          // fallthrough
        case RwRouteIntentKind::NODE_DOUBLE:
          if (len > 0 && base_x != end_x && len == 2) {
            base_cost *= static_cast<float>(len);
          }
          break;
        case RwRouteIntentKind::NODE_SDQNODE:
        case RwRouteIntentKind::NODE_CLE_BNODE:
        case RwRouteIntentKind::NODE_CLE_CNODE:
        case RwRouteIntentKind::NODE_INTF_BNODE:
        case RwRouteIntentKind::NODE_INTF_CNODE:
        case RwRouteIntentKind::NODE_CLE_CTRL:
        case RwRouteIntentKind::NODE_INTF_CTRL:
        case RwRouteIntentKind::NODE_IMUX:
        case RwRouteIntentKind::NODE_INODE:
        case RwRouteIntentKind::NODE_INTF2:
        case RwRouteIntentKind::NODE_INTF4:
        case RwRouteIntentKind::NODE_INT_INTERFACE:
        case RwRouteIntentKind::NODE_OPTDELAY:
        case RwRouteIntentKind::NODE_OPTDELAY_MUX:
        case RwRouteIntentKind::NODE_DEDICATED:
        case RwRouteIntentKind::NODE_GLOBAL_VDISTR:
        case RwRouteIntentKind::NODE_GLOBAL_HROUTE:
        case RwRouteIntentKind::NODE_GLOBAL_HDISTR:
        case RwRouteIntentKind::NODE_GLOBAL_VROUTE:
        case RwRouteIntentKind::NODE_GLOBAL_LEAF:
        case RwRouteIntentKind::NODE_GLOBAL_BUFG:
        default:
          base_cost = 0.4f;
          break;
      }
      break;
  }
  return base_cost;
}

RwRouteNodeInfo RwRouteNodeGraph::ComputeNodeInfo(std::uint32_t node_id) {
  RwRouteNodeInfo info;
  std::uint32_t base_wire_id = GetBaseWireId(node_id);
  if (base_wire_id == DeviceIndex::kInvalidId) {
    info.type = RwRouteNodeType::INACCESSIBLE;
    return info;
  }
  std::uint32_t base_tile_id = device_index_.GetTileIdForWire(base_wire_id);
  std::uint32_t base_tile_type_id = device_index_.GetTileTypeIdForWire(base_wire_id);
  info.base_tile_id = base_tile_id;
  info.base_tile_type_id = base_tile_type_id;
  int base_x = 0;
  int base_y = 0;
  GetTileXY(base_tile_id, &base_x, &base_y);

  std::uint32_t end_tile_id = base_tile_id;
  int candidate_count = 0;
  const auto& node_wires = device_index_.GetNodeWires(node_id);
  for (std::uint32_t wire_id : node_wires) {
    std::uint32_t tile_id = device_index_.GetTileIdForWire(wire_id);
    if (tile_id == DeviceIndex::kInvalidId) {
      continue;
    }
    std::uint32_t tile_type_id = device_index_.GetTileTypeId(tile_id);
    if (tile_type_id == DeviceIndex::kInvalidId) {
      continue;
    }
    if ((int_tile_type_id_ != DeviceIndex::kInvalidId && tile_type_id == int_tile_type_id_) ||
        (base_tile_type_id != DeviceIndex::kInvalidId && tile_type_id == base_tile_type_id)) {
      candidate_count += 1;
      if (candidate_count == 2) {
        end_tile_id = tile_id;
        break;
      }
    }
  }
  int end_x = base_x;
  int end_y = base_y;
  GetTileXY(end_tile_id, &end_x, &end_y);

  std::string base_wire_name;
  std::uint32_t local_wire_id =
      device_index_.GetLocalWireIdForWire(base_wire_id);
  GetWireName(base_tile_id, local_wire_id, &base_wire_name);

  const std::string& intent_name =
      device_index_.GetWireTypeNameForWire(base_wire_id);
  RwRouteIntentKind intent = IntentFromName(intent_name);
  info.intent = intent;

  RwRouteNodeType node_type = RwRouteNodeType::NON_LOCAL;
  LocalType local = LocalType::NONE;
  if (local_wire_id != DeviceIndex::kInvalidId &&
      base_tile_type_id != DeviceIndex::kInvalidId) {
    local = LookupLocalType(base_tile_type_id, local_wire_id);
  }

  if (!is_versal_ && intent == RwRouteIntentKind::NODE_LOCAL) {
    bool local_ok = false;
    if (base_tile_type_id < local_wires_.size() &&
        local_wire_id < local_wires_[base_tile_type_id].size()) {
      local_ok = local_wires_[base_tile_type_id][local_wire_id] != 0;
    }
    if (local_ok) {
      if (local == LocalType::EAST) {
        node_type = RwRouteNodeType::LOCAL_EAST;
      } else if (local == LocalType::WEST) {
        node_type = RwRouteNodeType::LOCAL_WEST;
      } else {
        node_type = RwRouteNodeType::LOCAL_BOTH;
      }
    }
  }

  if (node_type == RwRouteNodeType::NON_LOCAL) {
    switch (intent) {
      case RwRouteIntentKind::NODE_PINFEED:
        if (is_versal_) {
          node_type = RwRouteNodeType::LOCAL_BOTH;
          break;
        }
        {
          auto it = laguna_i_.find(base_tile_id);
          if (it != laguna_i_.end() &&
              local_wire_id < it->second.size() &&
              it->second[local_wire_id]) {
            node_type = RwRouteNodeType::LAGUNA_PINFEED;
            break;
          }
        }
        // fallthrough
      case RwRouteIntentKind::NODE_PINBOUNCE:
      case RwRouteIntentKind::NODE_INODE:
      case RwRouteIntentKind::NODE_IMUX:
      case RwRouteIntentKind::NODE_CLE_CNODE:
      case RwRouteIntentKind::NODE_CLE_BNODE:
      case RwRouteIntentKind::NODE_INTF_BNODE:
      case RwRouteIntentKind::NODE_INTF_CNODE:
        if (local == LocalType::EAST) {
          node_type = RwRouteNodeType::LOCAL_EAST;
        } else if (local == LocalType::WEST) {
          node_type = RwRouteNodeType::LOCAL_WEST;
        } else {
          node_type = RwRouteNodeType::LOCAL_BOTH;
        }
        break;
      case RwRouteIntentKind::NODE_CLE_CTRL:
      case RwRouteIntentKind::NODE_INTF_CTRL:
        node_type = RwRouteNodeType::LOCAL_BOTH;
        break;
      case RwRouteIntentKind::NODE_LAGUNA_OUTPUT:
        if (base_tile_type_id == lag_lag_tile_type_id_ &&
            EndsWith(base_wire_name, "_TXOUT")) {
          node_type = RwRouteNodeType::LAGUNA_PINFEED;
        }
        break;
      case RwRouteIntentKind::NODE_LAGUNA_DATA:
        if (base_tile_type_id == lag_lag_tile_type_id_ &&
            end_tile_id != base_tile_id) {
          node_type = RwRouteNodeType::SUPER_LONG_LINE;
        }
        break;
      case RwRouteIntentKind::INTENT_DEFAULT:
        if (base_tile_type_id == laguna_tile_type_id_) {
          if (StartsWith(base_wire_name, "UBUMP")) {
            node_type = RwRouteNodeType::SUPER_LONG_LINE;
          } else if (EndsWith(base_wire_name, "_TXOUT")) {
            node_type = RwRouteNodeType::LAGUNA_PINFEED;
          }
        }
        break;
      default:
        break;
    }
  }

  if (base_tile_type_id == lag_lag_tile_type_id_) {
    if ((intent != RwRouteIntentKind::NODE_LAGUNA_OUTPUT ||
         node_type == RwRouteNodeType::LAGUNA_PINFEED) &&
        !IsTiedToVcc(base_wire_name)) {
      end_x += 1;
    }
  }

  int length = 0;
  if (base_tile_id != DeviceIndex::kInvalidId &&
      end_tile_id != DeviceIndex::kInvalidId) {
    int dx = std::abs(end_x - base_x);
    int dy = std::abs(end_y - base_y);
    if (base_tile_type_id == lag_lag_tile_type_id_) {
      length = dy;
    } else {
      length = dx + dy;
    }
  }

  info.type = node_type;
  info.end_x = ClampI16(end_x);
  info.end_y = ClampI16(end_y);
  if (base_tile_type_id == lag_lag_tile_type_id_) {
    info.begin_x = info.end_x;
  } else {
    info.begin_x = ClampI16(base_x);
  }
  info.begin_y = ClampI16(base_y);
  info.length = ClampI16(length);

  switch (info.type) {
    case RwRouteNodeType::LOCAL_EAST:
      info.local_type = LocalType::EAST;
      break;
    case RwRouteNodeType::LOCAL_WEST:
      info.local_type = LocalType::WEST;
      break;
    case RwRouteNodeType::LOCAL_BOTH:
      info.local_type = LocalType::BOTH;
      break;
    case RwRouteNodeType::LOCAL_RESERVED:
      info.local_type = LocalType::RESERVED;
      break;
    default:
      info.local_type = LocalType::NONE;
      break;
  }

  int intent_code = -1;
  switch (info.intent) {
    case RwRouteIntentKind::NODE_PINFEED:
      intent_code = 6;
      break;
    case RwRouteIntentKind::NODE_PINBOUNCE:
      intent_code = 7;
      break;
    case RwRouteIntentKind::NODE_CLE_BNODE:
      intent_code = 57;
      break;
    case RwRouteIntentKind::NODE_CLE_CNODE:
      intent_code = 58;
      break;
    case RwRouteIntentKind::NODE_CLE_CTRL:
      intent_code = 59;
      break;
    case RwRouteIntentKind::NODE_IMUX:
      intent_code = 65;
      break;
    case RwRouteIntentKind::NODE_INODE:
      intent_code = 66;
      break;
    case RwRouteIntentKind::NODE_INTF_BNODE:
      intent_code = 71;
      break;
    case RwRouteIntentKind::NODE_INTF_CNODE:
      intent_code = 72;
      break;
    case RwRouteIntentKind::NODE_INTF_CTRL:
      intent_code = 73;
      break;
    default:
      break;
  }
  info.intent_code = static_cast<std::int16_t>(intent_code);
  info.base_cost = ComputeBaseCost(node_id, intent, &info);
  if (info.type == RwRouteNodeType::INACCESSIBLE) {
    info.local_type = LocalType::NONE;
  }
  return info;
}
