#include "rwgraph_reader.h"

#include <cstring>
#include <fstream>

namespace {

constexpr std::uint32_t kMagic = 0x52574752;  // "RWGR"

bool IsLittleEndian() {
  std::uint16_t v = 1;
  return *reinterpret_cast<std::uint8_t*>(&v) == 1;
}

template <typename T>
bool ReadExact(std::ifstream& in, T* out, std::size_t count, std::string* err) {
  const std::size_t bytes = sizeof(T) * count;
  if (!in.read(reinterpret_cast<char*>(out), bytes)) {
    if (err) {
      *err = "unexpected EOF while reading";
    }
    return false;
  }
  return true;
}

template <typename T>
void ByteSwapInPlace(T* data, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    std::uint8_t* p = reinterpret_cast<std::uint8_t*>(&data[i]);
    for (std::size_t j = 0; j < sizeof(T) / 2; ++j) {
      std::uint8_t tmp = p[j];
      p[j] = p[sizeof(T) - 1 - j];
      p[sizeof(T) - 1 - j] = tmp;
    }
  }
}

}  // namespace

bool RWGraph::LoadFromFile(const std::string& path, std::string* err) {
  std::ifstream in(path, std::ios::binary);
  if (!in.good()) {
    if (err) {
      *err = "failed to open file: " + path;
    }
    return false;
  }

  RWGraphHeader hdr;
  if (!ReadExact(in, &hdr, 1, err)) {
    return false;
  }
  const bool little = IsLittleEndian();
  if (!little) {
    ByteSwapInPlace(&hdr.magic, 1);
    ByteSwapInPlace(&hdr.version, 1);
    ByteSwapInPlace(&hdr.series, 1);
    ByteSwapInPlace(&hdr.is_versal, 1);
    ByteSwapInPlace(&hdr.lut_routethru, 1);
    ByteSwapInPlace(&hdr.timing_driven, 1);
    ByteSwapInPlace(&hdr.rows, 1);
    ByteSwapInPlace(&hdr.cols, 1);
    ByteSwapInPlace(&hdr.node_count, 1);
    ByteSwapInPlace(&hdr.edge_count, 1);
    ByteSwapInPlace(&hdr.int_tile_type, 1);
    ByteSwapInPlace(&hdr.laguna_tile_type, 1);
    ByteSwapInPlace(&hdr.lag_lag_tile_type, 1);
  }
  if (hdr.magic != kMagic) {
    if (err) {
      *err = "bad magic";
    }
    return false;
  }
  if (hdr.version < 3) {
    std::streamoff rewind = static_cast<std::streamoff>(
        sizeof(hdr.int_tile_type) +
        sizeof(hdr.laguna_tile_type) +
        sizeof(hdr.lag_lag_tile_type));
    if (rewind > 0) {
      in.seekg(-rewind, std::ios::cur);
      if (!in) {
        if (err) {
          *err = "failed to rewind header";
        }
        return false;
      }
    }
    hdr.int_tile_type = -1;
    hdr.laguna_tile_type = -1;
    hdr.lag_lag_tile_type = -1;
  }
  header = hdr;

  next_laguna_column.resize(header.cols);
  prev_laguna_column.resize(header.cols);
  inty_to_slr.resize(header.rows);
  if (!ReadExact(in, next_laguna_column.data(), next_laguna_column.size(), err)) {
    return false;
  }
  if (!ReadExact(in, prev_laguna_column.data(), prev_laguna_column.size(), err)) {
    return false;
  }
  if (!ReadExact(in, inty_to_slr.data(), inty_to_slr.size(), err)) {
    return false;
  }
  if (!little) {
    ByteSwapInPlace(next_laguna_column.data(), next_laguna_column.size());
    ByteSwapInPlace(prev_laguna_column.data(), prev_laguna_column.size());
    ByteSwapInPlace(inty_to_slr.data(), inty_to_slr.size());
  }

  if (header.version >= 2) {
    std::int32_t name_count = 0;
    if (!ReadExact(in, &name_count, 1, err)) {
      return false;
    }
    if (!little) {
      ByteSwapInPlace(&name_count, 1);
    }
    if (name_count < 0) {
      if (err) {
        *err = "negative tile name count";
      }
      return false;
    }
    tile_names.resize(static_cast<std::size_t>(name_count));
    for (std::int32_t i = 0; i < name_count; ++i) {
      std::int32_t len = 0;
      if (!ReadExact(in, &len, 1, err)) {
        return false;
      }
      if (!little) {
        ByteSwapInPlace(&len, 1);
      }
      if (len < 0) {
        if (err) {
          *err = "negative tile name length";
        }
        return false;
      }
      std::string name;
      if (len > 0) {
        name.resize(static_cast<std::size_t>(len));
        if (!in.read(&name[0], static_cast<std::size_t>(len))) {
          if (err) {
            *err = "unexpected EOF while reading tile names";
          }
          return false;
        }
      }
      tile_names[static_cast<std::size_t>(i)] = std::move(name);
    }
  } else {
    tile_names.clear();
  }

  nodes.resize(header.node_count);
  for (std::uint32_t i = 0; i < header.node_count; ++i) {
    RWGraphNode node;
    if (!ReadExact(in, &node.tile_x, 1, err)) return false;
    if (!ReadExact(in, &node.tile_y, 1, err)) return false;
    if (!ReadExact(in, &node.tile_type, 1, err)) return false;
    if (!ReadExact(in, &node.end_x, 1, err)) return false;
    if (!ReadExact(in, &node.end_y, 1, err)) return false;
    if (!ReadExact(in, &node.begin_x, 1, err)) return false;
    if (!ReadExact(in, &node.begin_y, 1, err)) return false;
    if (!ReadExact(in, &node.length, 1, err)) return false;
    if (!ReadExact(in, &node.type, 1, err)) return false;
    if (!ReadExact(in, &node.intent, 1, err)) return false;
    if (!ReadExact(in, &node.wire_index, 1, err)) return false;
    std::uint32_t base_raw = 0;
    std::uint32_t delay_raw = 0;
    if (!ReadExact(in, &base_raw, 1, err)) return false;
    if (!ReadExact(in, &delay_raw, 1, err)) return false;
    std::int32_t tile_name_idx = -1;
    if (header.version >= 2) {
      if (!ReadExact(in, &tile_name_idx, 1, err)) return false;
    }
    if (!little) {
      ByteSwapInPlace(&node.tile_x, 1);
      ByteSwapInPlace(&node.tile_y, 1);
      ByteSwapInPlace(&node.tile_type, 1);
      ByteSwapInPlace(&node.end_x, 1);
      ByteSwapInPlace(&node.end_y, 1);
      ByteSwapInPlace(&node.begin_x, 1);
      ByteSwapInPlace(&node.begin_y, 1);
      ByteSwapInPlace(&node.length, 1);
      ByteSwapInPlace(&node.type, 1);
      ByteSwapInPlace(&node.intent, 1);
      ByteSwapInPlace(&node.wire_index, 1);
      ByteSwapInPlace(&base_raw, 1);
      ByteSwapInPlace(&delay_raw, 1);
      if (header.version >= 2) {
        ByteSwapInPlace(&tile_name_idx, 1);
      }
    }
    std::memcpy(&node.base_cost, &base_raw, sizeof(float));
    std::memcpy(&node.delay, &delay_raw, sizeof(float));
    node.tile_name_idx = tile_name_idx;
    nodes[i] = node;
  }

  edge_offsets.resize(static_cast<std::size_t>(header.node_count) + 1);
  if (!ReadExact(in, edge_offsets.data(), edge_offsets.size(), err)) {
    return false;
  }
  if (!little) {
    ByteSwapInPlace(edge_offsets.data(), edge_offsets.size());
  }

  edge_to.resize(header.edge_count);
  if (!ReadExact(in, edge_to.data(), edge_to.size(), err)) {
    return false;
  }
  if (!little) {
    ByteSwapInPlace(edge_to.data(), edge_to.size());
  }

  return true;
}
