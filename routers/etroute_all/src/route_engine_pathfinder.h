#pragma once

#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "pathfinder_common.h"
#include "device_index.h"
#include "route_node_types.h"
#include "rwgraph_reader.h"
#include "steiner_field.h"
#include "topo_embedding.h"

struct ConnKey
{
  std::uint32_t net_index = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t stub_index = std::numeric_limits<std::uint32_t>::max();
};

struct PathfinderConfig
{
  std::uint32_t max_iters = 100; // RWRoute default: 100
  double initial_pres_fac = 0.5;
  double pres_mult = 2.0;
  double max_pres_fac = 1e6;
  double hist_fac = 1.0;
  std::uint32_t max_explore_nodes = 0; // 0 = unlimited
  std::uint32_t progress_every = 5000;
  std::uint32_t seed = 0;
  bool sort_connections = true;
  bool use_bbox = true;
  int bbox_margin = 15;
  int bbox_ext_x = 3;
  int bbox_ext_y = 15;
  double bias_weight = 1.0;
  double wirelength_weight = 0.8;
  double share_exponent = 2.0; // RWRoute default: shareExponent = 2
  double hop_penalty = 0.0;    // per-node traversal penalty (favors fewer hops / long wires)
  bool debug_first_fail = false;
  bool filter_inaccessible = true;
  bool filter_tile_types = true;
  bool allow_intf_tiles = true;
  bool use_uturn_nodes = false; // RWRoute default: false
  bool endpoint_fallback = false;
  bool filter_local_access = true;
  bool lut_pin_swap = true;
  bool lut_routethru = false;
  bool allow_special_wires = true;
  bool fix_bounding_box = true;
  bool lazy_graph = true; // RWRoute-style lazy expansion
  // Weighted A* heuristic (astar_fac > 1 makes search greedier in early iters)
  double astar_fac = 1.0;       // heuristic inflation factor (1.0=standard A*)
  double astar_fac_decay = 0.0; // reduce astar_fac by this amount per iteration
  // Dynamic Bounding Box (DBB) - tightens bbox per expansion
  bool dbb_enabled = true;
  int dbb_margin_x = 3;        // base X margin around current→target rect
  int dbb_margin_y = 5;        // base Y margin around current→target rect
  int dbb_relax_per_iter = 1;  // margin relaxation per iteration
  int dbb_max_active_iter = 8; // disable DBB after this iter (0=always active)
  int dbb_fanout_limit = 64;   // disable DBB for high-fanout (>limit) connections
  // GlobalVision — Steiner Potential Field guidance
  bool gv_enabled = false;
  float gv_sigma = 3.0f;
  float gv_edge_weight = 2.0f;
  float gv_pred_weight = 0.08f;
  float gv_min_discount = 0.85f;
  int gv_max_sinks = 30;
  int gv_min_sinks = 3;
  int gv_max_active_iter = 4;
  float gv_field_iter_decay = 0.25f;
  float gv_cong_penalty = 0.50f;
  int gv_fanout_limit = 128;     // skip GV for very high-fanout nets
  int gv_build_budget = 999999;  // max nets to reorder (effectively unlimited)
  int gv_rollback_iter = 8;      // check convergence stall at this iteration (0=disabled)
  double gv_rollback_tol = 0.50; // rollback if overused > predicted*(1+tol)
  // Phased DBB/GV adaptive strategy
  float gv_probe_threshold = 0.50f; // convergence rate (overused_2/overused_1) above which GV activates
  float gv_bail_ratio = 0.80f;      // bail from GV if overused(t)/overused(t-1) > this
  bool gv_skip_probe = false;       // skip 2-iter probe, enable GV from iter 1
  // Tail stall detector: when overused is low but stuck, kill all guidance
  int tail_stall_threshold = 10;     // overused count considered "tail" phase
  int tail_stall_patience = 3;       // consecutive non-improving iters before emergency mode
  float tail_hist_decay = 0.1f;      // decay factor for hist when entering emergency (0=disable)
  int tail_hist_decay_interval = 10; // re-apply decay every N iters if still stuck
  // Timing-driven routing (default: disabled)
  bool timing_driven = false;
  // Topo embedding filter
  std::string topo_emb_path;                      // path to binary embedding file
  float topo_lambda = 0.3f;                       // direction score weight
  float topo_threshold = -0.40f;                  // soft-mode hard floor (prune only extreme)
  float topo_hard_threshold = -0.50f;             // hard-mode direction threshold (align < thresh → prune)
  float topo_penalty_weight = 0.15f;              // soft penalty weight for A* cost
  int topo_max_active_iter = 15;                  // disable after this iter
  int topo_small_design_conns = 10000;            // designs below this use hard-mode throughout
  int topo_corridor_max_iter = 0;                 // corridor filter active in iters 1..N (0=disabled)
  const DeviceIndex *topo_device_index = nullptr; // legacy (v3 embeds tile map)
  // HUS (Hybrid Updating Strategy) - RWRoute defaults
  bool hus_enabled = false;
  double hus_alpha = 1.1;                       // pres_mult when HUS activated
  double hus_beta = 2.0;                        // hist_fac when HUS activated
  double hus_initial_congested_threshold = 0.5; // overused_ratio threshold
  double hus_activate_threshold = 0.4;          // routed_ratio threshold
  std::string rw_hints_path;
  std::string rwgraph_path;
  std::string rwgraph_conns_path;
  std::string rwgraph_mask_path;
  std::string route_out_path;
  std::string conn_filter_path;
  std::string dump_conns_path;
  std::string dump_nodes_path;
  std::uint32_t dump_max_lines = 0;
};

struct PathfinderStats
{
  std::uint32_t iters = 0;
  std::uint32_t total_conns = 0;
  std::uint32_t search_ok = 0;
  std::uint32_t search_fail = 0;
  std::uint32_t commit_ok = 0;
  std::uint32_t commit_fail = 0;
  std::uint32_t writeback_ok = 0;
  std::uint32_t writeback_fail = 0;
  std::uint32_t overused_nodes = 0;
  double sec = 0.0;
};

enum class PathfinderFailReason
{
  NO_ENDPOINT,
  NO_PATH,
  OVER_BUDGET,
  INTERNAL,
};

enum class LocalSinkType
{
  NONE,
  EXCLUSIVE_EAST,
  EXCLUSIVE_WEST,
  EXCLUSIVE_BOTH,
};

class RouteEnginePathfinder
{
public:
  RouteEnginePathfinder();

  void SetConfig(const PathfinderConfig &config)
  {
    config_ = config;
    if (!config_.lazy_graph)
    {
      std::cout << "[route] WARNING lazy_graph disabled; forcing enabled\n";
      config_.lazy_graph = true;
    }
    if (config_.timing_driven)
    {
      std::cout << "[route] WARNING timing-driven not supported; forcing disabled\n";
      config_.timing_driven = false;
    }
  }
  void SetStopFlag(const std::atomic<bool> *stop_flag) { stop_flag_ = stop_flag; }
  bool LoadRwGraph(const std::string &path, std::string *err);
  bool LoadRwGraphConnsIfNeeded();

  bool RouteAllNets(PathfinderStats *out_stats);
  bool ComputeTotalWirelength(std::uint64_t *out_total_wirelength,
                              std::uint64_t *out_total_nodes,
                              std::uint64_t *out_total_nets) const;

  // Compute per-net wirelength and report critical path proxy metrics.
  // Returns max single-net wirelength and top-N net details.
  bool ComputeNetWirelengths(std::uint64_t *out_max_net_wl,
                             std::uint64_t *out_max_conn_wl,
                             std::string *out_max_net_name,
                             std::string *out_max_conn_net_name) const;

  // Post-route legality validation: rebuilt occupancy check, path connectivity,
  // source/target verification. Returns true if solution is legal.
  bool ValidateRoutingSolution(bool verbose = true) const;

private:
  void BuildTileNameRank();

  struct BBox
  {
    bool valid = false;
    int minx = 0;
    int miny = 0;
    int maxx = 0;
    int maxy = 0;
  };

  struct NetGeom
  {
    bool ok = false;
    int x_min = 0;
    int x_max = 0;
    int y_min = 0;
    int y_max = 0;
    double x_center = 0.0;
    double y_center = 0.0;
    double double_hpwl = 0.0;
    double inv_double_hpwl = 0.0;
  };

  struct RwGraphConnInfo
  {
    int conn_id = -1;
    int net_id = -1;
    int net_conn_count = 0;
    std::uint32_t source_node = kInvalidNodeId;
    std::uint32_t sink_node = kInvalidNodeId;
    std::vector<std::uint32_t> alt_sink_nodes;
    bool bbox_valid = false;
    int bbox_xmin = 0;
    int bbox_xmax = 0;
    int bbox_ymin = 0;
    int bbox_ymax = 0;
    int sink_type = -1;
    int sink_intent = -1;
  };

  struct RwGraphNetGeom
  {
    bool ok = false;
    bool bbox_ok = false;
    int x_min = 0;
    int x_max = 0;
    int y_min = 0;
    int y_max = 0;
    double x_center = 0.0;
    double y_center = 0.0;
    double double_hpwl = 0.0;
    double inv_double_hpwl = 0.0;
  };
  struct FixedScanStats
  {
    std::uint64_t preserved_pips = 0;
    std::uint64_t preserved_edges = 0;
    std::uint64_t preserved_edge_conflicts = 0;
    std::uint64_t blocked_nodes = 0;
    std::uint64_t blocked_node_conflicts = 0;
    std::uint64_t lookup_miss = 0;
  };

  struct IterFilterStats
  {
    std::uint64_t edges_total = 0;
    std::uint64_t edges_filtered = 0;
    std::uint64_t next_invalid = 0;
    std::uint64_t next_oob = 0;
    std::uint64_t visited = 0;
    std::uint64_t bbox = 0;
    std::uint64_t blocked = 0;
    std::uint64_t pinfeed_conn = 0;
    std::uint64_t exclusive_sink = 0;
    std::uint64_t exclusive_sink_allowlist = 0;
    std::uint64_t local_access = 0;
    std::uint64_t laguna_pinfeed = 0;
    std::uint64_t same_net_reuse = 0;
    std::uint64_t bbox_missing_end = 0;
    std::uint64_t rwgraph = 0;

    void Reset() { *this = IterFilterStats(); }
  };

  struct RoutedConn
  {
    ConnKey key;
    std::string net_name;
    std::uint32_t fanout = 0;
    std::uint16_t hpwl = 0;
    std::uint32_t source_node = kInvalidNodeId;
    std::uint32_t alt_source_node = kInvalidNodeId;
    std::uint32_t target_node = kInvalidNodeId;
    struct AltTargetPin
    {
      char letter = 0;
      std::uint8_t index = 0;
    };
    std::vector<std::uint32_t> alt_target_nodes;
    std::vector<AltTargetPin> alt_target_pins;
    std::vector<std::uint32_t> node_path;
    BBox bbox;
    bool is_fixed = false;
    bool is_direct = false;
    bool abandoned = false;
    bool source_fallback_used = false;
    bool last_failed = false;
    bool endpoint_ok = false;
    bool prefilled_exclusive_sink = false;
    std::uint32_t selected_target_node = kInvalidNodeId;
    AltTargetPin selected_target_pin;
    bool selected_target_is_alt = false;
    bool sink_coords_valid = false;
    bool source_bbox_valid = false;
    bool target_bbox_valid = false;
    bool sink_name_valid = false;
    bool is_cross_slr = false;
    PathfinderFailReason last_reason = PathfinderFailReason::INTERNAL;
    LocalSinkType sink_type = LocalSinkType::NONE;
    int sink_x = 0;
    int sink_y = 0;
    int source_bbox_x = 0;
    int source_bbox_y = 0;
    int target_bbox_x = 0;
    int target_bbox_y = 0;
    int sink_name_x = 0;
    int sink_name_y = 0;
    std::vector<int> alt_target_bbox_x;
    std::vector<int> alt_target_bbox_y;
    std::vector<std::uint8_t> alt_target_bbox_valid;
    std::uint32_t last_expansions = 0;
    std::uint32_t last_pops = 0;
    std::uint32_t last_pushes = 0;
    std::uint32_t last_cap = 0;
    // Timing-driven routing support
    float criticality = 0.0f; // 0.0 = not critical, 1.0 = most critical
  };

  bool BuildConnList();
  bool BuildConnListFromRwGraphConns();
  void ReserveVersalCtrlUphillNodes();
  void ReserveFixedStorage(std::size_t node_count);
  bool InitFixedResources(FixedScanStats *out_stats, std::string *out_reason);
  bool RouteOneConnection(RoutedConn *conn,
                          double pres_fac_runtime,
                          PathfinderFailReason *reason,
                          std::uint32_t *expansions,
                          std::uint32_t *pop_count,
                          std::uint32_t *push_count);
  bool RunAStar(const RoutedConn &conn,
                double pres_fac_runtime,
                std::uint32_t explore_cap,
                std::vector<std::uint32_t> *out_node_path,
                PathfinderFailReason *reason,
                std::uint32_t *expansions,
                std::uint32_t *pop_count,
                std::uint32_t *push_count);
  std::uint16_t Capacity(std::uint32_t node_id) const;
  inline bool IsRoutingEdge(std::uint32_t to_node_id,
                            const char **reason = nullptr) const
  {
    if (to_node_id == kInvalidNodeId)
    {
      if (reason)
      {
        *reason = "invalid_node";
      }
      return false;
    }
    if (!node_edge_allowed_bits_.empty())
    {
      if (to_node_id >= node_edge_block_reason_.size())
      {
        if (reason)
        {
          *reason = "node_oob";
        }
        return false;
      }
      const std::size_t word = static_cast<std::size_t>(to_node_id >> 6);
      if (word >= node_edge_allowed_bits_.size())
      {
        if (reason)
        {
          *reason = "node_oob";
        }
        return false;
      }
      const std::uint64_t mask =
          (1ULL << (to_node_id & 63));
      if ((node_edge_allowed_bits_[word] & mask) == 0)
      {
        if (reason)
        {
          const std::uint8_t block_reason =
              (to_node_id < node_edge_block_reason_.size())
                  ? node_edge_block_reason_[to_node_id]
                  : 0;
          switch (block_reason)
          {
          case 1:
            *reason = "tile_filter";
            break;
          case 3:
            *reason = "uturn_filter";
            break;
          case 4:
            *reason = "inaccessible";
            break;
          case 5:
            *reason = "rwgraph";
            break;
          default:
            *reason = "node_edge_allowed";
            break;
          }
        }
        return false;
      }
    }
    if (reason)
    {
      *reason = "ok";
    }
    return true;
  }
  bool IsInaccessibleNode(std::uint32_t node_id) const;
  bool IsCtrlSinkNode(std::uint32_t node_id) const;
  bool IsExclusiveSinkNode(std::uint32_t node_id) const;
  bool AllowLocalAccess(const RoutedConn &conn, std::uint32_t node_id) const;
  bool AllowLocalAccessImpl(const RoutedConn &conn,
                            std::uint32_t node_id,
                            bool filter_enabled) const;
  bool AllowLocalAccessWithNodeInfo(const RoutedConn &conn,
                                    std::uint32_t node_id,
                                    const RwRouteNodeInfo &child,
                                    const RwRouteNodeInfo &sink,
                                    bool filter_enabled) const;
  bool AllowExclusiveSinkAccess(const RoutedConn &conn,
                                std::uint32_t node_id) const;
  bool IsConnTargetNode(const RoutedConn &conn,
                        std::uint32_t node_id) const;
  bool PathTouchesOveruse(const RoutedConn &conn,
                          const std::vector<std::uint32_t> &overused_stamp,
                          std::uint32_t stamp_value) const;
  std::uint16_t CountConnectionsOfUser(std::uint32_t node_id,
                                       std::uint32_t net_index) const;
  void IncUser(std::uint32_t node_id, std::uint32_t net_index);
  void DecUser(std::uint32_t node_id, std::uint32_t net_index);
  void DebugFirstFail(const RoutedConn &conn);
  bool GetNodeTileXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  bool GetNodeNameXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  bool GetRwNodeTileXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  bool GetRwNodeEndXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  bool GetRwNodeTileNameIdx(std::uint32_t node_id, int *out_idx) const;
  bool GetNodeIntNameXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  bool GetNodeEndNameXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  bool GetNodeBBoxXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  bool GetNodeBeginXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  void DumpBBoxCompare(const RoutedConn &conn,
                       const std::string &path) const;
  bool ComputeBBox(std::uint32_t source_node,
                   std::uint32_t target_node,
                   int margin,
                   BBox *out_bbox) const;
  bool ComputeConnBBox(RoutedConn *conn) const;
  bool AllowNode(std::uint32_t node_id, const BBox &bbox) const;
  double Heuristic(std::uint32_t node_id,
                   std::uint32_t target_node_id,
                   const BBox &bbox) const;
  double HeuristicToTargets(const RoutedConn &conn,
                            std::uint32_t node_id,
                            const BBox &bbox) const;
  bool GetNodeEndXY(std::uint32_t node_id, int *out_x, int *out_y) const;
  void ExpandConnBBoxForPath(RoutedConn *conn,
                             const std::vector<std::uint32_t> &node_path) const;
  void BuildNodeEdgeAllowed();
  void BuildNodeNameCache();
  void BuildNodeIntNameCache();
  void BuildNodeSlrCache();
  void BuildNodeMetaCache();
  void UpdateNodeMetaType(std::uint32_t node_id, RwRouteNodeType type);
  RwRouteNodeInfo GetNodeInfo(std::uint32_t node_id) const;
  RwRouteNodeType GetNodeType(std::uint32_t node_id) const;
  LocalType GetLocalType(std::uint32_t node_id) const;
  void ForceNodeType(std::uint32_t node_id, RwRouteNodeType type);
  void TouchNode(std::uint32_t node_id);
  void LoadExclusiveSinkAllowlist();
  bool LoadRwHintsIfNeeded();
  bool LoadRwHintsFile(const std::string &path, std::string *error);
  bool LoadRwGraphMaskIfNeeded();
  bool LoadRwGraphMaskFile(const std::string &path, std::string *error);
  bool LoadRwGraphConnsFile(const std::string &path, std::string *error);
  bool BuildRwTileWireIndex();
  std::uint32_t LookupRwTileWireNode(const std::string &tile_name,
                                     int wire_index) const;
  int GetSlrIdForY(int y) const;
  int ComputeLagunaDetourX(int child_x, int sink_x) const;
  void DumpConnections() const;
  void DumpNodes() const;
  void DumpNodeUsers() const;
  void DumpNodeConnections() const;
  void DumpAltSinkChoices() const;
  void DumpLocalTileUsage(const std::string &nodes_path) const;
  bool WriteRouteOut(const std::string &path,
                     std::uint32_t *out_ok,
                     std::uint32_t *out_fail) const;

  PathfinderConfig config_;
  const std::atomic<bool> *stop_flag_ = nullptr;

  // Per-node routing state: AoS layout for cache-line efficiency.
  // All per-node data accessed in the A* hot loop is packed into one struct.
  struct alignas(32) NodeRouteState
  {
    std::uint32_t stamp = 0;            // 4   offset 0
    float best_g = 0.0f;                // 4   offset 4
    float best_f = 0.0f;                // 4   offset 8
    std::uint32_t prev_node = 0;        // 4   offset 12
    std::uint32_t same_cache_stamp = 0; // 4   offset 16
    float hist = 0.0f;                  // 4   offset 20
    std::uint16_t occ = 0;              // 2   offset 24
    std::uint16_t same_cache_value = 0; // 2   offset 26
    std::uint8_t blocked = 0;           // 1   offset 28
    std::uint8_t pad_[3] = {};          // 3   → total 32 bytes
  };
  static_assert(sizeof(NodeRouteState) == 32, "NodeRouteState should be 32 bytes");

  UserCountMap user_counts_;
  std::vector<std::uint32_t> blocked_node_owner_;
  bool cache_same_enabled_ = false;
  std::uint32_t same_cache_run_stamp_ = 1;
  std::vector<std::uint8_t> endpoint_nodes_;
  std::vector<std::uint8_t> sink_nodes_;
  std::vector<std::uint64_t> node_edge_allowed_bits_;
  std::vector<std::uint8_t> node_edge_block_reason_;
  std::vector<std::uint32_t> overused_stamp_;
  std::uint32_t overused_stamp_run_ = 1;

  std::uint32_t current_stamp_ = 1;

  std::vector<RoutedConn> conns_;
  std::vector<NetGeom> net_geoms_;
  bool debug_first_fail_logged_ = false;
  std::vector<int16_t> node_name_x_;
  std::vector<int16_t> node_name_y_;
  std::vector<std::uint8_t> node_name_xy_ok_;
  std::vector<int16_t> node_int_x_;
  std::vector<int16_t> node_int_y_;
  std::vector<std::uint8_t> node_int_xy_ok_;
  std::vector<int16_t> node_end_slr_;
  std::vector<int16_t> node_name_slr_;
  // RWRoute-style node metadata cache: build once, read in A* hot loop.
  // AoS layout — all fields for one node in a single cache-line-friendly struct.
  struct NodeMeta
  {
    float base_cost;            // 4   offset 0
    float delay;                // 4   offset 4
    std::int16_t end_x;         // 2   offset 8
    std::int16_t end_y;         // 2   offset 10
    std::int16_t begin_x;       // 2   offset 12
    std::int16_t begin_y;       // 2   offset 14
    std::int16_t length;        // 2   offset 16
    std::int16_t intent;        // 2   offset 18
    std::uint32_t tile_type_id; // 4   offset 20
    std::uint8_t type;          // 1   offset 24
    std::uint8_t local_type;    // 1   offset 25
    std::uint8_t flags;         // 1   offset 26
    std::uint8_t padding_;      // 1   offset 27
    std::int16_t tile_rank;     // 2   offset 28  (pre-computed for queue tiebreak)
    std::int16_t wire_index;    // 2   offset 30  (pre-computed for queue tiebreak)
                                //               → total 32 bytes
  };
  static_assert(sizeof(NodeMeta) == 32, "NodeMeta should be 32 bytes");

  // Combined per-node data: both routing state and metadata in a single 64-byte
  // cache line. This halves L3 cache misses in the A* hot loop because one
  // prefetch/load brings BOTH stamp (for visited check) and metadata (for cost
  // computation) into cache simultaneously.
  struct alignas(64) NodePair
  {
    NodeRouteState nrs;
    NodeMeta meta;
  };
  static_assert(sizeof(NodePair) == 64, "NodePair must be exactly one cache line");

  // View wrapper: provides nrs_[i] syntax backed by interleaved node_data_.
  struct NrsView
  {
    NodePair *data_ = nullptr;
    std::size_t count_ = 0;
    NodeRouteState &operator[](std::size_t i) { return data_[i].nrs; }
    const NodeRouteState &operator[](std::size_t i) const { return data_[i].nrs; }
    std::size_t size() const { return count_; }
    bool empty() const { return count_ == 0; }
    struct iterator
    {
      NodePair *p;
      NodeRouteState &operator*() { return p->nrs; }
      iterator &operator++()
      {
        ++p;
        return *this;
      }
      bool operator!=(const iterator &o) const { return p != o.p; }
    };
    iterator begin() { return {data_}; }
    iterator end() { return {data_ + count_}; }
  };

  // View wrapper: provides node_meta_[i] syntax backed by interleaved node_data_.
  struct MetaView
  {
    NodePair *data_ = nullptr;
    std::size_t count_ = 0;
    NodeMeta &operator[](std::size_t i) { return data_[i].meta; }
    const NodeMeta &operator[](std::size_t i) const { return data_[i].meta; }
    std::size_t size() const { return count_; }
    bool empty() const { return count_ == 0; }
  };

  std::vector<NodePair> node_data_; // single interleaved array
  NrsView nrs_;                     // view into node_data_[i].nrs
  MetaView node_meta_;              // view into node_data_[i].meta

  // Rebuild views after node_data_ changes size or reallocation.
  void RebuildNodeViews()
  {
    nrs_ = NrsView{node_data_.data(), node_data_.size()};
    node_meta_ = MetaView{node_data_.data(), node_data_.size()};
  }
  std::vector<int> tile_name_rank_;
  int tile_name_rank_invalid_ = -1;
  bool rwgraph_loaded_ = false;
  bool rwgraph_is_versal_ = false;
  int rwgraph_int_tile_type_ = -1;
  int rwgraph_laguna_tile_type_ = -1;
  int rwgraph_lag_lag_tile_type_ = -1;
  RWGraph rwgraph_;
  bool rwgraph_mask_loaded_ = false;
  bool rwgraph_mask_ok_ = false;
  std::string rwgraph_mask_path_;
  bool rwgraph_conns_loaded_ = false;
  bool rwgraph_conns_ok_ = false;
  std::string rwgraph_conns_path_;
  std::unordered_map<std::string, std::vector<RwGraphConnInfo>> rwgraph_conns_by_sink_;
  std::unordered_map<std::string, RwGraphNetGeom> rwgraph_net_geoms_;
  std::unordered_set<std::string> rwgraph_nets_;
  std::vector<std::uint8_t> rw_node_present_;
  std::vector<int> node_type_override_;
  std::unordered_map<std::string, std::uint32_t> rw_tilewire_to_node_;
  mutable std::uint64_t bbox_missing_end_coords_ = 0;
  mutable std::uint64_t bbox_sll_expand_ = 0;
  std::uint64_t local_access_filtered_ = 0;
  std::uint64_t same_net_reuse_ = 0;
  std::uint64_t astar_iter_expansions_ = 0;
  std::uint64_t astar_total_expansions_ = 0;
  double astar_iter_sec_ = 0.0;
  double astar_total_sec_ = 0.0;
  IterFilterStats iter_filter_stats_;
  bool iter_filter_stats_enabled_ = false;
  std::uint64_t prefilter_total_ = 0;
  std::uint64_t prefilter_tile_ = 0;
  std::uint64_t prefilter_pinfeed_ = 0;
  std::uint64_t prefilter_uturn_ = 0;
  std::uint64_t prefilter_inaccessible_ = 0;
  std::uint64_t prefilter_other_ = 0;
  double hist_sum_ = 0.0;
  float hist_max_ = 0.0f;
  bool trace_auto_overused_ = false;
  bool trace_auto_key_set_ = false;
  std::uint32_t trace_auto_net_ = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t trace_auto_stub_ = std::numeric_limits<std::uint32_t>::max();
  bool trace_env_key_set_ = false;
  std::uint32_t trace_env_net_ = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t trace_env_stub_ = std::numeric_limits<std::uint32_t>::max();
  bool trace_endpoints_ = false;
  bool excl_debug_enabled_ = false;
  bool excl_debug_key_set_ = false;
  std::uint32_t excl_debug_net_ = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t excl_debug_stub_ = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t excl_debug_max_ = 200;
  mutable std::uint32_t excl_debug_printed_ = 0;
  mutable std::uint64_t excl_debug_reject_not_pinbounce_ = 0;
  mutable std::uint64_t excl_debug_reject_no_user_ = 0;
  bool excl_allowlist_enabled_ = false;
  bool excl_allowlist_key_set_ = false;
  std::uint32_t excl_allowlist_net_ = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t excl_allowlist_stub_ = std::numeric_limits<std::uint32_t>::max();
  std::string excl_allowlist_path_;
  std::unordered_set<std::string> excl_allowlist_;
  std::string rw_hints_path_;
  bool rw_hints_loaded_ = false;
  bool rw_hints_ok_ = false;
  int rw_hints_max_int_y_ = -1;
  int rw_hints_sll_length_ = 0;
  std::vector<int> rw_hints_int_y_to_slr_;
  std::vector<int> rw_hints_next_laguna_column_;
  std::vector<int> rw_hints_prev_laguna_column_;
  // HUS (Hybrid Updating Strategy) runtime state
  bool hus_initial_congested_ = false;
  bool hus_activated_ = false;
  double runtime_pres_mult_ = 2.0;
  double runtime_hist_fac_ = 1.0;
  double last_iter_pres_fac_ = 0.0;
  double last_iter_hist_fac_ = 1.0;
  // DBB runtime state
  std::uint32_t routing_iter_ = 0;       // current PathFinder iteration (set in RouteAllNets)
  std::uint64_t dbb_clip_count_ = 0;     // edges filtered by DBB (per-iter counter)
  std::uint64_t dbb_fallback_count_ = 0; // connections that fell back from DBB stage
  // GV (GlobalVision Steiner Field) runtime state
  SteinerParams gv_params_;        // derived from config_ at init
  SteinerFieldManager gv_manager_; // iteration-level congestion history
  SteinerField gv_field_;          // per-net potential field (reused)
  bool gv_active_ = false;         // set per iteration by smart strategy
  std::uint32_t gv_last_net_ = std::numeric_limits<std::uint32_t>::max();
  int gv_field_width_ = 0;
  int gv_field_height_ = 0;
  std::uint64_t gv_build_count_ = 0;    // fields built this iter
  std::uint64_t gv_skip_count_ = 0;     // nets skipped this iter
  std::uint64_t gv_discount_count_ = 0; // nodes discounted this iter
  // Net→conn index for O(1) sink lookup (built once after BuildConnList)
  std::vector<std::vector<std::uint32_t>> gv_net_conn_indices_;
  // Smart strategy runtime state
  float smart_overused_ratio_ = 1.0f;   // fraction of nodes overused
  float smart_congestion_trend_ = 0.0f; // change in overused_ratio
  std::uint32_t smart_last_overused_ = 0;
  // Phased DBB/GV runtime state
  bool dbb_runtime_enabled_ = true;    // runtime gate for DBB (phased strategy)
  std::uint32_t gv_start_iter_ = 0;    // iter when GV phase started (0=not started/ended)
  std::uint32_t gv_prev_overused_ = 0; // overused at previous GV iter (for bail check)
  // Tail stall detector runtime state
  int tail_stall_count_ = 0; // consecutive iters at low overused with no improvement
  std::uint32_t tail_best_overused_ = std::numeric_limits<std::uint32_t>::max();
  bool tail_emergency_ = false;      // true = all guidance disabled
  int tail_emergency_iters_ = 0;     // iters spent in emergency mode
  int tail_hist_decay_count_ = 0;    // number of times history was decayed
  bool tail_order_reversed_ = false; // true = connection order was reversed to break deadlock
  // GV adaptive rollback support
  std::vector<std::uint32_t> gv_overused_history_;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> gv_original_conn_keys_;
  bool gv_rolled_back_ = false;
  std::uint32_t gv_reorder_count_ = 0;
  // Topo embedding runtime state
  TopoEmbedding topo_emb_;
  bool topo_active_ = false;            // set per iteration (false = zero overhead)
  TopoMode topo_mode_ = TopoMode::kOff; // current iteration mode
  float topo_threshold_ = -0.40f;       // current threshold (hard or soft floor)
  bool topo_small_design_ = false;      // auto-detected at init
  std::uint64_t topo_filter_count_ = 0; // edges filtered by topo this iter
  std::uint64_t topo_pass_count_ = 0;   // edges passed topo filter this iter
};
