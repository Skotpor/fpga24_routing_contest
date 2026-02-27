#include "topo_train.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <numeric>
#include <queue>
#include <unordered_set>

// ============================================================================
// Role graph construction (same role definition as v1)
// ============================================================================

std::uint32_t TopoTrainer::GetOrCreateRole(std::uint32_t tile_type_id,
                                           std::uint32_t local_wire_id,
                                           int intent, bool is_sink) {
  auto key = RoleKey(tile_type_id, local_wire_id);
  auto it = role_map_.find(key);
  if (it != role_map_.end()) {
    if (is_sink) roles_[it->second].is_sink = true;
    return it->second;
  }
  std::uint32_t id = static_cast<std::uint32_t>(roles_.size());
  role_map_[key] = id;
  roles_.push_back({tile_type_id, local_wire_id, intent, is_sink});
  return id;
}

void TopoTrainer::BuildRoleGraph(const DeviceReader& device_reader,
                                  const DeviceIndex& device_index,
                                  const RouteGraph& route_graph,
                                  RwRouteNodeGraph& rw_graph,
                                  std::uint32_t num_nodes) {
  auto t0 = std::chrono::steady_clock::now();

  // Phase 1: assign roles to all nodes
  node_to_role_.resize(num_nodes, UINT32_MAX);
  node_intent_.resize(num_nodes, 0);

  int max_intent = 0;
  std::uint32_t assigned = 0;
  for (std::uint32_t nid = 0; nid < num_nodes; ++nid) {
    const auto& wires = device_index.GetNodeWires(nid);
    if (wires.empty()) continue;

    std::uint32_t wire0 = wires[0];
    std::uint32_t tt = device_index.GetTileTypeIdForWire(wire0);
    std::uint32_t lw = device_index.GetLocalWireIdForWire(wire0);
    if (tt == DeviceIndex::kInvalidId || lw == DeviceIndex::kInvalidId) continue;

    RwRouteNodeInfo info = rw_graph.GetNodeInfo(nid);
    int intent_int = static_cast<int>(info.intent);
    if (intent_int > max_intent) max_intent = intent_int;

    bool is_sink = (RwIsAnyExclusiveSink(info.type) ||
                    info.intent == RwRouteIntentKind::NODE_PINFEED);

    std::uint32_t rid = GetOrCreateRole(tt, lw, intent_int, is_sink);
    node_to_role_[nid] = rid;
    node_intent_[nid] = intent_int;
    ++assigned;
  }
  num_intents_ = max_intent + 1;

  std::cout << "[topo-train] roles: " << roles_.size()
            << "  intents: " << num_intents_
            << "  nodes assigned: " << assigned
            << " / " << num_nodes << "\n";

  // Phase 2: build role adjacency from PIP edges
  role_adj_.resize(roles_.size());
  std::unordered_set<std::uint64_t> edge_set;

  // Sample up to 200K nodes to collect role edges
  std::vector<std::uint32_t> sample_nodes;
  sample_nodes.reserve(std::min(num_nodes, static_cast<std::uint32_t>(200000)));
  std::mt19937 rng(12345);
  if (num_nodes <= 200000) {
    for (std::uint32_t i = 0; i < num_nodes; ++i) {
      if (node_to_role_[i] != UINT32_MAX) sample_nodes.push_back(i);
    }
  } else {
    std::unordered_set<std::uint32_t> roles_seen;
    for (std::uint32_t i = 0; i < num_nodes; ++i) {
      if (node_to_role_[i] == UINT32_MAX) continue;
      if (roles_seen.insert(node_to_role_[i]).second) {
        sample_nodes.push_back(i);
      }
    }
    std::uniform_int_distribution<std::uint32_t> dist(0, num_nodes - 1);
    while (sample_nodes.size() < 200000) {
      std::uint32_t nid = dist(rng);
      if (node_to_role_[nid] != UINT32_MAX) {
        sample_nodes.push_back(nid);
      }
    }
  }

  std::uint64_t edge_count = 0;
  for (std::uint32_t src_nid : sample_nodes) {
    std::uint32_t src_role = node_to_role_[src_nid];
    if (src_role == UINT32_MAX) continue;

    route_graph.ForEachOutgoingEdge(src_nid, [&](const RouteGraph::Edge& edge) {
      std::uint32_t dst_nid = edge.to_node_id;
      if (dst_nid >= num_nodes || node_to_role_[dst_nid] == UINT32_MAX) return;

      std::uint32_t dst_role = node_to_role_[dst_nid];
      if (src_role == dst_role) return;

      std::uint64_t ekey = (static_cast<std::uint64_t>(src_role) << 32) | dst_role;
      if (edge_set.insert(ekey).second) {
        role_adj_[src_role].push_back(dst_role);
        ++edge_count;
      }
    });
  }

  // Cross-tile edges from multi-wire nodes
  std::uint64_t cross_edges = 0;
  for (std::uint32_t nid : sample_nodes) {
    const auto& wires = device_index.GetNodeWires(nid);
    if (wires.size() < 2) continue;

    std::vector<std::uint32_t> wire_roles;
    for (std::uint32_t wid : wires) {
      std::uint32_t tt = device_index.GetTileTypeIdForWire(wid);
      std::uint32_t lw = device_index.GetLocalWireIdForWire(wid);
      if (tt == DeviceIndex::kInvalidId || lw == DeviceIndex::kInvalidId) continue;
      auto key = RoleKey(tt, lw);
      auto it = role_map_.find(key);
      if (it != role_map_.end()) {
        wire_roles.push_back(it->second);
      }
    }
    for (size_t i = 0; i < wire_roles.size(); ++i) {
      for (size_t j = i + 1; j < wire_roles.size(); ++j) {
        if (wire_roles[i] == wire_roles[j]) continue;
        std::uint64_t ekey1 = (static_cast<std::uint64_t>(wire_roles[i]) << 32) | wire_roles[j];
        std::uint64_t ekey2 = (static_cast<std::uint64_t>(wire_roles[j]) << 32) | wire_roles[i];
        if (edge_set.insert(ekey1).second) {
          role_adj_[wire_roles[i]].push_back(wire_roles[j]);
          ++cross_edges;
        }
        if (edge_set.insert(ekey2).second) {
          role_adj_[wire_roles[j]].push_back(wire_roles[i]);
          ++cross_edges;
        }
      }
    }
  }

  // Build sorted adjacency lists for O(log n) neighbor lookup
  role_adj_sorted_.resize(roles_.size());
  for (std::size_t r = 0; r < roles_.size(); ++r) {
    role_adj_sorted_[r] = role_adj_[r];
    std::sort(role_adj_sorted_[r].begin(), role_adj_sorted_[r].end());
    // Remove duplicates from sorted list
    role_adj_sorted_[r].erase(
        std::unique(role_adj_sorted_[r].begin(), role_adj_sorted_[r].end()),
        role_adj_sorted_[r].end());
  }

  // Build flat edge list for training
  all_edges_.clear();
  all_edges_.reserve(edge_count + cross_edges);
  for (std::uint32_t r = 0; r < static_cast<std::uint32_t>(roles_.size()); ++r) {
    for (std::uint32_t nbr : role_adj_[r]) {
      all_edges_.push_back({r, nbr});
    }
  }

  auto t1 = std::chrono::steady_clock::now();
  double sec = std::chrono::duration<double>(t1 - t0).count();

  int sink_roles = 0;
  for (const auto& r : roles_) {
    if (r.is_sink) ++sink_roles;
  }

  // Compute degree stats
  std::uint32_t max_deg = 0, min_deg = UINT32_MAX;
  double sum_deg = 0;
  for (const auto& adj : role_adj_sorted_) {
    auto d = static_cast<std::uint32_t>(adj.size());
    if (d > max_deg) max_deg = d;
    if (d < min_deg) min_deg = d;
    sum_deg += d;
  }
  double avg_deg = roles_.empty() ? 0 : sum_deg / roles_.size();

  std::cout << "[topo-train] role graph: " << roles_.size() << " roles, "
            << all_edges_.size() << " edges ("
            << edge_count << " PIP + " << cross_edges << " cross-tile), "
            << sink_roles << " sink roles\n"
            << "[topo-train] degree stats: min=" << min_deg
            << " avg=" << avg_deg
            << " max=" << max_deg
            << " (" << sec << " sec)\n";
}

// ============================================================================
// Neighbor lookup (binary search on sorted adjacency)
// ============================================================================

bool TopoTrainer::IsNeighbor(std::uint32_t u, std::uint32_t v) const {
  const auto& adj = role_adj_sorted_[u];
  return std::binary_search(adj.begin(), adj.end(), v);
}

// ============================================================================
// Base embedding: role_emb[r] + intent_emb[intent_of_r]
// ============================================================================

void TopoTrainer::GetBaseVec(std::uint32_t role_id, float* out, int dim) const {
  int intent = roles_[role_id].intent;
  for (int d = 0; d < dim; ++d) {
    out[d] = role_emb_[role_id][d];
    if (intent < static_cast<int>(intent_emb_.size())) {
      out[d] += intent_emb_[intent][d];
    }
  }
}

// ============================================================================
// InfoNCE SGD step
//
// Loss = -log( exp(sim(a,p)/τ) / (exp(sim(a,p)/τ) + Σ exp(sim(a,ni)/τ)) )
//
// Returns the loss value for monitoring.
// ============================================================================

float TopoTrainer::InfoNCEStep(std::uint32_t anchor, std::uint32_t positive,
                                const std::uint32_t* negatives, int num_neg,
                                float lr, float temperature, int dim) {
  // Compute embeddings
  std::vector<float> a_v(dim), p_v(dim);
  GetBaseVec(anchor, a_v.data(), dim);
  GetBaseVec(positive, p_v.data(), dim);

  float inv_tau = 1.0f / temperature;

  // Compute sim(anchor, positive) / τ
  float sim_pos = 0.0f;
  for (int d = 0; d < dim; ++d) sim_pos += a_v[d] * p_v[d];
  sim_pos *= inv_tau;

  // Compute sim(anchor, neg_i) / τ for each negative
  std::vector<float> neg_vecs(num_neg * dim);
  std::vector<float> sim_negs(num_neg);
  for (int n = 0; n < num_neg; ++n) {
    GetBaseVec(negatives[n], &neg_vecs[n * dim], dim);
    float sim = 0.0f;
    for (int d = 0; d < dim; ++d)
      sim += a_v[d] * neg_vecs[n * dim + d];
    sim_negs[n] = sim * inv_tau;
  }

  // Stable softmax: subtract max before exp
  float max_sim = sim_pos;
  for (int n = 0; n < num_neg; ++n)
    if (sim_negs[n] > max_sim) max_sim = sim_negs[n];

  float exp_pos = std::exp(sim_pos - max_sim);
  float sum_exp = exp_pos;
  std::vector<float> exp_negs(num_neg);
  for (int n = 0; n < num_neg; ++n) {
    exp_negs[n] = std::exp(sim_negs[n] - max_sim);
    sum_exp += exp_negs[n];
  }

  // Loss = -log(exp_pos / sum_exp)
  float loss = -std::log(exp_pos / sum_exp + 1e-10f);

  // Probability of positive
  float p_prob = exp_pos / sum_exp;

  // Gradient updates
  // ∂L/∂a = (p_prob - 1) * p_v/τ + Σ (p_ni * neg_vi/τ)
  // ∂L/∂p = (p_prob - 1) * a_v/τ
  // ∂L/∂neg_i = p_ni * a_v/τ

  int a_intent = roles_[anchor].intent;
  int p_intent = roles_[positive].intent;

  for (int d = 0; d < dim; ++d) {
    float grad_anchor = (p_prob - 1.0f) * p_v[d] * inv_tau;
    for (int n = 0; n < num_neg; ++n) {
      float p_n = exp_negs[n] / sum_exp;
      grad_anchor += p_n * neg_vecs[n * dim + d] * inv_tau;
    }

    // Update anchor embeddings
    role_emb_[anchor][d] -= lr * grad_anchor;
    if (a_intent < static_cast<int>(intent_emb_.size()))
      intent_emb_[a_intent][d] -= lr * grad_anchor;

    // Update positive embeddings
    float grad_pos = (p_prob - 1.0f) * a_v[d] * inv_tau;
    role_emb_[positive][d] -= lr * grad_pos;
    if (p_intent < static_cast<int>(intent_emb_.size()))
      intent_emb_[p_intent][d] -= lr * grad_pos;
  }

  // Update negative embeddings
  for (int n = 0; n < num_neg; ++n) {
    float p_n = exp_negs[n] / sum_exp;
    int n_intent = roles_[negatives[n]].intent;
    for (int d = 0; d < dim; ++d) {
      float grad_neg = p_n * a_v[d] * inv_tau;
      role_emb_[negatives[n]][d] -= lr * grad_neg;
      if (n_intent < static_cast<int>(intent_emb_.size()))
        intent_emb_[n_intent][d] -= lr * grad_neg;
    }
  }

  return loss;
}

// ============================================================================
// Post-training GNN smoothing (Laplacian smoothing with residual)
//
// For each role r:
//   new_emb[r] = α * base_emb[r] + (1-α) * mean(base_emb[n] for n ∈ N(r))
//
// This is applied to the final embeddings (after training) to capture
// multi-hop structural similarity without explicit BFS.
// ============================================================================

void TopoTrainer::MessagePassingSmooth(int passes, float alpha, int dim) {
  const int num_roles = static_cast<int>(roles_.size());
  if (num_roles == 0) return;

  // Compute base embeddings (role_emb + intent_emb)
  std::vector<std::vector<float>> current(num_roles, std::vector<float>(dim));
  for (int r = 0; r < num_roles; ++r) {
    GetBaseVec(static_cast<std::uint32_t>(r), current[r].data(), dim);
  }

  for (int pass = 0; pass < passes; ++pass) {
    std::vector<std::vector<float>> smoothed(num_roles, std::vector<float>(dim));

    for (int r = 0; r < num_roles; ++r) {
      const auto& neighbors = role_adj_sorted_[r];

      if (neighbors.empty()) {
        // No neighbors: keep self embedding
        smoothed[r] = current[r];
        continue;
      }

      // Mean of neighbor embeddings
      std::vector<float> neighbor_mean(dim, 0.0f);
      for (std::uint32_t nbr : neighbors) {
        for (int d = 0; d < dim; ++d) {
          neighbor_mean[d] += current[nbr][d];
        }
      }
      float inv_count = 1.0f / static_cast<float>(neighbors.size());
      for (int d = 0; d < dim; ++d) {
        neighbor_mean[d] *= inv_count;
      }

      // Residual: α * self + (1-α) * neighbor_mean
      for (int d = 0; d < dim; ++d) {
        smoothed[r][d] = alpha * current[r][d]
                       + (1.0f - alpha) * neighbor_mean[d];
      }
    }

    current = std::move(smoothed);
    std::cout << "[topo-train] smoothing pass " << (pass + 1) << "/" << passes
              << " done\n";
  }

  // Write smoothed embeddings back to role_emb_, clear intent_emb_ contribution
  // (since intent is already baked into the smoothed result)
  for (int r = 0; r < num_roles; ++r) {
    role_emb_[r] = current[r];
  }
  // Zero out intent_emb_ so GetBaseVec returns just role_emb_
  for (auto& v : intent_emb_) {
    std::fill(v.begin(), v.end(), 0.0f);
  }
}

// ============================================================================
// Embedding quality diagnostics
// ============================================================================

void TopoTrainer::PrintDiagnostics(int dim) const {
  const int num_roles = static_cast<int>(roles_.size());
  if (num_roles < 2) return;

  // Sample random pairs and compute dot product distribution
  std::mt19937 rng(999);
  std::uniform_int_distribution<int> rdist(0, num_roles - 1);

  const int N_PAIRS = 10000;
  std::vector<float> dots;
  dots.reserve(N_PAIRS);

  // First, L2 normalize all embeddings temporarily
  std::vector<std::vector<float>> normed(num_roles, std::vector<float>(dim));
  for (int r = 0; r < num_roles; ++r) {
    GetBaseVec(static_cast<std::uint32_t>(r), normed[r].data(), dim);
    float norm = 0.0f;
    for (int d = 0; d < dim; ++d) norm += normed[r][d] * normed[r][d];
    norm = std::sqrt(norm);
    if (norm > 1e-8f) {
      for (int d = 0; d < dim; ++d) normed[r][d] /= norm;
    }
  }

  // Random pairs
  for (int i = 0; i < N_PAIRS; ++i) {
    int a = rdist(rng);
    int b = rdist(rng);
    if (a == b) { b = (a + 1) % num_roles; }
    float dot = 0.0f;
    for (int d = 0; d < dim; ++d) dot += normed[a][d] * normed[b][d];
    dots.push_back(dot);
  }

  // Histogram: [-1,-0.8), [-0.8,-0.6), ..., [0.8,1.0]
  int histo[10] = {};
  for (float d : dots) {
    int bin = static_cast<int>((d + 1.0f) * 5.0f);
    if (bin < 0) bin = 0;
    if (bin > 9) bin = 9;
    histo[bin]++;
  }
  std::cout << "[topo-train] NormDot distribution (10K random pairs):\n";
  const char* labels[] = {"[-1.0,-0.8)", "[-0.8,-0.6)", "[-0.6,-0.4)",
                           "[-0.4,-0.2)", "[-0.2, 0.0)", "[ 0.0, 0.2)",
                           "[ 0.2, 0.4)", "[ 0.4, 0.6)", "[ 0.6, 0.8)",
                           "[ 0.8, 1.0]"};
  for (int i = 0; i < 10; ++i) {
    std::cout << "  " << labels[i] << ": " << histo[i]
              << " (" << (100.0f * histo[i] / N_PAIRS) << "%)\n";
  }

  // Neighbor vs non-neighbor similarity comparison
  float sum_neighbor = 0.0f, sum_non_neighbor = 0.0f;
  int cnt_neighbor = 0, cnt_non_neighbor = 0;
  const int MAX_CHECK = 5000;
  for (int i = 0; i < MAX_CHECK && i < num_roles; ++i) {
    const auto& adj = role_adj_sorted_[i];
    // Neighbor pairs
    for (std::size_t j = 0; j < std::min(adj.size(), std::size_t(5)); ++j) {
      float dot = 0.0f;
      for (int d = 0; d < dim; ++d) dot += normed[i][d] * normed[adj[j]][d];
      sum_neighbor += dot;
      ++cnt_neighbor;
    }
    // Non-neighbor pairs (random)
    for (int j = 0; j < 5; ++j) {
      int other = rdist(rng);
      if (other == i || IsNeighbor(i, other)) continue;
      float dot = 0.0f;
      for (int d = 0; d < dim; ++d) dot += normed[i][d] * normed[other][d];
      sum_non_neighbor += dot;
      ++cnt_non_neighbor;
    }
  }
  float avg_nbr = cnt_neighbor > 0 ? sum_neighbor / cnt_neighbor : 0.0f;
  float avg_non = cnt_non_neighbor > 0 ? sum_non_neighbor / cnt_non_neighbor : 0.0f;
  std::cout << "[topo-train] avg neighbor similarity: " << avg_nbr
            << "  avg non-neighbor: " << avg_non
            << "  gap: " << (avg_nbr - avg_non) << "\n";
}

// ============================================================================
// Training loop: InfoNCE contrastive learning with semi-hard negatives
// ============================================================================

void TopoTrainer::Train(const TrainConfig& config) {
  auto t0 = std::chrono::steady_clock::now();

  const int dim = config.dim;
  const int num_roles = static_cast<int>(roles_.size());
  const int num_intents = num_intents_;

  if (all_edges_.empty()) {
    std::cerr << "[topo-train] WARNING: no edges in role graph\n";
    return;
  }

  // Initialize embeddings
  std::mt19937 rng(config.seed);
  std::uniform_real_distribution<float> init_dist(-0.1f, 0.1f);

  role_emb_.resize(num_roles, std::vector<float>(dim));
  intent_emb_.resize(num_intents, std::vector<float>(dim));

  for (auto& v : role_emb_) {
    for (auto& x : v) x = init_dist(rng);
  }
  for (auto& v : intent_emb_) {
    for (auto& x : v) x = init_dist(rng);
  }

  std::cout << "[topo-train] InfoNCE training: " << all_edges_.size() << " edges, "
            << config.neg_per_edge << " negatives/edge (hard_ratio="
            << config.hard_neg_ratio << "), τ=" << config.temperature
            << ", lr=" << config.lr << ", epochs=" << config.epochs << "\n";

  // Pre-compute: for each role, collect 2-hop non-neighbors for semi-hard sampling
  // (lazily cached; we only cache for roles that appear as anchors)
  std::vector<std::vector<std::uint32_t>> two_hop_cache(num_roles);
  std::vector<bool> two_hop_built(num_roles, false);

  auto get_two_hop_non_neighbors = [&](std::uint32_t u) -> const std::vector<std::uint32_t>& {
    if (!two_hop_built[u]) {
      const auto& one_hop = role_adj_sorted_[u];
      std::unordered_set<std::uint32_t> excluded(one_hop.begin(), one_hop.end());
      excluded.insert(u);

      std::unordered_set<std::uint32_t> candidates;
      for (std::uint32_t v : one_hop) {
        for (std::uint32_t w : role_adj_sorted_[v]) {
          if (excluded.find(w) == excluded.end()) {
            candidates.insert(w);
          }
        }
      }
      two_hop_cache[u].assign(candidates.begin(), candidates.end());
      two_hop_built[u] = true;
    }
    return two_hop_cache[u];
  };

  // Training loop
  std::vector<std::size_t> edge_indices(all_edges_.size());
  std::iota(edge_indices.begin(), edge_indices.end(), 0);

  std::vector<std::uint32_t> neg_buffer(config.neg_per_edge);
  std::uniform_int_distribution<int> role_dist(0, num_roles - 1);

  for (int epoch = 0; epoch < config.epochs; ++epoch) {
    std::shuffle(edge_indices.begin(), edge_indices.end(), rng);

    // Sample edges for this epoch
    int num_edges_this_epoch = std::min(
        static_cast<int>(all_edges_.size()), config.max_train_edges);

    float epoch_loss = 0.0f;
    int loss_count = 0;

    for (int ei = 0; ei < num_edges_this_epoch; ++ei) {
      const auto& edge = all_edges_[edge_indices[ei]];
      std::uint32_t anchor = edge.src;
      std::uint32_t positive = edge.dst;

      // Sample negatives: mix of semi-hard + random
      int num_hard = static_cast<int>(config.neg_per_edge * config.hard_neg_ratio);
      int num_random = config.neg_per_edge - num_hard;

      int neg_idx = 0;

      // Semi-hard negatives: 2-hop non-neighbors of anchor
      const auto& two_hop = get_two_hop_non_neighbors(anchor);
      if (!two_hop.empty() && num_hard > 0) {
        std::uniform_int_distribution<int> th_dist(
            0, static_cast<int>(two_hop.size()) - 1);
        for (int h = 0; h < num_hard && neg_idx < config.neg_per_edge; ++h) {
          neg_buffer[neg_idx++] = two_hop[th_dist(rng)];
        }
      }

      // Random negatives: any role that is NOT a direct neighbor
      while (neg_idx < config.neg_per_edge) {
        std::uint32_t w = static_cast<std::uint32_t>(role_dist(rng));
        if (w != anchor && !IsNeighbor(anchor, w)) {
          neg_buffer[neg_idx++] = w;
        }
      }

      // InfoNCE step
      float loss = InfoNCEStep(anchor, positive, neg_buffer.data(),
                               config.neg_per_edge, config.lr,
                               config.temperature, dim);
      epoch_loss += loss;
      ++loss_count;
    }

    if ((epoch + 1) % 10 == 0 || epoch == 0 || epoch == config.epochs - 1) {
      float avg_loss = loss_count > 0 ? epoch_loss / loss_count : 0.0f;
      std::cout << "[topo-train] epoch " << (epoch + 1) << "/" << config.epochs
                << "  avg_loss=" << avg_loss
                << "  edges=" << num_edges_this_epoch << "\n";
    }
  }

  auto t1 = std::chrono::steady_clock::now();
  double train_sec = std::chrono::duration<double>(t1 - t0).count();
  std::cout << "[topo-train] InfoNCE training done in " << train_sec << " sec\n";

  // Post-training diagnostics (before smoothing)
  std::cout << "[topo-train] --- before smoothing ---\n";
  PrintDiagnostics(dim);

  // Post-training GNN smoothing
  if (config.mp_smooth > 0) {
    std::cout << "[topo-train] applying " << config.mp_smooth
              << " message-passing smoothing passes (α=" << config.mp_alpha << ")\n";
    MessagePassingSmooth(config.mp_smooth, config.mp_alpha, dim);

    // Post-smoothing diagnostics
    std::cout << "[topo-train] --- after smoothing ---\n";
    PrintDiagnostics(dim);
  }
}

// ============================================================================
// Export: role-based embeddings (compact, ~1 MB)
// Binary format v3: header(32B) + role embeddings + role map + tile name map
// ============================================================================

bool TopoTrainer::ExportEmbeddings(const std::string& path,
                                    const DeviceIndex& device_index,
                                    std::uint32_t num_nodes,
                                    std::string* error) {
  const int dim = TOPO_DIM;
  if (role_emb_.empty()) {
    if (error) *error = "not trained yet";
    return false;
  }

  auto t0 = std::chrono::steady_clock::now();

  const std::uint32_t num_roles = static_cast<std::uint32_t>(roles_.size());

  // Step 1: compute float embedding for each role
  std::vector<std::vector<float>> role_float(num_roles, std::vector<float>(dim, 0.0f));
  for (std::uint32_t r = 0; r < num_roles; ++r) {
    GetBaseVec(r, role_float[r].data(), dim);
  }

  // Step 2: L2 normalize per-role
  for (std::uint32_t r = 0; r < num_roles; ++r) {
    float norm = 0.0f;
    for (int d = 0; d < dim; ++d) {
      norm += role_float[r][d] * role_float[r][d];
    }
    norm = std::sqrt(norm);
    if (norm > 1e-8f) {
      for (int d = 0; d < dim; ++d) {
        role_float[r][d] /= norm;
      }
    }
  }

  // Step 3: mean-center across all roles
  std::vector<float> mean(dim, 0.0f);
  for (std::uint32_t r = 0; r < num_roles; ++r) {
    for (int d = 0; d < dim; ++d) {
      mean[d] += role_float[r][d];
    }
  }
  for (int d = 0; d < dim; ++d) {
    mean[d] /= static_cast<float>(num_roles);
  }
  for (std::uint32_t r = 0; r < num_roles; ++r) {
    for (int d = 0; d < dim; ++d) {
      role_float[r][d] -= mean[d];
    }
  }

  // Step 4: compute global max absolute value for quantisation
  float abs_max = 0.0f;
  for (std::uint32_t r = 0; r < num_roles; ++r) {
    for (int d = 0; d < dim; ++d) {
      float v = std::abs(role_float[r][d]);
      if (v > abs_max) abs_max = v;
    }
  }
  if (abs_max < 1e-8f) abs_max = 1.0f;
  float scale = 127.0f / abs_max;

  // Step 5: quantise role embeddings to int8
  std::vector<TopoEmbEntry> role_entries(num_roles);
  std::memset(role_entries.data(), 0, sizeof(TopoEmbEntry) * num_roles);
  for (std::uint32_t r = 0; r < num_roles; ++r) {
    for (int d = 0; d < dim; ++d) {
      float v = role_float[r][d] * scale;
      int q = static_cast<int>(std::round(v));
      if (q > 127) q = 127;
      if (q < -127) q = -127;
      role_entries[r].emb[d] = static_cast<std::int8_t>(q);
    }
  }

  // Step 6: build role map entries
  struct RoleMapEntry {
    std::uint32_t tile_type_id;
    std::uint32_t wire_index;
    std::uint32_t role_id;
  };
  static_assert(sizeof(RoleMapEntry) == 12, "RoleMapEntry must be 12 bytes");

  std::vector<RoleMapEntry> map_entries;
  map_entries.reserve(role_map_.size());
  for (const auto& kv : role_map_) {
    RoleMapEntry e;
    e.tile_type_id = static_cast<std::uint32_t>(kv.first >> 32);
    e.wire_index = static_cast<std::uint32_t>(kv.first & 0xFFFFFFFF);
    e.role_id = kv.second;
    map_entries.push_back(e);
  }
  std::uint32_t num_map_entries = static_cast<std::uint32_t>(map_entries.size());

  // Step 7: collect tile name → device tile_type_id map
  struct TileMapEntry {
    std::string name;
    std::uint32_t dev_type;
  };
  std::vector<TileMapEntry> tile_map;
  {
    const auto& name_map = device_index.TileNameMap();
    tile_map.reserve(name_map.size());
    for (const auto& kv : name_map) {
      std::uint32_t ttype = device_index.GetTileTypeId(kv.second);
      if (ttype != DeviceIndex::kInvalidId) {
        tile_map.push_back({kv.first, ttype});
      }
    }
  }
  std::uint32_t num_tile_map = static_cast<std::uint32_t>(tile_map.size());

  // Step 8: write binary file (version 3)
  std::ofstream fout(path, std::ios::binary);
  if (!fout.is_open()) {
    if (error) *error = "cannot create file: " + path;
    return false;
  }

  struct {
    std::uint32_t magic = TOPO_MAGIC;
    std::uint32_t version = TOPO_VERSION;
    std::uint32_t num_roles;
    std::uint32_t num_map_entries;
    std::uint32_t dim;
    std::uint32_t num_tile_map;
    std::uint32_t pad[2] = {0, 0};
  } header;
  static_assert(sizeof(header) == 32, "v3 header must be 32 bytes");
  header.num_roles = num_roles;
  header.num_map_entries = num_map_entries;
  header.dim = static_cast<std::uint32_t>(dim);
  header.num_tile_map = num_tile_map;

  fout.write(reinterpret_cast<const char*>(&header), sizeof(header));
  fout.write(reinterpret_cast<const char*>(role_entries.data()),
             static_cast<std::streamsize>(sizeof(TopoEmbEntry) * num_roles));
  fout.write(reinterpret_cast<const char*>(map_entries.data()),
             static_cast<std::streamsize>(sizeof(RoleMapEntry) * num_map_entries));

  // Write tile name map (variable-length records)
  std::size_t tile_map_bytes = 0;
  for (const auto& tm : tile_map) {
    std::uint16_t name_len = static_cast<std::uint16_t>(tm.name.size());
    fout.write(reinterpret_cast<const char*>(&name_len), sizeof(name_len));
    fout.write(tm.name.data(), name_len);
    fout.write(reinterpret_cast<const char*>(&tm.dev_type), sizeof(tm.dev_type));
    tile_map_bytes += sizeof(name_len) + name_len + sizeof(tm.dev_type);
  }
  fout.close();

  auto t1 = std::chrono::steady_clock::now();
  double sec = std::chrono::duration<double>(t1 - t0).count();

  std::size_t file_size = sizeof(header) + sizeof(TopoEmbEntry) * num_roles
                        + sizeof(RoleMapEntry) * num_map_entries + tile_map_bytes;
  std::cout << "[topo-train] exported v3: " << num_roles << " role embeddings + "
            << num_map_entries << " role map + "
            << num_tile_map << " tile map (dim=" << dim
            << ") to " << path
            << " (" << (file_size / 1024) << " KB, "
            << sec << " sec)\n";
  return true;
}
