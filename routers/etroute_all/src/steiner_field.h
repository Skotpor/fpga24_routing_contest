#pragma once
// ============================================================================
// SteinerField — GlobalVision-style Steiner Potential Field for ETRoute_merge
//
// Adapted from the VPR9/GlobalVision SteinerFieldManager + ConnectionRouter
// field logic.  The key idea:
//   1. Build a Steiner tree (Prim MST + greedy rewiring) from the net's
//      source + sink coordinates.
//   2. Rasterize dual H/V potential fields around each Steiner edge.
//   3. During A*, look up field value at each expanded node's (x,y) and
//      compute a discount factor δ = max(min_discount, 1/(1 + weight·φ))
//      that is multiplied into the congestion cost component.
//
// Design choices for ETRoute_merge integration:
//   • Fields are per-net (built once before routing the net's connections),
//     reused across all connections of the same net.
//   • Coordinates come from NodeMeta::end_x / end_y.
//   • H/V selection uses RwRouteIntentKind (NODE_HLONG → H, NODE_VLONG → V, …).
//   • RUDY map is optional (iteration-level global congestion).
//   • History tracking uses per-node hist from nrs_[node].hist.
//
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "route_node_types.h"

// ---------------------------------------------------------------------------
// SteinerParams — tuneable knobs (CLI / config-file overrideable)
// ---------------------------------------------------------------------------
struct SteinerParams {
  // Field construction
  float sigma            = 2.0f;   // corridor half-width (tiles)
  float edge_weight      = 3.0f;   // base corridor intensity
  float weight_scale     = 1.5f;   // subtree density boost factor
  float field_cap        = 10.0f;  // max raw field value (before quantisation)

  // Discount in A*
  float pred_weight      = 0.10f;  // ω  in δ = max(min_d, 1/(1+ω·φ))
  float min_discount     = 0.80f;  // δ_min
  float cong_penalty     = 0.50f;  // congestion penalty scaling

  // Iteration-level decay
  float field_iter_decay = 0.20f;  // multiplier on sigma per iteration
  float cost_iter_decay  = 0.10f;  // multiplier on pred_weight per iteration
  float hist_cong_damp   = 0.50f;  // damping factor for history congestion
  float hist_sigma_scale = 0.30f;  // history influence on sigma

  // Net filters
  int   max_sinks        = 20;     // skip GV for nets with more sinks
  int   min_sinks        = 5;      // skip GV for tiny nets (< 5 sinks)
  int   max_active_iter  = 5;      // disable GV after this iteration (0=always)
  float crit_thresh_high = 0.95f;  // skip timing-critical sinks (crit > this)
};

// ---------------------------------------------------------------------------
// SteinerFieldManager — iteration-level congestion history for corridors
// ---------------------------------------------------------------------------
class SteinerFieldManager {
public:
  void Init(int width, int height) {
    width_  = width;
    height_ = height;
    history_map_h_.assign(static_cast<size_t>(width) * height, 0.0f);
    history_map_v_.assign(static_cast<size_t>(width) * height, 0.0f);
  }

  void DecayHistory(float factor = 0.9f) {
    for (auto &v : history_map_h_) v *= factor;
    for (auto &v : history_map_v_) v *= factor;
  }

  void AddCongestion(int x, int y, float overuse, bool is_horizontal) {
    if (x < 0 || x >= width_ || y < 0 || y >= height_) return;
    const int idx = x * height_ + y;
    if (is_horizontal)
      history_map_h_[idx] += overuse;
    else
      history_map_v_[idx] += overuse;
  }

  float GetHistoryValue(int x, int y, bool is_horizontal) const {
    if (x < 0 || x >= width_ || y < 0 || y >= height_) return 0.0f;
    const int idx = x * height_ + y;
    return is_horizontal ? history_map_h_[idx] : history_map_v_[idx];
  }

  void Clear() {
    std::fill(history_map_h_.begin(), history_map_h_.end(), 0.0f);
    std::fill(history_map_v_.begin(), history_map_v_.end(), 0.0f);
  }

  int Width()  const { return width_; }
  int Height() const { return height_; }
  bool Ready() const { return width_ > 0 && height_ > 0; }

private:
  int width_  = 0;
  int height_ = 0;
  std::vector<float> history_map_h_;
  std::vector<float> history_map_v_;
};

// ---------------------------------------------------------------------------
// SteinerField — per-net dual H/V potential field
// ---------------------------------------------------------------------------
class SteinerField {
public:
  static constexpr float FIELD_SCALE     = 1000.0f;
  static constexpr float INV_FIELD_SCALE = 0.001f;

  SteinerField() = default;

  // -----------------------------------------------------------------------
  // Setup / Reset
  // -----------------------------------------------------------------------
  void Resize(int width, int height) {
    width_  = width;
    height_ = height;
    const size_t sz = static_cast<size_t>(width) * height;
    field_h_.assign(sz, 0);
    field_v_.assign(sz, 0);
  }

  void Clear() {
    std::memset(field_h_.data(), 0, field_h_.size() * sizeof(uint16_t));
    std::memset(field_v_.data(), 0, field_v_.size() * sizeof(uint16_t));
  }

  bool Empty() const { return field_h_.empty(); }
  int  Width()  const { return width_; }
  int  Height() const { return height_; }

  // -----------------------------------------------------------------------
  // Build the Steiner field for a net
  //
  // source_x/y : net driver coordinate
  // sink_xs/ys : sink coordinates (parallel arrays, length = num_sinks)
  // num_sinks  : number of sinks
  // iter       : current PathFinder iteration (for decay)
  // params     : tuning knobs
  // manager    : optional iteration-level history (may be nullptr)
  // -----------------------------------------------------------------------
  void Build(int source_x, int source_y,
             const int *sink_xs, const int *sink_ys,
             int num_sinks,
             int iter,
             const SteinerParams &params,
             const SteinerFieldManager *manager);

  // -----------------------------------------------------------------------
  // Build Steiner tree ONLY (no field rasterization) — for sink reordering
  //
  // After calling this, use SubtreeSizes() and TopoDistances() to get
  // priority ordering for connections. Much cheaper than full Build().
  // Returns true if tree was successfully built.
  // -----------------------------------------------------------------------
  bool BuildTreeOnly(int source_x, int source_y,
                     const int *sink_xs, const int *sink_ys,
                     int num_sinks,
                     const SteinerParams &params);

  // -----------------------------------------------------------------------
  // Query field value for a node in A* (HOT PATH — keep minimal)
  //
  // Returns the discount factor in [min_discount, 1.0].
  // intent_code is the RwRouteIntentKind cast to int16_t (from NodeMeta).
  // -----------------------------------------------------------------------
  float GetDiscount(int x, int y, int16_t intent_code,
                    const SteinerParams &params) const;

  // Whether the field has any non-zero content (skip query if not).
  bool Active() const { return active_; }

  // Access topo distances / subtree sizes for sink reordering
  const std::vector<float>& TopoDistances()  const { return topo_distances_; }
  const std::vector<int>&   SubtreeSizes()   const { return subtree_sizes_; }

  // Intent classification — public so RouteAllNets can use for congestion history
  static bool IsHorizontalIntent(int16_t intent_code);
  static bool IsVerticalIntent(int16_t intent_code);

private:
  // Steiner tree node for construction
  struct SPoint {
    int x, y;
    bool is_steiner = false;   // true = added Steiner point
    int  parent     = -1;
  };

  // Internal helpers
  void BuildSteinerTree(const std::vector<SPoint> &pins, int iter,
                        const SteinerParams &params,
                        const SteinerFieldManager *manager);
  void DrawCorridor(int x0, int y0, int x1, int y1,
                    float sigma, float weight,
                    const SteinerFieldManager *manager,
                    float hist_damp);
  void ComputeTopoAndSubtree(const std::vector<SPoint> &pins, int num_sinks);

  int width_  = 0;
  int height_ = 0;
  bool active_ = false;

  std::vector<uint16_t> field_h_;
  std::vector<uint16_t> field_v_;

  // Steiner tree edges (pairs of point indices)
  std::vector<std::pair<int,int>> edges_;
  // All points: pins[0]=source, pins[1..num_sinks]=sinks, then Steiner points
  std::vector<SPoint> points_;

  // Per-sink metrics for reordering
  std::vector<float> topo_distances_;
  std::vector<int>   subtree_sizes_;
};
