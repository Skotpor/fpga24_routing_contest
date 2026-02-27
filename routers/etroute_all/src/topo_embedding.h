#pragma once
// ============================================================================
// TopoRoute-style structural embedding for FPGA Interchange routing graphs.
//
// Design:
//   - Offline: per-role int8[TOPO_DIM] embedding pre-computed from
//     tile-type template role graph (architecture-only, no circuit dependence).
//   - Binary format stores role embeddings + role map (compact, ~1 MB).
//     At runtime, expanded to per-rwgraph-node table for O(1) lookup.
//   - Runtime: hard filter (dot product below adaptive threshold → prune)
//     + direction score (intent direction vs sink delta).
//   - Normalization and quantization are done at training time so the
//     hot-loop cost is a single int-dot + one float multiply.
// ============================================================================

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "route_node_types.h"

// Forward declarations
struct RWGraph;
class DeviceIndex;

// Topo per-iteration mode
enum class TopoMode : int {
  kOff  = 0,   // skip entirely (zero overhead)
  kHard = 1,   // hard prune edges below threshold (no soft penalty)
  kSoft = 2,   // soft A* cost penalty + conservative hard floor
};

// Embedding dimension — 8 effective int8 values per node.
static constexpr int TOPO_DIM = 8;

// Binary file layout (version 3, role-based + tile map):
//   Header (32 bytes):  magic(4) + version(4) + num_roles(4)
//                       + num_map_entries(4) + dim(4)
//                       + num_tile_map(4) + pad[2](8)
//   Role embeddings: int8[TOPO_DIM] × num_roles  (8 bytes each)
//   Role map entries: (tile_type_id:u32, wire_index:u32, role_id:u32) × num_map_entries
//   Tile map entries: (tile_name_len:u16, tile_name:char[], dev_tile_type:u32)
//                     × num_tile_map
static constexpr std::uint32_t TOPO_MAGIC = 0x544F504F; // "TOPO"
static constexpr std::uint32_t TOPO_VERSION = 3;

struct alignas(8) TopoEmbEntry {
  std::int8_t emb[TOPO_DIM]; // quantized embedding (pre-normalized)
};
static_assert(sizeof(TopoEmbEntry) == 8, "TopoEmbEntry should be 8 bytes");

class TopoEmbedding {
 public:
  // Load role-based binary embedding file.  Returns true on success.
  bool Load(const std::string& path, std::string* error = nullptr);

  // After loading, expand role embeddings to per-rwgraph-node table.
  // v3 format includes a tile name → device tile_type_id map embedded
  // in the file, so NO DeviceIndex is needed at routing time.
  // Must be called before Get() is usable.
  bool BuildPerNodeTable(const RWGraph& rwgraph,
                         std::string* error = nullptr);

  // Legacy v3 overload that accepts DeviceIndex but ignores it
  // (tile map is embedded in the file).
  bool BuildPerNodeTable(const RWGraph& rwgraph, const DeviceIndex& device_index,
                         std::string* error = nullptr) {
    (void)device_index;
    return BuildPerNodeTable(rwgraph, error);
  }

  // Whether embeddings are loaded and per-node table is built.
  bool Enabled() const { return enabled_; }

  // Number of nodes in the per-node table (= rwgraph node count).
  std::size_t Size() const { return data_.size(); }

  // Embedding for a rwgraph node (after BuildPerNodeTable).
  const TopoEmbEntry& Get(std::uint32_t node_id) const {
    return data_[node_id];
  }

  // ----------- Hot-loop utilities (inlined for speed) -----------

  // Compute int dot product between two embeddings.
  // Result is in [-127*127*8, +127*127*8] = [-129032, +129032].
  static inline int DotProduct(const TopoEmbEntry& a, const TopoEmbEntry& b) {
    // Manually unrolled 8-element dot product for speed
    return static_cast<int>(a.emb[0]) * static_cast<int>(b.emb[0])
         + static_cast<int>(a.emb[1]) * static_cast<int>(b.emb[1])
         + static_cast<int>(a.emb[2]) * static_cast<int>(b.emb[2])
         + static_cast<int>(a.emb[3]) * static_cast<int>(b.emb[3])
         + static_cast<int>(a.emb[4]) * static_cast<int>(b.emb[4])
         + static_cast<int>(a.emb[5]) * static_cast<int>(b.emb[5])
         + static_cast<int>(a.emb[6]) * static_cast<int>(b.emb[6])
         + static_cast<int>(a.emb[7]) * static_cast<int>(b.emb[7]);
  }

  // Normalised dot product → [-1.0, +1.0].
  static constexpr float kDotNorm = 1.0f / (127.0f * 127.0f * TOPO_DIM);

  static inline float NormDot(const TopoEmbEntry& a, const TopoEmbEntry& b) {
    return static_cast<float>(DotProduct(a, b)) * kDotNorm;
  }

  // Direction score: how well does the child intent direction align with
  // the child→sink vector?  Returns [-1.0, +1.0].
  //  intent_dx = sign(end_x - begin_x) for H-type, 0 for V-type, etc.
  //  intent_dy = sign(end_y - begin_y) for V-type, 0 for H-type, etc.
  static inline float DirScore(int child_end_x, int child_end_y,
                                int sink_x, int sink_y,
                                int intent_dx, int intent_dy) {
    int delta_x = sink_x - child_end_x;
    int delta_y = sink_y - child_end_y;
    // Manhattan distance (avoid division by zero)
    int dist = std::abs(delta_x) + std::abs(delta_y);
    if (dist == 0) return 1.0f;
    // Signed alignment
    float align = static_cast<float>(intent_dx * delta_x + intent_dy * delta_y)
                  / static_cast<float>(dist);
    return align;
  }

  // Combined filter score:  struct_dot + lambda * dir_score.
  // If score < threshold → prune edge.
  static inline float CombinedScore(float struct_dot, float dir_score,
                                     float lambda) {
    return struct_dot + lambda * dir_score;
  }

  // Compute hard-mode direction threshold for a given iteration.
  // HARD mode filters based on dir_score (alignment with sink direction).
  //   iter 1: aggressive (= hard_thresh, e.g., -0.50 → prune ~26%)
  //   iter 2: moderate (= hard_thresh - 0.10, e.g., -0.60 → prune ~18%)
  //   iter 3+: relaxed (= hard_thresh - 0.15, e.g., -0.65)  [for small designs]
  static inline float HardThreshold(int iter, float hard_thresh) {
    if (iter <= 1) return hard_thresh;
    if (iter <= 2) return hard_thresh - 0.10f;
    return hard_thresh - 0.15f;
  }

  // ---- Embedding-derived corridor filter ----
  // Per-intent orthogonal corridor limits extracted from embedding space
  // analysis (P97 percentile of BFS-observed offsets).
  // Values of 999 mean "no corridor limit" (effectively disabled).
  // Only meaningful when limit < bbox extension (ext_x=3, ext_y=15).
  //
  // Useful tightenings (UltraScale+):
  //   HQUAD  Y≤4  (vs bbox ext_y=15, saves ~73% range)
  //   SINGLE Y≤5  (vs 15, saves ~67%)
  //   DOUBLE Y≤6  (vs 15, saves ~60%)
  struct CorridorLimits {
    int max_off_y;  // max allowed Y offset from connection corridor
    int max_off_x;  // max allowed X offset from connection corridor
  };

  // Get corridor limits for a given wire intent.
  // Returns {999,999} for non-wire or unknown intents.
  static inline CorridorLimits GetCorridorLimits(RwRouteIntentKind intent) {
    // Table derived from embedding-space corridor analysis (P97).
    // Intent enum values are sparse, so use a switch.
    switch (intent) {
      case RwRouteIntentKind::NODE_HQUAD:   return {4, 999};
      case RwRouteIntentKind::NODE_SINGLE:  return {5, 999};
      case RwRouteIntentKind::NODE_DOUBLE:  return {6, 999};
      // The following have corridor >= bbox extension, so no benefit:
      // NODE_HLONG: corridor_y=16 >= ext_y=15
      // NODE_VLONG: corridor_x=8 >= ext_x=3
      // NODE_VQUAD: corridor_x=2 ≈ ext_x=3 (marginal)
      default: return {999, 999};
    }
  }

  // Check if a wire node passes the corridor filter.
  // corr_min/max are the raw source-sink coordinate ranges (no extension).
  // Returns true if the node is within the corridor, false if it should be pruned.
  static inline bool CorridorCheck(RwRouteIntentKind intent,
                                    int end_x, int end_y,
                                    int corr_min_x, int corr_max_x,
                                    int corr_min_y, int corr_max_y) {
    CorridorLimits lim = GetCorridorLimits(intent);
    if (lim.max_off_y < 999) {
      int off_y = 0;
      if (end_y < corr_min_y) off_y = corr_min_y - end_y;
      else if (end_y > corr_max_y) off_y = end_y - corr_max_y;
      if (off_y > lim.max_off_y) return false;
    }
    if (lim.max_off_x < 999) {
      int off_x = 0;
      if (end_x < corr_min_x) off_x = corr_min_x - end_x;
      else if (end_x > corr_max_x) off_x = end_x - corr_max_x;
      if (off_x > lim.max_off_x) return false;
    }
    return true;
  }

  // Return per-intent canonical direction vector (dx, dy).
  // For non-directional intents (LOCAL, PINFEED) returns (0,0).
  static void IntentDirection(int intent, int begin_x, int begin_y,
                              int end_x, int end_y,
                              int* out_dx, int* out_dy);

 private:
  // Role-based storage (loaded from file)
  std::vector<TopoEmbEntry> role_data_;          // [num_roles]
  std::unordered_map<std::uint64_t, std::uint32_t> role_map_; // key → role_id
  bool loaded_ = false;

  // Tile name → device tile_type_id map (loaded from v3 file)
  std::unordered_map<std::string, std::uint32_t> tile_name_to_dev_type_;

  // Per-rwgraph-node expanded table (built at runtime)
  std::vector<TopoEmbEntry> data_;               // [num_rwgraph_nodes]
  bool enabled_ = false;

  static std::uint64_t MakeRoleKey(std::uint32_t tile_type, std::uint32_t wire_index) {
    return (static_cast<std::uint64_t>(tile_type) << 32) | wire_index;
  }
};
