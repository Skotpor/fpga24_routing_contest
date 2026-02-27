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
#include "route_node_types.h"
#include "rwgraph_reader.h"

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
  // Timing-driven routing (default: disabled)
  bool timing_driven = false;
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
  std::string preserved_path; // preserved nodes file (from RWGraphExporter)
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
  bool LoadPreservedNodes(const std::string &path, std::string *err);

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
};
