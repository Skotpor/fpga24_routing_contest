#pragma once
// ============================================================================
// TopoRoute Training v2: Edge-level InfoNCE contrastive learning with
// semi-hard negative mining and post-training GNN smoothing.
//
// Key improvements over v1 (BFS + BPR margin):
//   1. Edge-level contrastive data: positive = direct PIP neighbors,
//      negatives = semi-hard (2-hop non-neighbors) + random.
//   2. InfoNCE loss: temperature-scaled softmax, better gradient signal
//      from multiple negatives simultaneously.
//   3. Post-training Laplacian smoothing (1-layer mean aggregation):
//      captures multi-hop graph structure without explicit BFS.
//
// All training runs in-process (pure C++, no Python needed).
// ============================================================================

#include <cstdint>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "device_index.h"
#include "device_reader.h"
#include "route_graph.h"
#include "route_node_types.h"
#include "rwroute_node_graph.h"
#include "topo_embedding.h"

class TopoTrainer {
 public:
  struct TrainConfig {
    int dim = TOPO_DIM;            // embedding dimension (must match TOPO_DIM)
    int epochs = 80;               // training epochs
    float lr = 0.01f;             // learning rate
    float temperature = 0.1f;      // InfoNCE temperature (lower → sharper)
    int neg_per_edge = 16;         // negatives per positive edge
    float hard_neg_ratio = 0.5f;   // fraction of semi-hard negatives
    int mp_smooth = 1;             // post-training smoothing passes
    float mp_alpha = 0.5f;         // self-weight in smoothing (1-α for neighbors)
    int max_train_edges = 500000;  // max edges sampled per epoch
    std::uint32_t seed = 42;
    std::string output_path;       // where to write the binary file
  };

  // Build the role graph from the device.
  void BuildRoleGraph(const DeviceReader& device_reader,
                      const DeviceIndex& device_index,
                      const RouteGraph& route_graph,
                      RwRouteNodeGraph& rw_graph,
                      std::uint32_t num_nodes);

  // Train with InfoNCE contrastive loss + GNN smoothing.
  void Train(const TrainConfig& config);

  // Export role embeddings as binary file (v3 format with tile map).
  bool ExportEmbeddings(const std::string& path,
                        const DeviceIndex& device_index,
                        std::uint32_t num_nodes,
                        std::string* error = nullptr);

  std::size_t NumRoles() const { return roles_.size(); }
  std::size_t NumIntents() const { return num_intents_; }

 private:
  struct RoleInfo {
    std::uint32_t tile_type_id;
    std::uint32_t local_wire_id;
    int intent;  // RwRouteIntentKind as int
    bool is_sink;
  };

  // Role graph
  std::vector<RoleInfo> roles_;
  std::unordered_map<std::uint64_t, std::uint32_t> role_map_;
  std::vector<std::vector<std::uint32_t>> role_adj_;         // out-edges
  std::vector<std::vector<std::uint32_t>> role_adj_sorted_;  // sorted for O(log n) lookup
  int num_intents_ = 0;

  // Per-node mapping
  std::vector<std::uint32_t> node_to_role_;
  std::vector<int> node_intent_;

  // Trainable parameters
  std::vector<std::vector<float>> role_emb_;     // [num_roles][dim]
  std::vector<std::vector<float>> intent_emb_;   // [num_intents][dim]

  // Edge list for contrastive training
  struct RoleEdge {
    std::uint32_t src;
    std::uint32_t dst;
  };
  std::vector<RoleEdge> all_edges_;

  // Helpers
  static std::uint64_t RoleKey(std::uint32_t tile_type_id,
                               std::uint32_t local_wire_id) {
    return (static_cast<std::uint64_t>(tile_type_id) << 32) | local_wire_id;
  }

  std::uint32_t GetOrCreateRole(std::uint32_t tile_type_id,
                                std::uint32_t local_wire_id,
                                int intent, bool is_sink);

  // Compute base embedding: role_emb[r] + intent_emb[intent_of_r]
  void GetBaseVec(std::uint32_t role_id, float* out, int dim) const;

  // Check if v is a direct neighbor of u (binary search on sorted adj)
  bool IsNeighbor(std::uint32_t u, std::uint32_t v) const;

  // InfoNCE SGD step: returns loss for this sample
  float InfoNCEStep(std::uint32_t anchor, std::uint32_t positive,
                    const std::uint32_t* negatives, int num_neg,
                    float lr, float temperature, int dim);

  // Post-training GNN smoothing (mean aggregation with residual)
  void MessagePassingSmooth(int passes, float alpha, int dim);

  // Print embedding quality diagnostics
  void PrintDiagnostics(int dim) const;
};
