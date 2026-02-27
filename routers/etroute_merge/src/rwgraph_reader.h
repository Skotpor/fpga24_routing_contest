#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct RWGraphHeader {
  std::uint32_t magic = 0;
  std::uint32_t version = 0;
  std::int32_t series = 0;
  std::int32_t is_versal = 0;
  std::int32_t lut_routethru = 0;
  std::int32_t timing_driven = 0;
  std::int32_t rows = 0;
  std::int32_t cols = 0;
  std::uint32_t node_count = 0;
  std::uint32_t edge_count = 0;
  std::int32_t int_tile_type = -1;
  std::int32_t laguna_tile_type = -1;
  std::int32_t lag_lag_tile_type = -1;
};

struct RWGraphNode {
  std::int32_t tile_x = 0;
  std::int32_t tile_y = 0;
  std::int32_t tile_type = 0;
  std::int32_t end_x = 0;
  std::int32_t end_y = 0;
  std::int32_t begin_x = 0;
  std::int32_t begin_y = 0;
  std::int32_t length = 0;
  std::int32_t type = 0;
  std::int32_t intent = 0;
  std::int32_t wire_index = 0;
  float base_cost = 0.0f;
  float delay = 0.0f;
  std::int32_t tile_name_idx = -1;
};

struct RWGraph {
  RWGraphHeader header;
  std::vector<std::int32_t> next_laguna_column;
  std::vector<std::int32_t> prev_laguna_column;
  std::vector<std::int32_t> inty_to_slr;
  std::vector<std::string> tile_names;
  std::vector<RWGraphNode> nodes;
  std::vector<std::uint32_t> edge_offsets;
  std::vector<std::uint32_t> edge_to;

  bool LoadFromFile(const std::string& path, std::string* err);
};
