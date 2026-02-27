#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <queue>
#include <sstream>
#include <string>
#include <vector>

#include "rwgraph_reader.h"

struct ConnInfo {
  int id = -1;
  std::uint32_t source = 0;
  std::uint32_t sink = 0;
  int xmin = 0;
  int xmax = 0;
  int ymin = 0;
  int ymax = 0;
};

static bool ParseConnLine(const std::string& line, ConnInfo* out) {
  std::stringstream ss(line);
  std::string item;
  std::vector<std::string> fields;
  while (std::getline(ss, item, ',')) {
    fields.push_back(item);
  }
  if (fields.size() < 8) {
    return false;
  }
  try {
    out->id = std::stoi(fields[0]);
    out->source = static_cast<std::uint32_t>(std::stoul(fields[2]));
    out->sink = static_cast<std::uint32_t>(std::stoul(fields[3]));
    out->xmin = std::stoi(fields[4]);
    out->xmax = std::stoi(fields[5]);
    out->ymin = std::stoi(fields[6]);
    out->ymax = std::stoi(fields[7]);
  } catch (...) {
    return false;
  }
  return true;
}

static bool LoadConnection(const std::string& path, int target_id, ConnInfo* out) {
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
    if (target_id < 0 || info.id == target_id) {
      *out = info;
      return true;
    }
  }
  return false;
}

struct QueueEntry {
  float f = 0.0f;
  float g = 0.0f;
  std::uint32_t node = 0;
  bool operator>(const QueueEntry& other) const { return f > other.f; }
};

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "USAGE: rwgraph_pathfind <graph.bin> <conns.csv> [--connId N]\n";
    return 1;
  }
  std::string graph_path = argv[1];
  std::string conns_path = argv[2];
  int conn_id = -1;
  for (int i = 3; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--connId" && i + 1 < argc) {
      conn_id = std::stoi(argv[++i]);
    }
  }

  RWGraph graph;
  std::string err;
  if (!graph.LoadFromFile(graph_path, &err)) {
    std::cerr << "ERROR: load graph failed: " << err << "\n";
    return 1;
  }

  ConnInfo conn;
  if (!LoadConnection(conns_path, conn_id, &conn)) {
    std::cerr << "ERROR: failed to load connection\n";
    return 1;
  }

  if (conn.source >= graph.nodes.size() || conn.sink >= graph.nodes.size()) {
    std::cerr << "ERROR: connection node id out of range\n";
    return 1;
  }

  const auto& sink_node = graph.nodes[conn.sink];
  const int sink_x = sink_node.begin_x;
  const int sink_y = sink_node.begin_y;

  const float kInf = 1e30f;
  std::vector<float> gscore(graph.nodes.size(), kInf);
  std::vector<std::uint32_t> prev(graph.nodes.size(), std::numeric_limits<std::uint32_t>::max());

  auto heuristic = [&](std::uint32_t node_id) -> float {
    const auto& n = graph.nodes[node_id];
    return static_cast<float>(std::abs(n.end_x - sink_x) + std::abs(n.end_y - sink_y));
  };

  auto in_bbox = [&](std::uint32_t node_id) -> bool {
    const auto& n = graph.nodes[node_id];
    return n.end_x > conn.xmin && n.end_x < conn.xmax &&
           n.end_y > conn.ymin && n.end_y < conn.ymax;
  };

  std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> open;
  gscore[conn.source] = 0.0f;
  open.push({heuristic(conn.source), 0.0f, conn.source});

  std::uint64_t pops = 0;
  std::uint64_t pushes = 1;
  std::uint64_t edges_total = 0;
  std::uint64_t edges_filtered = 0;

  auto t0 = std::chrono::steady_clock::now();
  bool found = false;
  while (!open.empty()) {
    QueueEntry cur = open.top();
    open.pop();
    if (cur.g != gscore[cur.node]) {
      continue;
    }
    ++pops;
    if (cur.node == conn.sink) {
      found = true;
      break;
    }
    std::uint32_t begin = graph.edge_offsets[cur.node];
    std::uint32_t end = graph.edge_offsets[cur.node + 1];
    edges_total += (end - begin);
    for (std::uint32_t idx = begin; idx < end; ++idx) {
      std::uint32_t child = graph.edge_to[idx];
      if (!in_bbox(child)) {
        edges_filtered++;
        continue;
      }
      const auto& cn = graph.nodes[child];
      float step = cn.base_cost + static_cast<float>(cn.length);
      float ng = cur.g + step;
      if (ng < gscore[child]) {
        gscore[child] = ng;
        prev[child] = cur.node;
        float f = ng + heuristic(child);
        open.push({f, ng, child});
        pushes++;
      }
    }
  }
  auto t1 = std::chrono::steady_clock::now();
  double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

  std::cout << "conn_id=" << conn.id << " found=" << (found ? 1 : 0) << "\n";
  std::cout << "pops=" << pops << " pushes=" << pushes << "\n";
  std::cout << "edges_total=" << edges_total << " edges_filtered=" << edges_filtered << "\n";
  std::cout << "elapsed_ms=" << elapsed_ms << "\n";
  return 0;
}
