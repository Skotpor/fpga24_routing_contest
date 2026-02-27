#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <queue>
#include <sstream>
#include <string>
#include <vector>

#include "pathfinder_common.h"
#include "rwgraph_reader.h"

struct ConnInfo {
  int id = -1;
  int net_id = -1;
  int net_conn_count = 1;
  float net_xcenter = 0.0f;
  float net_ycenter = 0.0f;
  int net_double_hpwl = 1;
  std::uint32_t source = 0;
  std::uint32_t sink = 0;
  int xmin = 0;
  int xmax = 0;
  int ymin = 0;
  int ymax = 0;
  int sink_type = 0;
  int sink_intent = 0;
};

struct QueueEntry {
  float f = 0.0f;
  float g = 0.0f;
  std::uint32_t node = 0;
  bool operator>(const QueueEntry& other) const { return f > other.f; }
};

constexpr int kRouteNodeCapacity = 1;
constexpr int kTypeExclusiveSinkBoth = 1;
constexpr int kTypeExclusiveSinkEast = 2;
constexpr int kTypeExclusiveSinkWest = 3;
constexpr int kTypeSuperLongLine = 4;
constexpr int kTypeNonLocal = 6;
constexpr int kTypeLocalBoth = 7;
constexpr int kTypeLocalEast = 8;
constexpr int kTypeLocalWest = 9;
constexpr int kTypeLocalReserved = 10;
constexpr int kIntentNodePinbounce = 7;
constexpr int kSuperLongLineLength = 60;

static bool ParseConnLine(const std::string& line, ConnInfo* out) {
  std::stringstream ss(line);
  std::string item;
  std::vector<std::string> fields;
  while (std::getline(ss, item, ',')) {
    fields.push_back(item);
  }
  if (fields.size() < 15) {
    return false;
  }
  try {
    out->id = std::stoi(fields[0]);
    out->net_id = std::stoi(fields[1]);
    out->net_conn_count = std::max(1, std::stoi(fields[3]));
    out->net_xcenter = std::stof(fields[4]);
    out->net_ycenter = std::stof(fields[5]);
    out->net_double_hpwl = std::max(1, std::stoi(fields[6]));
    out->source = static_cast<std::uint32_t>(std::stoul(fields[7]));
    out->sink = static_cast<std::uint32_t>(std::stoul(fields[8]));
    out->xmin = std::stoi(fields[9]);
    out->xmax = std::stoi(fields[10]);
    out->ymin = std::stoi(fields[11]);
    out->ymax = std::stoi(fields[12]);
    out->sink_type = std::stoi(fields[13]);
    out->sink_intent = std::stoi(fields[14]);
  } catch (...) {
    return false;
  }
  return true;
}

static bool LoadConnections(const std::string& path, std::vector<ConnInfo>* out) {
  std::ifstream in(path);
  if (!in.good()) {
    return false;
  }
  std::string line;
  bool first = true;
  while (std::getline(in, line)) {
    if (first) {
      first = false;
      continue;
    }
    ConnInfo info;
    if (!ParseConnLine(line, &info)) {
      continue;
    }
    out->push_back(info);
  }
  return !out->empty();
}

struct RouteStats {
  std::uint64_t pops = 0;
  std::uint64_t pushes = 0;
  std::uint64_t edges_total = 0;
  std::uint64_t edges_filtered = 0;
  double elapsed_ms = 0.0;
};

static bool IsLocalType(int type) {
  return type == kTypeLocalBoth || type == kTypeLocalEast || type == kTypeLocalWest || type == kTypeLocalReserved;
}

static bool LocalAccessAllowed(const RWGraph& graph,
                               const ConnInfo& conn,
                               const RWGraphNode& child,
                               const RWGraphNode& sink,
                               bool cross_slr) {
  if (!IsLocalType(child.type)) {
    return true;
  }
  if (cross_slr) {
    int child_slr = graph.inty_to_slr[child.end_y];
    int sink_slr = graph.inty_to_slr[sink.end_y];
    if (child_slr != sink_slr) {
      if (child.end_x >= 0 && child.end_x < static_cast<int>(graph.next_laguna_column.size()) &&
          graph.next_laguna_column[child.end_x] == child.end_x) {
        return true;
      }
    }
  }
  switch (conn.sink_type) {
    case kTypeExclusiveSinkEast:
      if (child.type == kTypeLocalWest || child.type == kTypeLocalReserved) {
        return false;
      }
      break;
    case kTypeExclusiveSinkWest:
      if (child.type == kTypeLocalEast || child.type == kTypeLocalReserved) {
        return false;
      }
      break;
    case kTypeExclusiveSinkBoth:
      if (child.tile_x != sink.tile_x || child.tile_y != sink.tile_y) {
        return false;
      }
      return child.type == kTypeLocalBoth;
    default:
      break;
  }
  if (child.tile_x == sink.tile_x && child.tile_y == sink.tile_y) {
    return true;
  }
  return child.tile_x == sink.tile_x && std::abs(child.tile_y - sink.tile_y) <= 1;
}

static int DistanceToSink(const RWGraph& graph,
                          const RWGraphNode& child,
                          const RWGraphNode& sink,
                          bool cross_slr) {
  int child_x = child.end_x;
  int child_y = child.end_y;
  int sink_x = sink.begin_x;
  int sink_y = sink.begin_y;
  int delta_x = std::abs(child_x - sink_x);
  int delta_y = std::abs(child_y - sink_y);
  if (cross_slr && !graph.inty_to_slr.empty()) {
    int child_slr = graph.inty_to_slr[child.end_y];
    int sink_slr = graph.inty_to_slr[sink.end_y];
    int delta_slr = std::abs(child_slr - sink_slr);
    if (delta_slr != 0) {
      if (delta_slr == 1) {
        int overshoot = delta_y - kSuperLongLineLength;
        if (overshoot < 0) {
          delta_y = kSuperLongLineLength - overshoot;
        }
      }
      int next_laguna = (child_x >= 0 && child_x < static_cast<int>(graph.next_laguna_column.size()))
                            ? graph.next_laguna_column[child_x]
                            : std::numeric_limits<int>::max();
      int prev_laguna = (child_x >= 0 && child_x < static_cast<int>(graph.prev_laguna_column.size()))
                            ? graph.prev_laguna_column[child_x]
                            : std::numeric_limits<int>::min();
      int next_dx = (next_laguna == std::numeric_limits<int>::max())
                        ? std::numeric_limits<int>::max()
                        : std::abs(next_laguna - child_x) + std::abs(sink_x - next_laguna);
      int prev_dx = (prev_laguna == std::numeric_limits<int>::min())
                        ? std::numeric_limits<int>::max()
                        : std::abs(prev_laguna - child_x) + std::abs(sink_x - prev_laguna);
      delta_x = (next_dx <= prev_dx) ? next_dx : prev_dx;
    }
  }
  if (delta_x < 0 || delta_y < 0) {
    return 0;
  }
  return delta_x + delta_y;
}

static bool RouteConnection(const RWGraph& graph,
                            const ConnInfo& conn,
                            std::vector<float>* gscore,
                            std::vector<int>* visited,
                            std::vector<std::uint32_t>* prev,
                            int visit_token,
                            const std::vector<std::uint16_t>& occupancy,
                            const std::vector<float>& hist_cost,
                            const std::vector<int>& node_owner_net,
                            const std::vector<std::uint16_t>& node_owner_count,
                            const std::vector<int>& node_map_index,
                            const std::vector<UserCountMap>& node_maps,
                            bool relax_exclusive_sink,
                            float present_factor,
                            float wl_weight,
                            float one_minus_wl_weight,
                            float share_exponent,
                            RouteStats* stats,
                            std::vector<std::uint32_t>* out_path) {
  if (conn.source >= graph.nodes.size() || conn.sink >= graph.nodes.size()) {
    return false;
  }
  const RWGraphNode& sink = graph.nodes[conn.sink];
  const int sink_x = sink.begin_x;
  const int sink_y = sink.begin_y;
  bool cross_slr = false;
  if (!graph.inty_to_slr.empty()) {
    int src_slr = graph.inty_to_slr[graph.nodes[conn.source].end_y];
    int sink_slr = graph.inty_to_slr[sink.end_y];
    cross_slr = (src_slr != sink_slr);
  }

  const float rnode_cost_weight = 1.0f;
  const float share_weight = std::pow(rnode_cost_weight, share_exponent);
  auto in_bbox = [&](const RWGraphNode& n) -> bool {
    return n.end_x > conn.xmin && n.end_x < conn.xmax &&
           n.end_y > conn.ymin && n.end_y < conn.ymax;
  };

  std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> open;
  (*gscore)[conn.source] = 0.0f;
  (*visited)[conn.source] = visit_token;
  int dist0 = DistanceToSink(graph, graph.nodes[conn.source], sink, cross_slr);
  open.push({static_cast<float>(dist0), 0.0f, conn.source});
  stats->pushes++;

  bool found = false;
  auto t0 = std::chrono::steady_clock::now();
  while (!open.empty()) {
    QueueEntry cur = open.top();
    open.pop();
    if ((*visited)[cur.node] != visit_token) {
      continue;
    }
    if (cur.g != (*gscore)[cur.node]) {
      continue;
    }
    stats->pops++;
    if (cur.node == conn.sink) {
      found = true;
      break;
    }
    std::uint32_t begin = graph.edge_offsets[cur.node];
    std::uint32_t end = graph.edge_offsets[cur.node + 1];
    stats->edges_total += (end - begin);
    for (std::uint32_t idx = begin; idx < end; ++idx) {
      std::uint32_t child_id = graph.edge_to[idx];
      const RWGraphNode& child = graph.nodes[child_id];

      if (!in_bbox(child)) {
        stats->edges_filtered++;
        continue;
      }
      if (child.type == 11) {  // INACCESSIBLE
        stats->edges_filtered++;
        continue;
      }
      if (!LocalAccessAllowed(graph, conn, child, sink, cross_slr)) {
        stats->edges_filtered++;
        continue;
      }
      if ((child.type == kTypeExclusiveSinkBoth ||
           child.type == kTypeExclusiveSinkEast ||
           child.type == kTypeExclusiveSinkWest) &&
          child_id != conn.sink) {
        if (!relax_exclusive_sink) {
          int count_same_net = 0;
          if (node_map_index[child_id] >= 0) {
            count_same_net = node_maps[static_cast<std::size_t>(node_map_index[child_id])].Get(static_cast<std::uint64_t>(conn.net_id));
          } else if (node_owner_net[child_id] == conn.net_id) {
            count_same_net = node_owner_count[child_id];
          }
          if (!(count_same_net > 0 && child.intent == kIntentNodePinbounce)) {
            stats->edges_filtered++;
            continue;
          }
        }
      }

      int count_same_net = 0;
      if (node_map_index[child_id] >= 0) {
        count_same_net = node_maps[static_cast<std::size_t>(node_map_index[child_id])].Get(static_cast<std::uint64_t>(conn.net_id));
      } else if (node_owner_net[child_id] == conn.net_id) {
        count_same_net = node_owner_count[child_id];
      }
      float sharing_factor = 1.0f + share_weight * static_cast<float>(count_same_net);
      int occ = occupancy[child_id];
      int occ_without_this = count_same_net > 0 ? occ - 1 : occ;
      if (occ_without_this < 0) occ_without_this = 0;
      int overuse = occ_without_this - kRouteNodeCapacity;
      float present_cost = 1.0f;
      if (overuse >= 0) {
        present_cost = 1.0f + static_cast<float>(overuse + 1) * present_factor;
      }
      float hist = hist_cost[child_id];
      float base = child.base_cost;
      float bias = 0.0f;
      if (child_id != conn.sink && child.type != kTypeSuperLongLine) {
        float dist = std::fabs(child.end_x - conn.net_xcenter) +
                     std::fabs(child.end_y - conn.net_ycenter);
        bias = base / conn.net_conn_count * dist / conn.net_double_hpwl;
      }
      float node_cost = base * hist * present_cost / sharing_factor + bias;
      float ng = cur.g + rnode_cost_weight * node_cost +
                 one_minus_wl_weight * static_cast<float>(child.length) / sharing_factor;
      if ((*visited)[child_id] != visit_token || ng < (*gscore)[child_id]) {
        (*visited)[child_id] = visit_token;
        (*gscore)[child_id] = ng;
        (*prev)[child_id] = cur.node;
        int dist = DistanceToSink(graph, child, sink, cross_slr);
        float nf = ng + wl_weight * static_cast<float>(dist) / sharing_factor;
        open.push({nf, ng, child_id});
        stats->pushes++;
      }
    }
  }
  auto t1 = std::chrono::steady_clock::now();
  stats->elapsed_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();

  if (!found) {
    return false;
  }

  out_path->clear();
  std::uint32_t node = conn.sink;
  while (node != conn.source) {
    out_path->push_back(node);
    node = (*prev)[node];
    if (node == std::numeric_limits<std::uint32_t>::max()) {
      return false;
    }
  }
  out_path->push_back(conn.source);
  return true;
}

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "USAGE: rwgraph_route <graph.bin> <conns.csv> [--maxConns N] [--maxIters N]\n";
    return 1;
  }
  std::string graph_path = argv[1];
  std::string conns_path = argv[2];
  int max_conns = -1;
  int max_iters = 1;
  for (int i = 3; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--maxConns" && i + 1 < argc) {
      max_conns = std::stoi(argv[++i]);
    } else if (arg == "--maxIters" && i + 1 < argc) {
      max_iters = std::stoi(argv[++i]);
    }
  }

  RWGraph graph;
  std::string err;
  if (!graph.LoadFromFile(graph_path, &err)) {
    std::cerr << "ERROR: load graph failed: " << err << "\n";
    return 1;
  }

  std::vector<ConnInfo> conns;
  if (!LoadConnections(conns_path, &conns)) {
    std::cerr << "ERROR: load connections failed\n";
    return 1;
  }
  if (max_conns > 0 && static_cast<int>(conns.size()) > max_conns) {
    conns.resize(static_cast<std::size_t>(max_conns));
  }

  std::vector<std::uint16_t> occupancy(graph.nodes.size(), 0);
  std::vector<float> hist_cost(graph.nodes.size(), 1.0f);
  std::vector<float> gscore(graph.nodes.size(), std::numeric_limits<float>::infinity());
  std::vector<int> visited(graph.nodes.size(), 0);
  std::vector<std::uint32_t> prev(graph.nodes.size(), std::numeric_limits<std::uint32_t>::max());
  std::vector<int> node_owner_net(graph.nodes.size(), -1);
  std::vector<std::uint16_t> node_owner_count(graph.nodes.size(), 0);
  std::vector<int> node_map_index(graph.nodes.size(), -1);
  std::vector<UserCountMap> node_maps;
  std::vector<std::vector<std::uint32_t>> paths(conns.size());

  float present_factor = 0.5f;
  float present_multiplier = 2.0f;
  float historical_factor = 1.0f;
  float wl_weight = 0.8f;
  float one_minus_wl = 1.0f - wl_weight;
  float share_exponent = 2.0f;
  bool relax_exclusive_sink = false;
  if (const char* env = std::getenv("RWGRAPH_RELAX_EXCLUSIVE_SINK")) {
    if (std::atoi(env) != 0) {
      relax_exclusive_sink = true;
    }
  }

  for (int iter = 1; iter <= max_iters; ++iter) {
    RouteStats stats;
    auto iter_start = std::chrono::steady_clock::now();
    int visit_token = iter * 1000;

    for (std::size_t i = 0; i < conns.size(); ++i) {
      const ConnInfo& conn = conns[i];
      // rip up
      for (std::uint32_t node_id : paths[i]) {
        if (occupancy[node_id] > 0) {
          occupancy[node_id]--;
        }
        if (node_map_index[node_id] >= 0) {
          auto& m = node_maps[static_cast<std::size_t>(node_map_index[node_id])];
          m.Dec(static_cast<std::uint64_t>(conn.net_id));
        } else if (node_owner_net[node_id] == conn.net_id) {
          if (node_owner_count[node_id] > 0) {
            node_owner_count[node_id]--;
          }
          if (node_owner_count[node_id] == 0) {
            node_owner_net[node_id] = -1;
          }
        }
      }
      paths[i].clear();

      visit_token++;
      std::vector<std::uint32_t> path;
      bool ok = RouteConnection(graph, conn, &gscore, &visited, &prev, visit_token,
                                occupancy, hist_cost, node_owner_net, node_owner_count,
                                node_map_index, node_maps, relax_exclusive_sink, present_factor,
                                wl_weight, one_minus_wl, share_exponent,
                                &stats, &path);
      if (!ok) {
        continue;
      }
      paths[i].swap(path);
      for (std::uint32_t node_id : paths[i]) {
        if (occupancy[node_id] < std::numeric_limits<std::uint16_t>::max()) {
          occupancy[node_id]++;
        }
        if (node_map_index[node_id] >= 0) {
          node_maps[static_cast<std::size_t>(node_map_index[node_id])]
              .Inc(static_cast<std::uint64_t>(conn.net_id));
        } else if (node_owner_net[node_id] == -1) {
          node_owner_net[node_id] = conn.net_id;
          node_owner_count[node_id] = 1;
        } else if (node_owner_net[node_id] == conn.net_id) {
          node_owner_count[node_id]++;
        } else {
          UserCountMap m;
          m.Reserve(8);
          m.Inc(static_cast<std::uint64_t>(node_owner_net[node_id]));
          if (node_owner_count[node_id] > 1) {
            for (std::uint16_t k = 1; k < node_owner_count[node_id]; ++k) {
              m.Inc(static_cast<std::uint64_t>(node_owner_net[node_id]));
            }
          }
          m.Inc(static_cast<std::uint64_t>(conn.net_id));
          node_owner_net[node_id] = -1;
          node_owner_count[node_id] = 0;
          node_map_index[node_id] = static_cast<int>(node_maps.size());
          node_maps.push_back(std::move(m));
        }
      }
    }

    std::uint64_t overuse_sum = 0;
    std::uint32_t overuse_max = 0;
    double hist_sum = 0.0;
    float hist_max = 0.0f;
    for (std::size_t i = 0; i < occupancy.size(); ++i) {
      int overuse = static_cast<int>(occupancy[i]) - kRouteNodeCapacity;
      if (overuse > 0) {
        hist_cost[i] += static_cast<float>(overuse) * historical_factor;
        overuse_sum += static_cast<std::uint64_t>(overuse);
        if (static_cast<std::uint32_t>(overuse) > overuse_max) {
          overuse_max = static_cast<std::uint32_t>(overuse);
        }
      }
      float h = hist_cost[i];
      hist_sum += h;
      if (h > hist_max) {
        hist_max = h;
      }
    }

    auto iter_end = std::chrono::steady_clock::now();
    double iter_ms = std::chrono::duration<double, std::milli>(iter_end - iter_start).count();
    std::cout << "[rwgraph] iter=" << iter
              << " conns=" << conns.size()
              << " iter_pops=" << stats.pops
              << " iter_pushes=" << stats.pushes
              << " edges_total=" << stats.edges_total
              << " edges_filtered=" << stats.edges_filtered
              << " overuse_sum=" << overuse_sum
              << " overuse_max=" << overuse_max
              << " hist_sum=" << hist_sum
              << " hist_max=" << hist_max
              << " present=" << present_factor
              << " sec=" << (iter_ms / 1000.0)
              << " search_ms=" << (stats.elapsed_ms)
              << "\n";

    present_factor *= present_multiplier;
  }

  return 0;
}
