#pragma once

#include <capnp/serialize.h>
#include <kj/array.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "DeviceResources.capnp.h"

class DeviceReader {
 public:
  bool LoadDevice(const std::string& path);

  std::uint64_t tile_type_count() const { return tile_type_count_; }
  std::uint64_t tile_count() const { return tile_count_; }
  std::uint64_t wire_type_count() const { return wire_type_count_; }
  std::uint64_t wire_count() const { return wire_count_; }
  std::uint64_t node_count() const { return node_count_; }
  std::uint64_t pip_count() const { return pip_count_; }

  bool loaded() const { return loaded_; }
  const DeviceResources::Device::Reader& device() const { return device_reader_; }
  const std::vector<std::string>& strings() const { return strings_; }
  const std::string& last_error() const { return last_error_; }

 private:
  void Reset();

  bool loaded_ = false;
  kj::Array<capnp::word> words_;
  std::unique_ptr<capnp::FlatArrayMessageReader> reader_;
  DeviceResources::Device::Reader device_reader_;
  std::uint64_t tile_type_count_ = 0;
  std::uint64_t tile_count_ = 0;
  std::uint64_t wire_type_count_ = 0;
  std::uint64_t wire_count_ = 0;
  std::uint64_t node_count_ = 0;
  std::uint64_t pip_count_ = 0;
  std::vector<std::string> strings_;
  std::string last_error_;
};
