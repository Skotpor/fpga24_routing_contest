#include "topo_embedding.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>

#include "route_node_types.h"
#include "rwgraph_reader.h"

bool TopoEmbedding::Load(const std::string& path, std::string* error) {
  enabled_ = false;
  loaded_ = false;
  data_.clear();
  role_data_.clear();
  role_map_.clear();
  tile_name_to_dev_type_.clear();

  std::ifstream fin(path, std::ios::binary);
  if (!fin.is_open()) {
    if (error) *error = "cannot open file: " + path;
    return false;
  }

  // Read header (32 bytes for version 3)
  struct {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t num_roles;
    std::uint32_t num_map_entries;
    std::uint32_t dim;
    std::uint32_t num_tile_map;
    std::uint32_t pad[2];
  } header;
  static_assert(sizeof(header) == 32, "header must be 32 bytes");

  fin.read(reinterpret_cast<char*>(&header), sizeof(header));
  if (!fin) {
    if (error) *error = "failed to read header";
    return false;
  }
  if (header.magic != TOPO_MAGIC) {
    if (error) *error = "bad magic";
    return false;
  }
  if (header.version != TOPO_VERSION) {
    if (error) *error = "unsupported version (expected 3, got " + std::to_string(header.version) + ")";
    return false;
  }
  if (header.dim != TOPO_DIM) {
    if (error) *error = "dimension mismatch (expected " + std::to_string(TOPO_DIM) +
                        ", got " + std::to_string(header.dim) + ")";
    return false;
  }

  // Read role embeddings
  role_data_.resize(header.num_roles);
  std::size_t emb_bytes = static_cast<std::size_t>(header.num_roles) * sizeof(TopoEmbEntry);
  fin.read(reinterpret_cast<char*>(role_data_.data()), static_cast<std::streamsize>(emb_bytes));
  if (!fin) {
    if (error) *error = "truncated role embedding data";
    role_data_.clear();
    return false;
  }

  // Read role map entries
  struct RoleMapEntry {
    std::uint32_t tile_type_id;
    std::uint32_t wire_index;
    std::uint32_t role_id;
  };
  static_assert(sizeof(RoleMapEntry) == 12, "RoleMapEntry must be 12 bytes");

  std::vector<RoleMapEntry> map_entries(header.num_map_entries);
  std::size_t map_bytes = static_cast<std::size_t>(header.num_map_entries) * sizeof(RoleMapEntry);
  fin.read(reinterpret_cast<char*>(map_entries.data()), static_cast<std::streamsize>(map_bytes));
  if (!fin) {
    if (error) *error = "truncated role map data";
    role_data_.clear();
    return false;
  }

  // Build role map
  role_map_.reserve(header.num_map_entries);
  for (const auto& entry : map_entries) {
    role_map_[MakeRoleKey(entry.tile_type_id, entry.wire_index)] = entry.role_id;
  }

  // Read tile name → device tile_type_id map (v3)
  tile_name_to_dev_type_.reserve(header.num_tile_map);
  for (std::uint32_t i = 0; i < header.num_tile_map; ++i) {
    std::uint16_t name_len = 0;
    fin.read(reinterpret_cast<char*>(&name_len), sizeof(name_len));
    if (!fin) {
      if (error) *error = "truncated tile map name length";
      return false;
    }
    std::string tile_name(name_len, '\0');
    fin.read(&tile_name[0], name_len);
    if (!fin) {
      if (error) *error = "truncated tile map name";
      return false;
    }
    std::uint32_t dev_type = 0;
    fin.read(reinterpret_cast<char*>(&dev_type), sizeof(dev_type));
    if (!fin) {
      if (error) *error = "truncated tile map type";
      return false;
    }
    tile_name_to_dev_type_[tile_name] = dev_type;
  }

  loaded_ = true;
  std::cout << "[topo] loaded " << header.num_roles << " role embeddings, "
            << header.num_map_entries << " role map, "
            << header.num_tile_map << " tile map (dim="
            << header.dim << ") from " << path << "\n";
  return true;
}

bool TopoEmbedding::BuildPerNodeTable(const RWGraph& rwgraph,
                                      std::string* error) {
  enabled_ = false;
  if (!loaded_) {
    if (error) *error = "role embeddings not loaded";
    return false;
  }

  std::size_t num_nodes = rwgraph.nodes.size();
  data_.resize(num_nodes);

  TopoEmbEntry zero_emb{};
  std::memset(&zero_emb, 0, sizeof(zero_emb));

  // Build rwgraph tile_name_idx → device tile_type_id using embedded tile map.
  std::vector<std::uint32_t> rw_tile_to_dev_type(rwgraph.tile_names.size(), UINT32_MAX);
  std::uint32_t tiles_mapped = 0;
  for (std::size_t i = 0; i < rwgraph.tile_names.size(); ++i) {
    auto it = tile_name_to_dev_type_.find(rwgraph.tile_names[i]);
    if (it != tile_name_to_dev_type_.end()) {
      rw_tile_to_dev_type[i] = it->second;
      ++tiles_mapped;
    }
  }
  std::cout << "[topo] tile name mapping: " << tiles_mapped << " / "
            << rwgraph.tile_names.size() << " tiles resolved\n";

  std::uint32_t mapped = 0;
  std::uint32_t unmapped = 0;
  for (std::size_t i = 0; i < num_nodes; ++i) {
    const auto& node = rwgraph.nodes[i];
    std::uint32_t dev_tile_type = UINT32_MAX;
    if (node.tile_name_idx >= 0 &&
        static_cast<std::size_t>(node.tile_name_idx) < rw_tile_to_dev_type.size()) {
      dev_tile_type = rw_tile_to_dev_type[static_cast<std::size_t>(node.tile_name_idx)];
    }
    if (dev_tile_type == UINT32_MAX) {
      data_[i] = zero_emb;
      ++unmapped;
      continue;
    }
    std::uint64_t key = MakeRoleKey(dev_tile_type,
                                     static_cast<std::uint32_t>(node.wire_index));
    auto it = role_map_.find(key);
    if (it != role_map_.end() && it->second < role_data_.size()) {
      data_[i] = role_data_[it->second];
      ++mapped;
    } else {
      data_[i] = zero_emb;
      ++unmapped;
    }
  }

  enabled_ = true;
  std::cout << "[topo] expanded " << num_nodes << " rwgraph nodes: "
            << mapped << " mapped, " << unmapped << " unmapped\n";
  return true;
}

void TopoEmbedding::IntentDirection(int intent, int begin_x, int begin_y,
                                     int end_x, int end_y,
                                     int* out_dx, int* out_dy) {
  auto kind = static_cast<RwRouteIntentKind>(intent);
  switch (kind) {
    // Horizontal intents: direction is sign(end_x - begin_x)
    case RwRouteIntentKind::NODE_HSINGLE:
    case RwRouteIntentKind::NODE_HDOUBLE:
    case RwRouteIntentKind::NODE_HLONG:
    case RwRouteIntentKind::NODE_HQUAD:
    case RwRouteIntentKind::NODE_HLONG6:
    case RwRouteIntentKind::NODE_HLONG10:
    case RwRouteIntentKind::NODE_GLOBAL_HROUTE:
    case RwRouteIntentKind::NODE_GLOBAL_HDISTR: {
      int dx = end_x - begin_x;
      *out_dx = (dx > 0) ? 1 : (dx < 0) ? -1 : 0;
      *out_dy = 0;
      return;
    }
    // Vertical intents: direction is sign(end_y - begin_y)
    case RwRouteIntentKind::NODE_VSINGLE:
    case RwRouteIntentKind::NODE_VDOUBLE:
    case RwRouteIntentKind::NODE_VLONG:
    case RwRouteIntentKind::NODE_VQUAD:
    case RwRouteIntentKind::NODE_VLONG7:
    case RwRouteIntentKind::NODE_VLONG12:
    case RwRouteIntentKind::NODE_GLOBAL_VDISTR:
    case RwRouteIntentKind::NODE_GLOBAL_VROUTE: {
      int dy = end_y - begin_y;
      *out_dx = 0;
      *out_dy = (dy > 0) ? 1 : (dy < 0) ? -1 : 0;
      return;
    }
    // Bidirectional / non-directional intents
    case RwRouteIntentKind::NODE_SINGLE:
    case RwRouteIntentKind::NODE_DOUBLE: {
      int dx = end_x - begin_x;
      int dy = end_y - begin_y;
      *out_dx = (dx > 0) ? 1 : (dx < 0) ? -1 : 0;
      *out_dy = (dy > 0) ? 1 : (dy < 0) ? -1 : 0;
      return;
    }
    // Non-directional (local, pinfeed, etc.): no direction bias
    default:
      *out_dx = 0;
      *out_dy = 0;
      return;
  }
}
