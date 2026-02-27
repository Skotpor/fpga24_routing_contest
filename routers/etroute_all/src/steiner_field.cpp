// ============================================================================
// SteinerField implementation — GlobalVision-style Steiner Potential Field
// ============================================================================

#include "steiner_field.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <queue>
#include <utility>
#include <vector>

// ===========================================================================
// Intent classification helpers
// ===========================================================================

bool SteinerField::IsHorizontalIntent(int16_t ic) {
  const auto k = static_cast<RwRouteIntentKind>(ic);
  switch (k) {
    case RwRouteIntentKind::NODE_HLONG:
    case RwRouteIntentKind::NODE_HQUAD:
    case RwRouteIntentKind::NODE_HSINGLE:
    case RwRouteIntentKind::NODE_HDOUBLE:
    case RwRouteIntentKind::NODE_HLONG6:
    case RwRouteIntentKind::NODE_HLONG10:
    case RwRouteIntentKind::NODE_GLOBAL_HROUTE:
    case RwRouteIntentKind::NODE_GLOBAL_HDISTR:
      return true;
    default:
      return false;
  }
}

bool SteinerField::IsVerticalIntent(int16_t ic) {
  const auto k = static_cast<RwRouteIntentKind>(ic);
  switch (k) {
    case RwRouteIntentKind::NODE_VLONG:
    case RwRouteIntentKind::NODE_VQUAD:
    case RwRouteIntentKind::NODE_VSINGLE:
    case RwRouteIntentKind::NODE_VDOUBLE:
    case RwRouteIntentKind::NODE_VLONG7:
    case RwRouteIntentKind::NODE_VLONG12:
    case RwRouteIntentKind::NODE_GLOBAL_VDISTR:
    case RwRouteIntentKind::NODE_GLOBAL_VROUTE:
      return true;
    default:
      return false;
  }
}

// ===========================================================================
// Fast polynomial decay kernel: K(d²,R²) = (1 - d²/R²)²
// ===========================================================================
static inline float DecayKernel(float dist_sq, float radius_sq) {
  if (dist_sq >= radius_sq) return 0.0f;
  const float x = 1.0f - dist_sq / radius_sq;
  return x * x;
}

// Point-to-segment squared distance (Manhattan-axis-aligned segments)
static inline float PointToSegDistSq(int px, int py,
                                     int x0, int y0, int x1, int y1) {
  // Project point onto segment [p0,p1]
  float dx = static_cast<float>(x1 - x0);
  float dy = static_cast<float>(y1 - y0);
  float len_sq = dx * dx + dy * dy;
  if (len_sq < 1e-6f) {
    // Degenerate segment
    float ddx = static_cast<float>(px - x0);
    float ddy = static_cast<float>(py - y0);
    return ddx * ddx + ddy * ddy;
  }
  float t = (static_cast<float>(px - x0) * dx +
             static_cast<float>(py - y0) * dy) / len_sq;
  t = std::max(0.0f, std::min(1.0f, t));
  float closest_x = static_cast<float>(x0) + t * dx;
  float closest_y = static_cast<float>(y0) + t * dy;
  float ex = static_cast<float>(px) - closest_x;
  float ey = static_cast<float>(py) - closest_y;
  return ex * ex + ey * ey;
}

// ===========================================================================
// Build — main entry: construct Steiner tree + rasterize fields
// ===========================================================================

void SteinerField::Build(int source_x, int source_y,
                         const int *sink_xs, const int *sink_ys,
                         int num_sinks,
                         int iter,
                         const SteinerParams &params,
                         const SteinerFieldManager *manager) {
  active_ = false;
  if (num_sinks < params.min_sinks || num_sinks > params.max_sinks)
    return;
  if (width_ <= 0 || height_ <= 0)
    return;

  // --- Fast-path: skip very short / perfectly straight nets ---
  int min_x = source_x, max_x = source_x;
  int min_y = source_y, max_y = source_y;
  for (int i = 0; i < num_sinks; ++i) {
    min_x = std::min(min_x, sink_xs[i]);
    max_x = std::max(max_x, sink_xs[i]);
    min_y = std::min(min_y, sink_ys[i]);
    max_y = std::max(max_y, sink_ys[i]);
  }
  const int span_x = max_x - min_x;
  const int span_y = max_y - min_y;
  // Skip if net fits in a tiny box
  if (span_x <= 2 && span_y <= 2) return;
  // Skip perfectly straight nets (all points collinear)
  if (span_x == 0 || span_y == 0) return;

  // --- 1. Assemble pin list ---
  const int total_pins = 1 + num_sinks;
  std::vector<SPoint> pins(total_pins);
  pins[0] = {source_x, source_y, false, -1};
  for (int i = 0; i < num_sinks; ++i) {
    pins[1 + i] = {sink_xs[i], sink_ys[i], false, -1};
  }

  // --- 2. Build Steiner tree (Prim MST + greedy rewiring) ---
  BuildSteinerTree(pins, iter, params, manager);

  // --- 3. Compute topo distances & subtree sizes for sink reordering ---
  ComputeTopoAndSubtree(points_, num_sinks);

  // --- 4. Clear field and rasterize corridors ---
  Clear();

  // Dynamic sigma: shrink with iterations
  float sigma = params.sigma * std::max(0.3f,
      1.0f - params.field_iter_decay * static_cast<float>(iter - 1));
  sigma = std::max(sigma, 1.0f);

  const float hist_damp = params.hist_cong_damp;

  // Compute subtree weights for density boost
  // (simplified: use subtree_sizes_ from BFS)
  const float total_sinks_f = static_cast<float>(num_sinks);

  for (const auto &[ei, ej] : edges_) {
    if (ei < 0 || ej < 0 ||
        ei >= static_cast<int>(points_.size()) ||
        ej >= static_cast<int>(points_.size()))
      continue;

    const auto &p0 = points_[ei];
    const auto &p1 = points_[ej];

    // Subtree density boost: edges closer to leaves get wider corridors
    float edge_weight = params.edge_weight;
    // If child is a sink (index 1..num_sinks), boost by its subtree size
    int child_idx = ej;
    if (child_idx > 0 && child_idx <= num_sinks &&
        child_idx < static_cast<int>(subtree_sizes_.size())) {
      float density = static_cast<float>(subtree_sizes_[child_idx]) /
                      std::max(1.0f, total_sinks_f);
      edge_weight *= (1.0f + params.weight_scale * density);
    }

    DrawCorridor(p0.x, p0.y, p1.x, p1.y,
                 sigma, edge_weight, manager, hist_damp);
  }

  active_ = true;
}

// ===========================================================================
// BuildTreeOnly — build Steiner tree + subtree sizes, NO field rasterization
// Used for sink reordering (zero A* overhead).
// ===========================================================================

bool SteinerField::BuildTreeOnly(int source_x, int source_y,
                                 const int *sink_xs, const int *sink_ys,
                                 int num_sinks,
                                 const SteinerParams &params) {
  if (num_sinks < 2) return false;

  // Bounding box check
  int min_x = source_x, max_x = source_x;
  int min_y = source_y, max_y = source_y;
  for (int i = 0; i < num_sinks; ++i) {
    min_x = std::min(min_x, sink_xs[i]);
    max_x = std::max(max_x, sink_xs[i]);
    min_y = std::min(min_y, sink_ys[i]);
    max_y = std::max(max_y, sink_ys[i]);
  }
  if (max_x - min_x <= 2 && max_y - min_y <= 2) return false;
  if (max_x == min_x || max_y == min_y) return false;

  // Assemble pin list: pin[0] = source, pin[1..N] = sinks
  const int total_pins = 1 + num_sinks;
  std::vector<SPoint> pins(total_pins);
  pins[0] = {source_x, source_y, false, -1};
  for (int i = 0; i < num_sinks; ++i) {
    pins[1 + i] = {sink_xs[i], sink_ys[i], false, -1};
  }

  // Build Steiner tree
  BuildSteinerTree(pins, 1, params, nullptr);

  // Compute subtree sizes (for reordering)
  ComputeTopoAndSubtree(points_, num_sinks);

  return !subtree_sizes_.empty();
}

// ===========================================================================
// BuildSteinerTree — Prim MST then greedy Steiner-point rewiring
// ===========================================================================

void SteinerField::BuildSteinerTree(const std::vector<SPoint> &pins,
                                    int /*iter*/,
                                    const SteinerParams &/*params*/,
                                    const SteinerFieldManager * /*manager*/) {
  const int n = static_cast<int>(pins.size());
  points_ = pins;
  edges_.clear();

  if (n <= 1) return;

  // --- Special case: 2 pins => just connect directly ---
  if (n == 2) {
    points_[1].parent = 0;
    edges_.push_back({0, 1});
    return;
  }

  // --- Special case: 3 pins => FLUTE3-style optimal Steiner ---
  if (n == 3) {
    // Optimal: add a Steiner point at the median of coordinates
    int mx = std::max(std::min(pins[0].x, std::max(pins[1].x, pins[2].x)),
                      std::min(std::max(pins[0].x, pins[1].x), pins[2].x));
    int my = std::max(std::min(pins[0].y, std::max(pins[1].y, pins[2].y)),
                      std::min(std::max(pins[0].y, pins[1].y), pins[2].y));
    // Check if Steiner point coincides with any pin
    bool coincides = false;
    for (int i = 0; i < 3; ++i) {
      if (pins[i].x == mx && pins[i].y == my) {
        coincides = true;
        break;
      }
    }
    if (!coincides) {
      SPoint sp = {mx, my, true, -1};
      int sp_idx = static_cast<int>(points_.size());
      points_.push_back(sp);
      // Connect all 3 pins to Steiner point
      for (int i = 0; i < 3; ++i) {
        points_[i].parent = sp_idx;
        edges_.push_back({sp_idx, i});
      }
      return;
    }
    // Falls through to MST if Steiner point = existing pin
  }

  // --- General case: Prim MST ---
  std::vector<bool> in_tree(n, false);
  std::vector<int> min_edge_to(n, -1);
  std::vector<int> min_dist(n, std::numeric_limits<int>::max());

  in_tree[0] = true;
  for (int j = 1; j < n; ++j) {
    min_dist[j] = std::abs(pins[0].x - pins[j].x) +
                  std::abs(pins[0].y - pins[j].y);
    min_edge_to[j] = 0;
  }

  for (int added = 1; added < n; ++added) {
    // Find closest un-added pin
    int best = -1;
    int best_dist = std::numeric_limits<int>::max();
    for (int j = 0; j < n; ++j) {
      if (!in_tree[j] && min_dist[j] < best_dist) {
        best_dist = min_dist[j];
        best = j;
      }
    }
    if (best < 0) break;

    in_tree[best] = true;
    points_[best].parent = min_edge_to[best];
    edges_.push_back({min_edge_to[best], best});

    // Update distances
    for (int j = 0; j < n; ++j) {
      if (!in_tree[j]) {
        int d = std::abs(pins[best].x - pins[j].x) +
                std::abs(pins[best].y - pins[j].y);
        if (d < min_dist[j]) {
          min_dist[j] = d;
          min_edge_to[j] = best;
        }
      }
    }
  }

  // --- Greedy Steiner rewiring ---
  // For each L-shaped MST edge, try adding a rectilinear Steiner point
  // at the corner to reduce total wirelength.
  const int orig_edges = static_cast<int>(edges_.size());
  for (int e = 0; e < orig_edges; ++e) {
    auto [ei, ej] = edges_[e];
    const auto &pi = points_[ei];
    const auto &pj = points_[ej];

    // Skip if already axis-aligned
    if (pi.x == pj.x || pi.y == pj.y) continue;

    // Two candidate Steiner points: (pi.x, pj.y) and (pj.x, pi.y)
    // Pick the one farther from other tree edges (to spread routing)
    int cx1 = pi.x, cy1 = pj.y;
    int cx2 = pj.x, cy2 = pi.y;

    // Simple heuristic: choose the corner that's closer to the midpoint
    // of the bounding box of all pins (centroid preference)
    float mid_x = 0, mid_y = 0;
    for (const auto &p : points_) {
      mid_x += p.x;
      mid_y += p.y;
    }
    mid_x /= static_cast<float>(points_.size());
    mid_y /= static_cast<float>(points_.size());

    float d1 = std::abs(static_cast<float>(cx1) - mid_x) +
               std::abs(static_cast<float>(cy1) - mid_y);
    float d2 = std::abs(static_cast<float>(cx2) - mid_x) +
               std::abs(static_cast<float>(cy2) - mid_y);

    int sx = (d1 <= d2) ? cx1 : cx2;
    int sy = (d1 <= d2) ? cy1 : cy2;

    // Don't add if it coincides with an existing point
    bool dup = false;
    for (const auto &p : points_) {
      if (p.x == sx && p.y == sy) { dup = true; break; }
    }
    if (dup) continue;

    // Replace edge (ei→ej) with (ei→sp) + (sp→ej)
    int sp_idx = static_cast<int>(points_.size());
    SPoint sp = {sx, sy, true, ei};
    points_.push_back(sp);

    // Update: remove old edge, add two new ones
    edges_[e] = {ei, sp_idx};
    points_[ej].parent = sp_idx;
    edges_.push_back({sp_idx, ej});
  }
}

// ===========================================================================
// ComputeTopoAndSubtree — BFS for topo distances & subtree sizes
// ===========================================================================

void SteinerField::ComputeTopoAndSubtree(const std::vector<SPoint> &pts,
                                          int num_sinks) {
  const int n = static_cast<int>(pts.size());
  topo_distances_.assign(num_sinks + 1, 0.0f);
  subtree_sizes_.assign(num_sinks + 1, 1);

  if (n <= 1) return;

  // Build adjacency from parent pointers
  std::vector<std::vector<int>> children(n);
  for (int i = 1; i < n; ++i) {
    int p = pts[i].parent;
    if (p >= 0 && p < n) {
      children[p].push_back(i);
    }
  }

  // BFS from root (index 0) for topo distances
  std::vector<float> dist(n, 0.0f);
  std::queue<int> bfs;
  bfs.push(0);
  while (!bfs.empty()) {
    int u = bfs.front();
    bfs.pop();
    for (int c : children[u]) {
      dist[c] = dist[u] + static_cast<float>(
          std::abs(pts[u].x - pts[c].x) + std::abs(pts[u].y - pts[c].y));
      bfs.push(c);
    }
  }

  // Copy topo distances for sinks (indices 1..num_sinks)
  for (int i = 0; i <= num_sinks && i < n; ++i) {
    topo_distances_[i] = dist[i];
  }

  // Reverse-BFS for subtree sizes (post-order)
  std::vector<int> order;
  order.reserve(n);
  std::queue<int> q;
  q.push(0);
  while (!q.empty()) {
    int u = q.front();
    q.pop();
    order.push_back(u);
    for (int c : children[u]) q.push(c);
  }

  std::vector<int> sub(n, 1);
  for (int i = static_cast<int>(order.size()) - 1; i >= 0; --i) {
    int u = order[i];
    for (int c : children[u]) {
      sub[u] += sub[c];
    }
  }

  for (int i = 0; i <= num_sinks && i < n; ++i) {
    subtree_sizes_[i] = sub[i];
  }
}

// ===========================================================================
// DrawCorridor — rasterize one Steiner edge into dual H/V fields
// ===========================================================================

void SteinerField::DrawCorridor(int x0, int y0, int x1, int y1,
                                float sigma, float weight,
                                const SteinerFieldManager *manager,
                                float hist_damp) {
  if (sigma < 0.5f) return;

  const float radius = sigma * 3.0f;   // 3-sigma cutoff
  const float radius_sq = radius * radius;
  const int r_int = static_cast<int>(std::ceil(radius));

  // Determine segment orientation: write only to the relevant field
  // Horizontal segments write to field_h_, vertical to field_v_
  const int dx = std::abs(x1 - x0);
  const int dy = std::abs(y1 - y0);
  const bool write_h = (dx >= dy);  // mostly horizontal or diagonal
  const bool write_v = (dy >= dx);  // mostly vertical or diagonal

  // Bounding box of affected region
  const int bx0 = std::max(0, std::min(x0, x1) - r_int);
  const int by0 = std::max(0, std::min(y0, y1) - r_int);
  const int bx1 = std::min(width_  - 1, std::max(x0, x1) + r_int);
  const int by1 = std::min(height_ - 1, std::max(y0, y1) + r_int);

  const float field_cap = 10.0f;
  const uint16_t uint16_cap = static_cast<uint16_t>(
      std::min(field_cap * FIELD_SCALE, 65535.0f));

  for (int px = bx0; px <= bx1; ++px) {
    for (int py = by0; py <= by1; ++py) {
      const float dist_sq = PointToSegDistSq(px, py, x0, y0, x1, y1);
      float val = DecayKernel(dist_sq, radius_sq) * weight;

      if (val < 0.01f) continue;

      // History-based congestion repulsion (reduce field near congested areas)
      if (manager != nullptr) {
        float hist_h = manager->GetHistoryValue(px, py, true);
        float hist_v = manager->GetHistoryValue(px, py, false);
        float hist_avg = (hist_h + hist_v) * 0.5f;
        if (hist_avg > 0.01f) {
          val *= std::max(0.1f, 1.0f - hist_damp * hist_avg);
        }
      }

      // Quantize and accumulate into only the relevant field direction
      const int idx = px * height_ + py;
      const uint16_t qval = static_cast<uint16_t>(
          std::min(val * FIELD_SCALE, 65535.0f));

      if (write_h) {
        uint32_t new_h = static_cast<uint32_t>(field_h_[idx]) + qval;
        field_h_[idx] = static_cast<uint16_t>(
            std::min(new_h, static_cast<uint32_t>(uint16_cap)));
      }
      if (write_v) {
        uint32_t new_v = static_cast<uint32_t>(field_v_[idx]) + qval;
        field_v_[idx] = static_cast<uint16_t>(
            std::min(new_v, static_cast<uint32_t>(uint16_cap)));
      }
    }
  }
}

// ===========================================================================
// GetDiscount — A* hot path: read field, compute δ
// ===========================================================================

float SteinerField::GetDiscount(int x, int y, int16_t intent_code,
                                const SteinerParams &params) const {
  if (!active_) return 1.0f;
  if (x < 0 || x >= width_ || y < 0 || y >= height_) return 1.0f;

  const int idx = x * height_ + y;
  uint16_t raw_val = 0;

  if (IsHorizontalIntent(intent_code)) {
    raw_val = field_h_[idx];
  } else if (IsVerticalIntent(intent_code)) {
    raw_val = field_v_[idx];
  } else {
    // For non-directional nodes (INODE, PINFEED, etc.), take max
    raw_val = std::max(field_h_[idx], field_v_[idx]);
  }

  if (raw_val == 0) return 1.0f;

  const float potential = static_cast<float>(raw_val) * INV_FIELD_SCALE;
  if (potential < 0.01f) return 1.0f;

  // δ = max(min_discount, 1 / (1 + weight * φ))
  const float discount = 1.0f / (1.0f + params.pred_weight * potential);
  return std::max(params.min_discount, discount);
}
